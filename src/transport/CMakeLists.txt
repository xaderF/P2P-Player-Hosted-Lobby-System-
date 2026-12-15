add_library(p2p_transport STATIC
    ack_tracker.cpp
    connection.cpp
    endpoint.cpp
    net_sim.cpp
    packet_io.cpp
    reliable_receiver.cpp
    rtt.cpp)

target_include_directories(p2p_transport PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_transport PUBLIC p2p_wire p2p_platform)
p2p_target_defaults(p2p_transport)
