# Copyright (C) 2025 Bayerische Motoren Werke Aktiengesellschaft (BMW AG)
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at http://mozilla.org/MPL/2.0/.

project(test_with_fake_sockets LANGUAGES CXX)

# Configure necessary files into the build directory.
set(configuration_files
    multiple_client_one_process.json
    routing_ready.json
)
configure_files("${configuration_files}")

# Protocol command types live in libvsomeip3 but are not exported,
# Compile the .cpp files into this test
set(VSIP_PROTOCOL_SRCS
    ../../../implementation/protocol/src/command.cpp
    ../../../implementation/protocol/src/config_command.cpp
    ../../../implementation/protocol/src/routing_info_command.cpp
    ../../../implementation/protocol/src/routing_info_entry.cpp
)

# Add test executable.
add_executable(${PROJECT_NAME}
    helpers/app.cpp
    helpers/base_fake_socket_fixture.cpp
    helpers/command_message.cpp
    helpers/fake_tcp_socket_handle.cpp
    helpers/service_state.cpp
    helpers/socket_manager.cpp
    helpers/to_string.cpp
    main.cpp
    test_connection_restoration.cpp
    test_routing_ready_handler.cpp
    test_write_buffer_count.cpp
    ${VSIP_PROTOCOL_SRCS}
)

targets_link_default_libraries("${PROJECT_NAME}")
targets_add_default_dependencies("${PROJECT_NAME}")

add_custom_test(NAME ${PROJECT_NAME} COMMAND ${CMAKE_CURRENT_BINARY_DIR}/${PROJECT_NAME} TIMEOUT 180)
