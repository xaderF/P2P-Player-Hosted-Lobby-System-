include(FetchContent)

FetchContent_Declare(googletest
    URL https://github.com/google/googletest/releases/download/v1.15.2/googletest-1.15.2.tar.gz
    URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SYSTEM)  # treat gtest headers as system headers: our -Werror flags don't apply to them
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)

include(GoogleTest)

# ---------------------------------------------------------------------------
# Unit tests: one file per module, one test binary.
# ---------------------------------------------------------------------------
add_executable(p2p_tests
    platform/address_test.cpp
    platform/clock_test.cpp
    platform/fd_test.cpp
    platform/udp_socket_test.cpp
    platform/version_test.cpp
    wire/buffer_test.cpp
    wire/header_test.cpp
    wire/seq_test.cpp
    transport/ack_tracker_test.cpp
    transport/connection_test.cpp
    transport/endpoint_test.cpp
    transport/net_sim_test.cpp
    transport/reliable_receiver_test.cpp
    transport/rtt_test.cpp
    transport/socket_endpoint_test.cpp
    protocol_test.cpp)

target_include_directories(p2p_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(p2p_tests PRIVATE p2p_protocol GTest::gmock GTest::gtest_main)
p2p_target_defaults(p2p_tests)
gtest_discover_tests(p2p_tests)

# ---------------------------------------------------------------------------
# CLI smoke tests: every executable builds, runs, and handles its flags.
# ---------------------------------------------------------------------------
foreach(app IN ITEMS matchmaker peer_client netlab)
    add_test(NAME cli.${app}.version COMMAND ${app} --version)
    set_tests_properties(cli.${app}.version PROPERTIES
        PASS_REGULAR_EXPRESSION "^${app} ${PROJECT_VERSION}\n$")

    add_test(NAME cli.${app}.help COMMAND ${app} --help)
    set_tests_properties(cli.${app}.help PROPERTIES
        PASS_REGULAR_EXPRESSION "usage: ${app}")

    add_test(NAME cli.${app}.no_args COMMAND ${app})
    set_tests_properties(cli.${app}.no_args PROPERTIES
        PASS_REGULAR_EXPRESSION "not implemented yet")

    # Unknown flags must exit non-zero (2).
    add_test(NAME cli.${app}.rejects_unknown_flag COMMAND ${app} --bogus)
    set_tests_properties(cli.${app}.rejects_unknown_flag PROPERTIES WILL_FAIL TRUE)
endforeach()

add_test(NAME cli.udp_echo.help COMMAND udp_echo --help)
set_tests_properties(cli.udp_echo.help PROPERTIES PASS_REGULAR_EXPRESSION "usage: udp_echo")
add_test(NAME cli.udp_echo.rejects_bad_args COMMAND udp_echo send not-an-address hi)
set_tests_properties(cli.udp_echo.rejects_bad_args PROPERTIES WILL_FAIL TRUE)
