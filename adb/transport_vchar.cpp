/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define TRACE_TAG TRANSPORT

#include "sysdeps.h"
#include "transport.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include <condition_variable>
#include <mutex>

#include "adb.h"
#include "adb_io.h"

static long unsigned max_pkt_size;

static bool vchar_new_connection = true;
static std::condition_variable vchar_notify;
static std::mutex vchar_lock;

static int remote_read(apacket *p, atransport *t)
{
    unsigned char* buf = p->data;
    unsigned length;

    D("read-vchar: getting header fd=%d len=%zu", t->sfd, sizeof(amessage));

    if (adb_read(t->sfd, &p->msg, sizeof(amessage)) != sizeof(amessage)) {
        D("remote vchar: read terminated (message) error %d", errno);
        return -1;
    }

    if (check_header(p, t)) {
        D("bad header: terminated (data)");
        return -1;
    }

    length = p->msg.data_length;
    D("read-vchar: getting data fd=%d len=%u", t->sfd, length);

    while (length > 0) {
        unsigned r = (length > max_pkt_size) ? max_pkt_size : length;

        D("read-vchar: about to read data chunk fd=%d len=%u", t->sfd, r);
        if (adb_read(t->sfd, buf, r) != (int) r) {
            D("remote vchar: read terminated (data) error %d", errno);
            return -1;
        }

        buf += r;
        length -= r;
    }

    if (check_data(p)) {
        D("bad data: terminated (data)");
        return -1;
    }

    return 0;
}

static int remote_write(apacket *p, atransport *t)
{
    unsigned length = p->msg.data_length;
    const unsigned char* buf = p->data;

    D("write-vchar: header fd=%d len=%zu", t->sfd, sizeof(amessage));
    if (adb_write(t->sfd, &p->msg, sizeof(amessage)) != sizeof(amessage)) {
        D("remote vchar: write terminated (message) error %d", errno);
        return -1;
    }

    D("write-vchar: data fd=%d len=%u", t->sfd, length);
    while (length > 0) {
        unsigned w = (length > max_pkt_size) ? max_pkt_size : length;

        D("write-vchar: about to write data chunk fd=%d len=%u", t->sfd, w);
        if (adb_write(t->sfd, buf, w) != (int) w) {
            D("remote vchar: write terminated (data) error %d", errno);
            return -1;
        }

        buf += w;
        length -= w;
    }

    return 0;
}

static void vchar_close(atransport *t)
{
    int fd = t->sfd;

    D("close vchar transport fd=%d", fd);
    if (fd != -1) {
        t->sfd = -1;

        char buf[max_pkt_size + 1] = {0};

        /* kill remote reader by sending buffer with size more than it
         * expects, vchar will return error for this read
         */
        adb_write(fd, buf, sizeof(buf));

        adb_shutdown(fd);
        adb_close(fd);

        vchar_lock.lock();
        vchar_new_connection = true;
        vchar_lock.unlock();
        vchar_notify.notify_one();
    }
}

void init_vchar_transport(atransport *t, int fd)
{
    t->SetKickFunction(vchar_close);
    t->close = vchar_close;
    t->read_from_remote = remote_read;
    t->write_to_remote = remote_write;
    t->sfd = fd;
    t->sync_token = 1;
    t->connection_state = kCsOffline;
    t->type = kTransportLocal;
}

static void vchar_thread(void* arg) {
    /* 'hello' request to open ADB session to other VM */
    static const char _hello_req[] = "hello";
    const char *path = (char *) (uintptr_t) arg;
    int ret;
    int fd;

    adb_thread_setname("vchar discover");
    D("transport: vchar_thread() starting");

    for (;;) {
        /* Open vchar device */
        fd = adb_open(path, O_RDWR);
        if (fd < 0) {
            /* For some reason vchar device can't be opened ring now,
             * lets wait and try again */
            D("Failed to open vchar device %s: %d", path, errno);
            adb_sleep_ms(1500);
            continue;
        }

        /* TODO:
         * Read the maximum packet size from vchar device
         */
        max_pkt_size = 1024;
        char tmp[max_pkt_size];
        memcpy(tmp, _hello_req, sizeof(_hello_req));

        /* Perform the handshake */
        do {
            /* Try to find the MTU of current vchar configuration */
            ret = adb_write(fd, tmp, max_pkt_size);
            if (ret != (int) max_pkt_size) {
                /* vchar returns EINVAL when buffer is too big */
                if (errno == EINVAL) {
                    max_pkt_size--;
                } else {
                    D("Unknown error while sending handshake pkg %s: %d", path, errno);
                    break;
                }
            } else {
                D("Found the MTU for vchar device %s: %lu", path, max_pkt_size);
                goto got_mtu;
            }
        } while (max_pkt_size > sizeof(_hello_req));

        D("Unable to send the '%s' request over vchar %s.", _hello_req, path);
        adb_close(fd);
        adb_sleep_ms(3000);
        continue;

got_mtu:
        /* Wait for the response. In the response we expect to receive the same data */
        memset(tmp, 0, sizeof(tmp));

        do {
            /* Some messages leftovers might be in rx queue,
             * continue to read even if size is not correct.
             */
            ret = adb_read(fd, tmp, max_pkt_size);
        } while ((ret > 0) && memcmp(tmp, _hello_req, strlen(_hello_req)));

        if (ret <= 0) {
           D("Accepting ADB connection has failed, resp: %s", tmp);
           adb_close(fd);
        } else {
            /* Now we know the mtu supported by this device, keep maximum
             * possible for the cases when we want reset connection, for
             * normal transfers use (mtu - 1).
             */
            max_pkt_size--;
            /* Register the transport, and start the exchange. */
            std::string serial = android::base::StringPrintf("vchar:%s", path);
            if (register_vchar_transport(fd, serial.c_str(), path) != 0) {
                D("Registration for vchar transport failed");
                adb_close(fd);
            } else {
                std::unique_lock<std::mutex> lock(vchar_lock);
                vchar_new_connection = false;
                while (!vchar_new_connection) {
                    vchar_notify.wait(lock);
                }
                lock.unlock();
            }
        }
    }

    D("transport: vchar_thread() exiting");
    return;
}

void vchar_init(void)
{
    const char *path = getenv("ADB_VCHAR_PATH");

    if (!path) {
        D("Warning: ADB_VCHAR_PATH is not set, "
          "skip initialization of vchar transport");
        return;
    }

    D("transport: vchar [%s] init", path);
    if (!adb_thread_create(vchar_thread, (void *) (uintptr_t) path)) {
        fatal_errno("cannot create vchar thread");
    }
}
