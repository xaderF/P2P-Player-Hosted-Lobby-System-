add_library(p2p_platform STATIC
    address.cpp
    clock.cpp
    fd.cpp
    line_reader.cpp
    poller.cpp
    signal_pipe.cpp
    udp_socket.cpp)

target_include_directories(p2p_platform PUBLIC "${PROJECT_SOURCE_DIR}/src")
p2p_target_defaults(p2p_platform)

# Generated header with the project version, usable by every target above.
configure_file(version.hpp.in "${PROJECT_BINARY_DIR}/generated/p2p/version.hpp" @ONLY)
target_include_directories(p2p_platform PUBLIC "${PROJECT_BINARY_DIR}/generated")
