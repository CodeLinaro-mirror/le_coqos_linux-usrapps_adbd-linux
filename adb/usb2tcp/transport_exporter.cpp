/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define TRACE_TAG TRANSPORT

#include <signal.h>
#include "sysdeps.h"
#include "transport.h"

#include <algorithm>
#include <list>
#include <mutex>
#include <unordered_map>
#include <arpa/inet.h>

#include <android-base/logging.h>
#include <android-base/strings.h>

#include "adb.h"
#include "adb_client.h"
#include "adb_io.h"
#include "adb_utils.h"
#include "transport.h"

/* transport_exporter (overrides transport.cpp)
 * Some of atransport class elements repurposed:
 * fd  - socket fd of current "emulator" connection, after accept()
 * sfd - socket fd of socket "emulator" listen connection on
 */

static void transport_unref(atransport *t);

/* port map can be accessed only from main loop, not protected by mutex */
static auto& port_map = *new std::unordered_map<std::string, unsigned>();

static auto& transport_list = *new std::list<atransport*>();
static std::mutex& transport_lock = *new std::mutex();

/* accumulated statistic */
static size_t acc_dev_exp = 0;      // Counter of USB device opened
static size_t acc_dev_con = 0;      // Counter of accepted connections
static size_t acc_dev_tx_pkt = 0;   // Total number of packets transmitted
static size_t acc_dev_rx_pkt = 0;   // Total number of packets received

static int socket_read(apacket *p, atransport *t)
{
    if(!ReadFdExactly(t->fd, &p->msg, sizeof(amessage))){
        VLOG(RWX) << "socket: read terminated (message)";
        return -1;
    }

    if(check_header(p, t)) {
        VLOG(RWX) << "bad header: terminated (data)";
        return -1;
    }

    if(!ReadFdExactly(t->fd, p->data, p->msg.data_length)){
        VLOG(RWX) << "socket: terminated (data)";
        return -1;
    }

    return 0;
}

static int socket_write(apacket *p, atransport *t)
{
    int length = p->msg.data_length;

    if(!WriteFdExactly(t->fd, &p->msg, sizeof(amessage) + length)) {
        VLOG(RWX) << "socket: write terminated";
        return -1;
    }

    return 0;
}

static void usb2emulator_read_thread(void* _t) {
    atransport *t = reinterpret_cast<atransport*>(_t);
    apacket *p = get_apacket();

    adb_thread_setname(android::base::StringPrintf("<-%s",
                                                   (t->serial != nullptr ? t->serial : "transport")));
    D("%s: starting usb2emulator read thread", t->serial);

    for (;;) {
        if(t->read_from_remote(p, t)) {
            D("%s: remote read failed for transport", t->serial);
            break;
        }

        if(socket_write(p, t)) {
            D("%s: failed to write apacket to socket, drop it", t->serial);
            /* If emulator client not connected yet, just drop packets.
             * ADB server connected to emulator socket will initialize
             * new session any way.
             */
        } else {
            t->rx_bytes += sizeof(amessage) + p->msg.data_length;
            acc_dev_rx_pkt++;
        }
    }

    /* socket shutdown is required here to stop write_tread */
    adb_shutdown(t->fd);

    D("%s: usb2emulator read thread is exiting", t->serial);
    put_apacket(p);
    transport_unref(t);
}

static void usb2emulator_write_thread(void* _t) {
    atransport *t = reinterpret_cast<atransport*>(_t);
    apacket *p = get_apacket();

    adb_thread_setname(android::base::StringPrintf("->%s",
                                                   (t->serial != nullptr ? t->serial : "transport")));
    D("%s: starting usb2emulator write thread, reading from socket %d",
       t->serial, t->fd);

    for (;;) {
        if(socket_read(p, t)) {
            D("%s: failed to read socket fd %d", t->serial, t->fd );
            break;
        }

        if(t->write_to_remote(p, t)) {
            D("%s: remote read failed for transport", t->serial);
            break;
        }
        t->tx_bytes += sizeof(amessage) + p->msg.data_length;
        acc_dev_tx_pkt++;
    }

    /* When emulator connection closed kick exposed transport,
     * so remote adbd, transport connected to, knows that
     * connection is terminated also read_tread exit from loop
     */
    t->Kick();

    D("%s: usb2emulator write thread is exiting", t->serial);
    put_apacket(p);
    transport_unref(t);
}


static void emulator_socket_accept(int emu_fd, unsigned ev, void *_t)
{
    atransport *t = reinterpret_cast<atransport*>(_t);
    struct sockaddr_in in_addr;
    socklen_t addrlen = sizeof(in_addr);
    int fd;

    if(!(ev & FDE_READ)) {
        return;
    }

    fd = adb_socket_accept(emu_fd, (sockaddr*)&in_addr, &addrlen);
    if(fd < 0) {
        D("usb2emulator: failed to accept fd %d", emu_fd);
        return;
    }

    acc_dev_con++;

    D("usb2emulator: new connection on fd %d from %s port: %d", fd,
        inet_ntoa(in_addr.sin_addr), ntohs(in_addr.sin_port));
    close_on_exec(fd);
    disable_tcp_nagle(fd);

    /* this workarounds blocked read() after shutdown() */
    socket_set_receive_timeout(fd, 500);

    std::lock_guard<std::mutex> lock(transport_lock);
    t->fd = fd;
    t->ref_count++;
    t->online = 1;

    if(!adb_thread_create(usb2emulator_write_thread, t)) {
        fatal_errno("cannot create read_transport thread");
    }

    /* We've got a emulator client, don't accept more connections */
    fdevent_remove(&(t->transport_fde));
    adb_close(emu_fd);
}

static int emulator_socket_create(const char* serial) {
    std::string error;
    std::string key(serial);
    int fd;
    unsigned port = 0;

    if (port_map.find(key) != port_map.end()) {
        port = port_map[key];
    }

    for (int attempt = 0; attempt < 3; attempt++) {
        cutils_socket_t sock = socket_inaddr_any_server(port, SOCK_STREAM);
        fd = _fd_set_error_str(sock, &error);
        if(fd < 0) {
            D("%s: cannot bind socket: %s, ", __FUNCTION__, error.c_str());
            port = 0;
            continue;
        }

        port = socket_get_local_port(sock);
        D("%s: new emulator socket (fd: %d, port: %d)", __FUNCTION__, fd, port);
        break;
    }
    if (fd < 0)
        return fd;


    port_map[key] = port;

    close_on_exec(fd);
    set_file_block_mode(fd, false);

    return fd;
}

static void print_transport_stat(int arg)
{
    fprintf(stdout, "{");
    do {
        std::unique_lock<std::mutex> lock(transport_lock);

        if (transport_list.size() == 0)
            break;

        fprintf(stdout, "\"devices\": [");
        bool print_comma = false;
        for (const auto& t : transport_list) {
            if (print_comma)
                fprintf(stdout,",");
            fprintf(stdout,"{\"serial\":\"%s\", \"path\":\"%s\", \"port\":%u, \"connected\":%s, \"bytes\": {\"rx\":%zu, \"tx\":%zu}}",
                t->serial, t->devpath,
                port_map[std::string(t->serial)],
                (t->fd <= 0) ? "false" : "true",
                t->rx_bytes, t->tx_bytes);
            print_comma = true;
        }
        fprintf(stdout,"],");
    } while (false);

    fprintf(stdout, "\"USBDevExported\":%zu,", acc_dev_exp);
    fprintf(stdout, "\"TCPConnAccepted\":%zu,", acc_dev_con);
    fprintf(stdout, "\"packets\": {\"rx\":%zu, \"tx\":%zu}",
            acc_dev_rx_pkt, acc_dev_tx_pkt);
    fprintf(stdout, "}\n");
    fflush(stdout);
}

static int transport_registration_send = -1;
static int transport_registration_recv = -1;
static fdevent transport_registration_fde;

struct tmsg
{
    atransport *transport;
    int         action;
};

static void transport_registration_func(int _fd, unsigned ev, void *data)
{
    tmsg m;
    atransport *t = nullptr;

    if(!(ev & FDE_READ)) {
        return;
    }

    if (adb_read(_fd, &m, sizeof(m)) != sizeof(m)) {
        fatal_errno("cannot read transport registration socket");
    }

    t = m.transport;

    if (m.action) {
        int emu_fd = emulator_socket_create(t->serial);
        std::string error;
        std::string host_cmd;
        int fd;

        if (emu_fd < 0) {
            D("cannot bind emulator socket for device %s", t->serial);
            t->close(t);
            goto unregister;
        }

        /* Notify Host ADB Server that new emulator instance device is
         * listening on port XXXX. According to protocol the format is
         * following "host:emulator:<port>", but we provide more information:
         * "host:emulator:<port>:<serial>", so in future it can help to bind
         * serial to port.
         * https://android.googlesource.com/platform/packages/modules/adb/+/refs/tags/android-12.0.0_r1/SERVICES.TXT#31
         */
        host_cmd = android::base::StringPrintf("host:emulator:%u:%s",
                                               port_map[std::string(t->serial)],
                                               t->serial);

        fd = _adb_connect(host_cmd, &error);
        if (fd >= 0) {
            ReadOrderlyShutdown(fd);
            adb_close(fd);
        }

        t->sfd = emu_fd;
        t->ref_count = 1;
        if (!adb_thread_create(usb2emulator_read_thread, t)) {
            fatal_errno("cannot create write_transport thread");
        }

        fdevent_install(&(t->transport_fde), t->sfd, emulator_socket_accept, t);
        fdevent_set(&(t->transport_fde), FDE_READ);
        return;
    }

unregister:
    D("transport: %s removing and free'ing", t->serial);

    fdevent_remove(&(t->transport_fde));
    adb_close(t->fd);
    adb_close(t->sfd);

    {
        std::lock_guard<std::mutex> lock(transport_lock);
        transport_list.remove(t);
    }

    if (t->product)
        free(t->product);
    if (t->serial)
        free(t->serial);
    if (t->model)
        free(t->model);
    if (t->device)
        free(t->device);
    if (t->devpath)
        free(t->devpath);

    delete t;
}

static void transport_unref(atransport* t) {
    CHECK(t != nullptr);

    std::lock_guard<std::mutex> lock(transport_lock);
    CHECK_GT(t->ref_count, 0u);
    t->ref_count--;
    if (t->ref_count == 0) {
        tmsg m = {.transport = t};

        D("transport: %s unref (kicking and closing)", t->serial);
        t->close(t);

        if(adb_write(transport_registration_send, &m, sizeof(m)) != sizeof(m)) {
            fatal_errno("cannot write transport registration socket\n");
        }
    } else {
        D("transport: %s unref (count=%zu)", t->serial, t->ref_count);
    }
}

void init_transport_registration(void)
{
    int s[2];
    struct sigaction stat_act = {0};

    if(adb_socketpair(s)){
        fatal_errno("cannot open transport registration socketpair");
    }
    D("socketpair: (%d,%d)", s[0], s[1]);

    transport_registration_send = s[0];
    transport_registration_recv = s[1];

    fdevent_install(&transport_registration_fde,
                    transport_registration_recv,
                    transport_registration_func,
                    0);

    fdevent_set(&transport_registration_fde, FDE_READ);

    // Install transports statistic handler
    stat_act.sa_handler = &print_transport_stat,
    sigemptyset(&(stat_act.sa_mask));
    sigaction(SIGUSR1, &stat_act, nullptr);
}

/* invoked by usb_linux.cpp on device hot-plug/unplug from poll thread */

void register_usb_transport(usb_handle* usb, const char* serial,
                            const char* devpath, unsigned writeable)
{
    atransport* t;
    tmsg m;

    if(!writeable) {
        D("Read-only USB device can't be exported, check permissions");
        usb_release(usb);
        return;
    }

    t = new atransport();

    D("transport: %p init'ing for usb_handle %p (sn='%s')", t, usb,
      serial ? serial : "");
    init_usb_transport(t, usb, kCsAny);
    t->online = 0;

    if(serial) {
        t->serial = strdup(serial);
    }

    if (devpath) {
        t->devpath = strdup(devpath);
    }

    acc_dev_exp++;

    std::unique_lock<std::mutex> lock(transport_lock);
    transport_list.push_back(t);
    lock.unlock();

    m.transport = t;
    m.action = 1;
    if (adb_write(transport_registration_send, &m, sizeof(m)) != sizeof(m)) {
        fatal_errno("cannot write transport registration socket\n");
    }
}

static void usb_close_thread(void* arg) {
    usb_handle *usb = reinterpret_cast<usb_handle*>(arg);

    D("usb_close_thread(): closing %p", usb);
    usb_close(usb);
}

void unregister_usb_transport(usb_handle *usb)
{
    /* This function invoked only for unregistered handles (read only or
    * filtered out). So no need to sync with transport registration thread.
    * Caller might hold handles lock, hence close can't be done here.
    */
    adb_thread_create(usb_close_thread, usb);
}

// Check if all of the USB transports are connected.
bool iterate_transports(std::function<bool(const atransport*)> fn) {
    std::lock_guard<std::mutex> lock(transport_lock);
    for (const auto& t : transport_list) {
        if (!fn(t)) {
            return false;
        }
    }
    return true;
}
