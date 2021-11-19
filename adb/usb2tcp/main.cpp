/*
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

#define TRACE_TAG ADB

#include "sysdeps.h"

#include <getopt.h>

#include "adb.h"
#include "adb_utils.h"
#include "adb_client.h"

std::string adb_version() {
    return android::base::StringPrintf("Android Debug Bridge USB to TCP exporter"
                                       " version %d.%d.%d\n Revision %s\n",
                                       ADB_VERSION_MAJOR, ADB_VERSION_MINOR,
                                       ADB_SERVER_VERSION, ADB_REVISION);
}

/* Functions invoked by usb_linux.cpp on device hot-plug/unplug */

void register_usb_transport(usb_handle* usb, const char* serial,
                            const char* devpath, unsigned writeable)
{

}

void unregister_usb_transport(usb_handle *usb)
{

}

int usage() {
    fprintf(stderr, "%s\n", adb_version().c_str());
    fprintf(stderr,
        " -s <specific device>          - directs command to the device or emulator with the given\n"
        "                                 serial number or qualifier. Overrides ANDROID_SERIAL\n"
        "                                 environment variable.\n"
        " -H                            - Name of adb server host (default: localhost)\n"
        " -P                            - Port of adb server (default: 5037)\n"
        "\n"
        "environment variables:\n"
        "  ADB_TRACE                    - Print debug information. A comma separated list of the following values\n"
        "                                 1 or all, adb, sockets, packets, rwx, usb, sync, sysdeps, transport, jdwp\n"
        "  ANDROID_SERIAL               - The serial number to connect to. -s takes priority over this if given.\n"
        );

    return 1;
}

int main(int argc, char** argv)
{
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
            {0},
        };

        int option_index = 0;
        int c = getopt_long(argc, argv, "vP:H:", opts, &option_index);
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
        default:
            return 1;
        }
    }

    adb_set_tcp_specifics(server_port);

    signal(SIGPIPE, SIG_IGN);

    usb_init();
    D("USB initialized");

    fdevent_loop();

    return 0;
}
