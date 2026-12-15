add_library(p2p_protocol STATIC
    layer.cpp)

target_include_directories(p2p_protocol PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_protocol PUBLIC p2p_transport)
p2p_target_defaults(p2p_protocol)
