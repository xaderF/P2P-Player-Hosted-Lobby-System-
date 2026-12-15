# Request handling as a library, so tests can run it without sockets.
add_library(p2p_matchmaker_core STATIC
    lobby_registry.cpp
    matchmaker_server.cpp
    rate_limiter.cpp)

target_include_directories(p2p_matchmaker_core PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_matchmaker_core PUBLIC p2p_protocol)
p2p_target_defaults(p2p_matchmaker_core)

add_executable(matchmaker
    main.cpp)

target_link_libraries(matchmaker PRIVATE p2p_matchmaker_core)
p2p_target_defaults(matchmaker)
