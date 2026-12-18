// Copyright (C) 2015-2023 Bayerische Motoren Werke Aktiengesellschaft (BMW AG)
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include <sys/types.h>
#include <sys/stat.h>
#include <signal.h>
#include <unistd.h>
#include <thread>
#include <iostream>

#include <vsomeip/vsomeip.hpp>
#include <vsomeip/internal/logger.hpp>

#ifdef USE_DLT
#include <dlt/dlt.h>
#endif

static std::shared_ptr<vsomeip::application> its_application;

#ifndef VSOMEIP_ENABLE_SIGNAL_HANDLING
/*
 * Consume signals synchronously until asked to stop the daemon.
 * main() blocks them in every thread, so they are only ever delivered here.
 */
void routingmanagerd_handle_signals() {
    sigset_t its_signals;
    sigemptyset(&its_signals);
    sigaddset(&its_signals, SIGINT);
    sigaddset(&its_signals, SIGTERM);
    sigaddset(&its_signals, SIGUSR1);
    sigaddset(&its_signals, SIGUSR2);

    while (true) {
        int its_signal(0);
        if (sigwait(&its_signals, &its_signal) != 0) {
            continue;
        }

        auto its_routing_state{vsomeip::routing_state_e::RS_UNKNOWN};
        switch (its_signal) {
        case SIGUSR1:
            its_routing_state = vsomeip::routing_state_e::RS_SUSPENDED;
            break;
        case SIGUSR2:
            its_routing_state = vsomeip::routing_state_e::RS_RESUMED;
            break;
        default:
            its_application->stop();
            return;
        }

        VSOMEIP_INFO << "Received signal for setting routing_state to: 0x" << std::hex << static_cast<int>(its_routing_state);
        its_application->set_routing_state(its_routing_state);
    }
}
#endif

/*
 * Create a vsomeip application object and start it.
 */
int routingmanagerd_process(bool _is_quiet) {
#ifdef USE_DLT
    if (!_is_quiet)
        DLT_REGISTER_APP(VSOMEIP_LOG_DEFAULT_APPLICATION_ID, VSOMEIP_LOG_DEFAULT_APPLICATION_NAME);
#else
    (void)_is_quiet;
#endif

    std::shared_ptr<vsomeip::runtime> its_runtime = vsomeip::runtime::get();

    if (!its_runtime) {
        return -1;
    }

    // Create the application object, and initialize it before signals are handled
    its_application = its_runtime->create_application("routingmanagerd");
    if (!its_application->init()) {
        return -1;
    }

    if (!its_application->is_routing()) {
        VSOMEIP_ERROR << "routingmanagerd has not been configured as routing - abort";
        return -1;
    }

#ifndef VSOMEIP_ENABLE_SIGNAL_HANDLING
    std::thread its_application_thread([] { its_application->start(); });
    routingmanagerd_handle_signals();
    its_application_thread.join();
#else
    its_application->start();
#endif
    return 0;
}

/*
 * Parse command line options
 * -h | --help          print usage information
 * -d | --daemonize     start background processing by forking the process
 * -q | --quiet         do _not_ use dlt logging
 *
 * and start processing.
 */
int main(int argc, char** argv) {
#ifndef VSOMEIP_ENABLE_SIGNAL_HANDLING
    // Block all signals
    sigset_t mask;
    sigfillset(&mask);
    sigprocmask(SIG_SETMASK, &mask, NULL);
#endif
    bool must_daemonize(false);
    bool is_quiet(false);
    if (argc > 1) {
        for (int i = 0; i < argc; i++) {
            std::string its_argument(argv[i]);
            if (its_argument == "-d" || its_argument == "--daemonize") {
                must_daemonize = true;
            } else if (its_argument == "-q" || its_argument == "--quiet") {
                is_quiet = true;
            } else if (its_argument == "-h" || its_argument == "--help") {
                std::cout << "usage: " << argv[0] << " [-h|--help][-d|--daemonize][-q|--quiet]" << std::endl;
                return 0;
            }
        }
    }

    /* Fork the process if processing shall be done in the background */
    if (must_daemonize) {
        pid_t its_process, its_signature;

        its_process = fork();

        if (its_process < 0) {
            return EXIT_FAILURE;
        }

        if (its_process > 0) {
            return EXIT_SUCCESS;
        }

        umask(0111);

        its_signature = setsid();
        if (its_signature < 0) {
            return EXIT_FAILURE;
        }
    }

    return routingmanagerd_process(is_quiet);
}
