add_executable(peer_client
    main.cpp)

target_link_libraries(peer_client PRIVATE p2p_protocol)
p2p_target_defaults(peer_client)
