add_executable(matchmaker
    main.cpp)

target_link_libraries(matchmaker PRIVATE p2p_protocol)
p2p_target_defaults(matchmaker)
