add_library(p2p_transport STATIC
    layer.cpp)

target_include_directories(p2p_transport PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_transport PUBLIC p2p_wire)
p2p_target_defaults(p2p_transport)
