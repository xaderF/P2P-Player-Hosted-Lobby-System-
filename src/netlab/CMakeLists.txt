add_executable(netlab
    main.cpp)

target_link_libraries(netlab PRIVATE p2p_platform)
p2p_target_defaults(netlab)
