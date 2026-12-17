// Copyright (C) 2026 GM GLOBAL TECHNOLOGY OPERATIONS LLC ALL RIGHTS RESERVED.
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at http://mozilla.org/MPL/2.0/.

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>

#include <gtest/gtest.h>

#include "../../../implementation/configuration/include/configuration_impl.hpp"

namespace {

// 10.0.0.1:30509 hosts a service without per-method timings.
// 10.0.0.2:30510 hosts a service with a non-zero retention time for method 0x0001.
const char* const kServices = R"(
    "services" :
    [
        {
            "service" : "0x1234",
            "instance" : "0x0001",
            "unicast" : "10.0.0.1",
            "unreliable" : "30509"
        },
        {
            "service" : "0x1235",
            "instance" : "0x0001",
            "unicast" : "10.0.0.2",
            "unreliable" : "30510",
            "debounce-times" :
            {
                "requests" : { "0x0001" : { "debounce-time" : "0", "maximum-retention-time" : "10" } }
            }
        }
    ])";

const char* const kZeroDefaultTimings = R"(
    "npdu-default-timings" :
    {
        "debounce-time-request" : "0",
        "debounce-time-response" : "0",
        "max-retention-time-request" : "0",
        "max-retention-time-response" : "0"
    },)";

std::string temp_dir() {
    if (const char* tmp = std::getenv("TEST_TMPDIR")) {
        return std::string(tmp) + "/";
    }
    return "/tmp/";
}

class configuration_npdu_test : public ::testing::Test {
protected:
    void load(const std::string& _default_timings) {
        config_path_ = temp_dir() + "ut_configuration_npdu.json";

        std::ofstream out(config_path_);
        ASSERT_TRUE(out.is_open()) << "Failed to create config file: " << config_path_;
        out << R"({
    "unicast" : "127.0.0.1",
    "logging" : { "level" : "warning", "console" : "false", "file" : { "enable" : "false" } },
    "applications" : [ { "name" : "npdu_test", "id" : "0x1277" } ],
    "routing" : "npdu_test",
    "service-discovery" : { "enable" : "false" },)"
            << _default_timings << kServices << "\n}";
        out.close();

#if defined(__linux__) || defined(__QNX__)
        unsetenv("VSOMEIP_CONFIGURATION");
#endif

        config_ = std::make_shared<vsomeip_v3::cfg::configuration_impl>(config_path_);
        ASSERT_TRUE(config_->load("npdu_test"));
    }

    void TearDown() override {
        config_.reset();
        std::remove(config_path_.c_str());
    }

    std::string config_path_;
    std::shared_ptr<vsomeip_v3::cfg::configuration_impl> config_;
};

TEST_F(configuration_npdu_test, zero_default_timings_disable_npdu_for_plain_remote) {
    load(kZeroDefaultTimings);
    EXPECT_FALSE(config_->has_npdu_timing_requests("10.0.0.1", 30509));
}

TEST_F(configuration_npdu_test, per_method_timing_enables_npdu_for_its_remote) {
    load(kZeroDefaultTimings);
    EXPECT_TRUE(config_->has_npdu_timing_requests("10.0.0.2", 30510));
}

TEST_F(configuration_npdu_test, zero_default_timings_disable_npdu_for_unknown_remote) {
    load(kZeroDefaultTimings);
    EXPECT_FALSE(config_->has_npdu_timing_requests("10.0.0.3", 30511));
}

TEST_F(configuration_npdu_test, builtin_default_timings_enable_npdu_everywhere) {
    load("");
    EXPECT_TRUE(config_->has_npdu_timing_requests("10.0.0.1", 30509));
    EXPECT_TRUE(config_->has_npdu_timing_requests("10.0.0.3", 30511));
}

} // namespace
