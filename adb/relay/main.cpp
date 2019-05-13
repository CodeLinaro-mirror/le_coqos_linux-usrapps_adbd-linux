/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define TRACE_TAG ADB

#include "sysdeps.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <getopt.h>
#include <sys/prctl.h>
#include <sys/types.h>

#include "adb.h"
#include "adb_auth.h"
#include "adb_utils.h"
#include "transport.h"

static atransport* transports[2];
#define USB_TRANSPORT       transports[0]
#define LOCAL_TRANSPORT     transports[1]

static inline const char *transport_to_string(atransport *t) {
    switch (t->type) {
    case kTransportUsb:
        return "USB";
    case kTransportLocal:
        return "LOCAL";
    default:
        return "UNKNOWN";
    }
}

void forward_packet(apacket *p, atransport *t)
{
    static atransport *dst;

    if (t == USB_TRANSPORT)
        dst = LOCAL_TRANSPORT;
    else if (t == LOCAL_TRANSPORT)
        dst = USB_TRANSPORT;
    else
        LOG(FATAL) << "Message from unknown transport";

    if (!dst) {
        D("Destination transport not yet initialized");
        put_apacket(p);
        return;
    }

    D("FWD [%s] -> [%s]", transport_to_string(t), transport_to_string(dst));
    send_packet(p, dst);
}

void handle_packet(apacket *p, atransport *t)
{
    D("handle_packet() %c%c%c%c", ((char*) (&(p->msg.command)))[0],
            ((char*) (&(p->msg.command)))[1],
            ((char*) (&(p->msg.command)))[2],
            ((char*) (&(p->msg.command)))[3]);

    switch(p->msg.command) {
    case A_SYNC:
        if (p->msg.arg0) {
            send_packet(p, t);
            D("%s transport initialized", transport_to_string(t));
            switch (t->type) {
            case kTransportUsb:
                USB_TRANSPORT = t;
                break;
            case kTransportLocal:
                LOCAL_TRANSPORT = t;
                /* If for some reason LOCAL connection interrupted or
                 * USB transport initialized before LOCAL, the active
                 * USB connection should be restarted. Since there is
                 * no way to sent to adb server FAIL or connection broken
                 * flag, issue new connection requests on behalf of both
                 * sides it will reset state machine and make a new
                 * session.
                 */
                if (USB_TRANSPORT && (USB_TRANSPORT->online)) {
                    D("re-establish connection");
                    send_connect(USB_TRANSPORT);
                    send_connect(LOCAL_TRANSPORT);
                }
                break;
            default:
                // TODO: handle wrong transport
                break;
            }
        } else {
            send_packet(p, t);
            D("%s transport is down", transport_to_string(t));
            switch (t->type) {
            case kTransportUsb:
                USB_TRANSPORT = nullptr;
                /* In case of broken USB connection we can just kick
                 * local transport to let know abdb that connection is over.
                 */
                kick_transport(LOCAL_TRANSPORT);
                break;
            case kTransportLocal:
                LOCAL_TRANSPORT = nullptr;
                break;
            default:
                // TODO: handle wrong transport
                break;
            }
        }
        break;
    case A_CNXN:
        t->online = true;
    default:
        forward_packet(p, t);
    }
}

void local_client_init(const char *host, int port);

int main(int argc, char** argv) {
    const char *host = nullptr;
    int port = -1;

    while (true) {
        static struct option opts[] = {
            {"version", no_argument, nullptr, 'v'},
            {"host", required_argument, nullptr, 'h'},
            {"port", required_argument, nullptr, 'p'},
            {0},
        };

        int option_index = 0;
        int c = getopt_long(argc, argv, "", opts, &option_index);
        if (c == -1) {
            break;
        }

        switch (c) {
        case 'v':
            printf("Android Debug Bridge Relay version %d.%d.%d %s\n",
                   ADB_VERSION_MAJOR, ADB_VERSION_MINOR, ADB_SERVER_VERSION,
                   ADB_REVISION);
            return 0;
        case 'h':
            host = optarg;
            break;
        case 'p':
            port = (int)strtol(optarg, nullptr, 0);
            if ((port <= 0) || errno) {
                LOG(FATAL) << "invalid TCP IP port";
        }
            break;
        default:
            // getopt already prints "adb-relay: invalid option -- %c" for us.
            return 1;
        }
    }

    close_stdin();

#ifndef ADB_NON_ANDROID
    debuggerd_init(nullptr);
#endif
    adb_trace_init(argv);

    D("Starting adbd-relay service");
    signal(SIGPIPE, SIG_IGN);

    init_transport_registration();

    // We need to call this even if auth isn't enabled because the file
    // descriptor will always be open.
    adbd_cloexec_auth_socket();

#ifndef ADB_NON_ANDROID
    drop_privileges(server_port);
#endif

    if (access(USB_FFS_ADB_EP0, F_OK) != 0) {
        LOG(FATAL) << "FFS USB gadget not available";
    }

    // Initialize local transport
    if (!host) {
        vchar_init();
    } else {
        local_client_init(host, port);
    }

    // Initialize USB.
    usb_init();

    D("Ready to handle messages");
    fdevent_loop();

    return 0;
}
