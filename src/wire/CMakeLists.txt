add_library(p2p_wire STATIC
    buffer.cpp
    header.cpp)

# Pure byte manipulation: depends on nothing but the standard library.
target_include_directories(p2p_wire PUBLIC "${PROJECT_SOURCE_DIR}/src")
p2p_target_defaults(p2p_wire)
