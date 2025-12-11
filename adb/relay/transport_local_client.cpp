/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define TRACE_TAG TRANSPORT


#include "sysdeps.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "adb.h"
#include "vm_sockets.h"
#include "transport.h"

struct local_client_handle {
    int port;
    std::string host;
    int cid;
};

static int vsock_connect(int cid, int port, std::string *error)
{
    int fd;
    sockaddr_vm addr;
    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_cid = cid;
    addr.svm_port = port;

    fd = socket(AF_VSOCK, SOCK_STREAM, 0);
    if (fd < 0) {
        *error = strerror(errno);
        return -1;
    }

    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr))) {
        *error = strerror(errno);
        unix_close(fd);
        return -1;
   }

   return fd;
}

static void local_client_thread(void* arg) {
    struct local_client_handle *p = (struct local_client_handle *) (uintptr_t) arg;

    adb_thread_setname("local client agent");

    do {
        std::string error = "unknown error";
        adb_pollfd pfd = {0};
        int fd = -1;

        if (p->cid) {
            D("connecting to remote host vsock:%d:%d", p->cid, p->port);
            fd = vsock_connect(p->cid, p->port, &error);
        } else {
            D("connecting to remote host %s:%d", p->host.c_str(), p->port);
            fd = network_connect(p->host.c_str(), p->port, SOCK_STREAM, 0, &error);
            if (fd >= 0) {
                disable_tcp_nagle(fd);
            }
        }

        if (fd < 0) {
            D("connection refused (%s)", error.c_str());
            adb_sleep_ms(1500);
            continue;
        }
        D("connected to remote host on fd %d", fd);

        pfd.fd = dup(fd);
        close_on_exec(fd);
        std::string serial = android::base::StringPrintf("%s:%d", p->host.c_str(), p->port);
        if (register_socket_transport(fd, serial.c_str(), p->port, 0)) {
            adb_close(pfd.fd);
            adb_shutdown(fd);
            adb_close(fd);
            continue;
        }

        /* wait for connection hang up */
        while ((adb_poll(&pfd, 1, -1) != -1) && !(pfd.revents & POLLHUP)) {
             D("poll event: 0x%x", pfd.revents);
        }

        D("connection terminated");
        adb_shutdown(pfd.fd);
        adb_close(pfd.fd);
        /* let transport unregistration finish */
        adb_sleep_ms(100);
    } while (true);
}

void local_client_init(const char *host, int port) {
    struct local_client_handle *arg = new local_client_handle();

    if (!host) {
        LOG(FATAL) << "Remote host address not specified";
        return;
    }

    arg->host = std::string(host);
    arg->port = (port <= 0) ? DEFAULT_ADB_LOCAL_TRANSPORT_PORT : port;
    arg->cid = 0;

    if (!strncmp(host, "vsock", 5)) {
        const char *cid_str = strchr(host,':');

        if (cid_str)
            arg->cid = atoi(++cid_str);
        if (!arg->cid)
            LOG(FATAL) << "Remote vsock CID not specified.";
        if (arg->cid < 0)
            LOG(FATAL) << "Remote vsock CID must be positive integer value.";
    }

    if (!adb_thread_create(local_client_thread, (void *) (uintptr_t) arg)) {
        LOG(FATAL) << "cannot create local client transport thread";
    }
}
