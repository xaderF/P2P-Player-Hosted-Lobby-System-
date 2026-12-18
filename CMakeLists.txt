cmake_minimum_required(VERSION 3.25)

project(p2p_lobby
    VERSION 0.0.1
    DESCRIPTION "Peer-to-peer player-hosted lobby system over raw UDP"
    LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
option(P2P_BUILD_TESTS          "Build unit and smoke tests"                  ON)
option(P2P_WARNINGS_AS_ERRORS   "Treat compiler warnings as errors"           ON)
option(P2P_ENABLE_SANITIZERS    "Build with AddressSanitizer + UBSan (Debug)" ON)
# Off by default so CI and headless work never download or build raylib.
option(P2P_BUILD_UI             "Build the raylib window for peer_client"     OFF)
# libFuzzer binaries (needs a clang with libFuzzer; see fuzz/CMakeLists.txt).
option(P2P_FUZZ                 "Build the libFuzzer targets"                 OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# C++23 for std::expected (see PLANNING.md decision log).
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(Sanitizers)       # global: must also cover third-party code (GoogleTest)
include(CompilerWarnings) # per-target: only our own code
if(P2P_FUZZ)
    # Coverage feedback for libFuzzer in every library, not just the entry
    # points: without it the fuzzer runs blind (cov: 7).
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

# ---------------------------------------------------------------------------
# Libraries (bottom-up, see PLANNING.md §2.1) and executables
# ---------------------------------------------------------------------------
add_subdirectory(src/platform)
add_subdirectory(src/wire)
add_subdirectory(src/transport)
add_subdirectory(src/protocol)
add_subdirectory(src/game)

add_subdirectory(src/matchmaker)
add_subdirectory(src/client)
add_subdirectory(src/netlab)
add_subdirectory(src/tools/udp_echo)
add_subdirectory(fuzz)

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(P2P_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
