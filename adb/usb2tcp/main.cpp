/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define TRACE_TAG ADB

#include "sysdeps.h"

#include <getopt.h>
#include <thread>

#include "adb.h"
#include "adb_utils.h"
#include "adb_client.h"

#include <android-base/file.h>

extern std::string serial_filter;
extern std::string usb_filter;

std::string adb_version() {
    return android::base::StringPrintf("Android Debug Bridge USB to TCP exporter"
                                       " version %d.%d.%d\n Revision %s\n",
                                       ADB_VERSION_MAJOR, ADB_VERSION_MINOR,
                                       ADB_SERVER_VERSION, ADB_REVISION);
}

int usage() {
    fprintf(stderr, "%s\n", adb_version().c_str());
    fprintf(stderr,
        " -u <usb device path>          - Export discovered usb adb devices only with matching usb path.\n"
        "                                 USB path format: '<bus-id>-<port-id>', check '/sys/bus/usb/devices'\n"
        " -s <specific device>          - Export discovered usb devices only with matching serial number.\n"
        "                                 Overrides ANDROID_SERIAL environment variable.\n"
        " -H                            - Name of adb server host (default: localhost)\n"
        " -P                            - Port of adb server (default: 5037) Overrides ANDROID_ADB_SERVER_PORT\n"
        "\n"
        "environment variables:\n"
        "  ADB_TRACE                    - Print debug information. A comma separated list of the following values\n"
        "                                 1 or all, adb, sockets, packets, rwx, usb, sync, sysdeps, transport, jdwp\n"
        "  ANDROID_SERIAL               - The serial number to connect to. -s takes priority over this if given.\n"
        "  ANDROID_ADB_SERVER_PORT      - Port of adb server. (default: 5037)\n"
        );

    return 1;
}

int main(int argc, char** argv)
{
    int ack_reply_fd = -1;

    close_stdin();
    adb_trace_init(argv);

    /* Validate and assign the server port */
    const char* server_port_str = getenv("ANDROID_ADB_SERVER_PORT");
    int server_port = DEFAULT_ADB_PORT;
    if (server_port_str && strlen(server_port_str) > 0) {
        server_port = strtol(server_port_str, nullptr, 0);
        if (server_port <= 0 || server_port > 65535) {
            fprintf(stderr,
                    "adb: Env var ANDROID_ADB_SERVER_PORT must be a positive number less than 65536. Got \"%s\"\n",
                    server_port_str);
            return usage();
        }
    }

    while (true) {
        static struct option opts[] = {
            {"version", no_argument, nullptr, 'v'},
            {"reply-fd", required_argument, nullptr, 'r'},
            {0},
        };

        int option_index = 0;
        int c = getopt_long(argc, argv, "vP:H:s:u:", opts, &option_index);
        if (c == -1) {
            break;
        } else if (c == '?') {
            return usage();
        }

        switch (c) {
        case 'v':
            printf("%s", adb_version().c_str());
            return 0;
        case 'P':
            server_port = (int) strtol(optarg, NULL, 0);
            if (server_port <= 0 || server_port > 65535) {
                fprintf(stderr,
                        "adb: port number must be a positive number less than 65536. Got \"%s\"\n",
                        optarg);
                return usage();
            }
            break;
        case 'H':
            adb_set_tcp_name(optarg);
            break;
        case 's':
            serial_filter = optarg;
            break;
        case 'u':
            usb_filter = optarg;
            usb_filter.insert(0, "usb:");
            break;
        case 'r':
            ack_reply_fd = strtol(optarg, nullptr, 10);
            if (ack_reply_fd <= 2) {
                fprintf(stderr, "adb: invalid reply fd \"%s\"\n", optarg);
                return usage();
            }
            break;
        default:
            return 1;
        }
    }

    adb_set_tcp_specifics(server_port);

    signal(SIGPIPE, SIG_IGN);
    init_transport_registration();

    usb_init();
    D("USB initialized");

    if (ack_reply_fd != -1) {
        // Wait for the USB scan to complete before notifying the parent that we're up.
        // We need to perform this in a thread, because we would otherwise block the event loop.
        std::thread notify_thread([ack_reply_fd]() {
            adb_wait_for_device_initialization();

            // TODO(danalbert): Can't use SendOkay because we're sending "OK\n", not
            // "OKAY".
            if (!android::base::WriteStringToFd("OK\n", ack_reply_fd)) {
                fatal_errno("error writing ACK to fd %d", ack_reply_fd);
            }
            unix_close(ack_reply_fd);
        });
        notify_thread.detach();
    }

    fdevent_loop();

    return 0;
}
