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
    platform/line_reader_test.cpp
    platform/signal_pipe_test.cpp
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
    protocol/codec_test.cpp
    game/simulation_test.cpp
    game/interpolator_test.cpp
    game/predictor_test.cpp
    matchmaker/lobby_registry_test.cpp
    matchmaker/matchmaker_server_test.cpp
    matchmaker/matchmaker_load_test.cpp
    matchmaker/rate_limiter_test.cpp
    client/direct_chat_test.cpp
    client/lobby_features_test.cpp
    client/lobby_flow_test.cpp
    client/lobby_model_test.cpp
    client/nat_traversal_test.cpp
    client/options_test.cpp
    client/puncher_test.cpp
    client/relay_io_test.cpp
    client/resilience_test.cpp
    client/state_sync_test.cpp
    fuzz_replay_test.cpp)

target_include_directories(p2p_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_definitions(p2p_tests PRIVATE P2P_FUZZ_CORPUS_DIR="${PROJECT_SOURCE_DIR}/fuzz/corpus")
target_link_libraries(p2p_tests PRIVATE
    p2p_client_core
    p2p_matchmaker_core
    p2p_fuzz_targets
    GTest::gmock
    GTest::gtest_main)
p2p_target_defaults(p2p_tests)
gtest_discover_tests(p2p_tests TEST_FILTER "-MatchmakerLoad.*")

# The load test asserts throughput. ASan's use-after-return mode (on by
# default on Linux since GCC 13 / LLVM 15) gives every call a heap-backed
# fake frame and makes this test's millions of tiny calls ~50x slower
# (2 s -> 100 s+), which measures ASan, not the matchmaker. Every other
# test keeps that check.
add_test(NAME MatchmakerLoad COMMAND p2p_tests --gtest_filter=MatchmakerLoad.*)
set_tests_properties(MatchmakerLoad PROPERTIES
    ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0")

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

    # Unknown flags must exit non-zero (2).
    add_test(NAME cli.${app}.rejects_unknown_flag COMMAND ${app} --bogus)
    set_tests_properties(cli.${app}.rejects_unknown_flag PROPERTIES WILL_FAIL TRUE)
endforeach()

add_test(NAME cli.netlab.no_args COMMAND netlab)
set_tests_properties(cli.netlab.no_args PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.netlab.list COMMAND netlab --list)
set_tests_properties(cli.netlab.list PROPERTIES PASS_REGULAR_EXPRESSION "kill-host")
if(P2P_BUILD_UI)
    # The window is the default; it still needs something to do.
    add_test(NAME cli.peer_client.window_needs_a_mode COMMAND peer_client)
    set_tests_properties(cli.peer_client.window_needs_a_mode PROPERTIES PASS_REGULAR_EXPRESSION "nothing to do")
else()
    add_test(NAME cli.peer_client.requires_headless COMMAND peer_client)
    set_tests_properties(cli.peer_client.requires_headless PROPERTIES PASS_REGULAR_EXPRESSION "run with --headless")
endif()
add_test(NAME cli.peer_client.needs_a_mode COMMAND peer_client --headless)
set_tests_properties(cli.peer_client.needs_a_mode PROPERTIES PASS_REGULAR_EXPRESSION "nothing to do")

add_test(NAME cli.udp_echo.help COMMAND udp_echo --help)
set_tests_properties(cli.udp_echo.help PROPERTIES PASS_REGULAR_EXPRESSION "usage: udp_echo")
add_test(NAME cli.udp_echo.rejects_bad_args COMMAND udp_echo send not-an-address hi)
set_tests_properties(cli.udp_echo.rejects_bad_args PROPERTIES WILL_FAIL TRUE)

# ---------------------------------------------------------------------------
# End-to-end: real processes over loopback UDP (Phase 3 and 4 exit criteria).
# ---------------------------------------------------------------------------
foreach(scenario IN ITEMS direct lobby)
    add_test(NAME e2e.${scenario}
        COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/e2e/run.sh" "${PROJECT_BINARY_DIR}" ${scenario})
    set_tests_properties(e2e.${scenario} PROPERTIES TIMEOUT 60
        PASS_REGULAR_EXPRESSION "PASS ${scenario}:" FAIL_REGULAR_EXPRESSION "FAIL:")
endforeach()

# ---------------------------------------------------------------------------
# netlab: multi-process scenarios (Phase 8), one CTest test each.
# ---------------------------------------------------------------------------
foreach(scenario IN ITEMS 4-players lossy-join kill-host kick matchmaker-restart)
    add_test(NAME netlab.${scenario} COMMAND netlab --bin-dir "${PROJECT_BINARY_DIR}" ${scenario})
    set_tests_properties(netlab.${scenario} PROPERTIES TIMEOUT 90 LABELS netlab)
endforeach()
