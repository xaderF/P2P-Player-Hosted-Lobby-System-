# Phase 1 dev tool, not part of the shipped apps.
add_executable(udp_echo
    main.cpp)

target_link_libraries(udp_echo PRIVATE p2p_wire p2p_platform)
p2p_target_defaults(udp_echo)
