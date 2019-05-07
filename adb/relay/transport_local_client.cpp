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
#include "transport.h"

struct local_client_handle {
    int port;
    std::string host;
};


static void local_client_thread(void* arg) {
    struct local_client_handle *p = (struct local_client_handle *) (uintptr_t) arg;

    adb_thread_setname("local client agent");

    do {
        std::string error = "unknown error";
        adb_pollfd pfd = {0};
        int fd;

        D("connecting to remote host %s:%d", p->host.c_str(), p->port);
        fd = network_connect(p->host.c_str(), p->port, SOCK_STREAM, 0, &error);
        if (fd < 0) {
            D("connection refused (%s)", error.c_str());
            adb_sleep_ms(1500);
            continue;
        }
        D("connected to remote host on fd %d", fd);

        pfd.fd = dup(fd);
        close_on_exec(fd);
        disable_tcp_nagle(fd);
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

    if (!host)
        LOG(FATAL) << "Remote host address not specified";

    arg->host = std::string(host);
    arg->port = (port <= 0) ? DEFAULT_ADB_LOCAL_TRANSPORT_PORT : port;

    if (!adb_thread_create(local_client_thread, (void *) (uintptr_t) arg)) {
        LOG(FATAL) << "cannot create local client transport thread";
    }
}
