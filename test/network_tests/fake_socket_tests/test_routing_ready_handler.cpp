// Copyright (C) 2026 GM GLOBAL TECHNOLOGY OPERATIONS LLC ALL RIGHTS RESERVED.
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include "helpers/base_fake_socket_fixture.hpp"
#include "helpers/app.hpp"
#include "helpers/service_state.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <future>

namespace vsomeip_v3::testing {

static std::string const routingmanager_name_{"routing_ready_router"};

struct test_routing_ready_handler : public base_fake_socket_fixture {
    test_routing_ready_handler() {
        use_configuration("multiple_client_one_process.json");
        ::setenv(("VSOMEIP_CONFIGURATION_" + routingmanager_name_).c_str(), "routing_ready.json", 0);
        create_app(routingmanager_name_);
    }
};

// SD is disabled in routing_ready.json, so the fake netlink connector's
// "interface up" makes routing ready and invokes the routing-ready handler. offer_service takes the same state lock
// as the netlink path, so this hangs if the handler runs under that lock.
TEST_F(test_routing_ready_handler, may_offer_from_routing_ready_handler) {
    app* its_router = find_app(routingmanager_name_);
    ASSERT_NE(its_router, nullptr);

    service_instance const its_service{0x3344, 0x1};
    std::promise<void> its_offered;
    auto its_offered_future = its_offered.get_future();
    std::atomic_bool its_called{false};
    its_router->set_routing_ready_handler([&] {
        if (its_called.exchange(true)) {
            return;
        }
        its_router->offer(its_service);
        its_offered.set_value();
    });

    ASSERT_EQ(start_client(routingmanager_name_), its_router);
    EXPECT_EQ(its_offered_future.wait_for(std::chrono::seconds(3)), std::future_status::ready);
}

} // namespace vsomeip_v3::testing
