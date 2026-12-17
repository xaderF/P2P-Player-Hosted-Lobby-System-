# Everything but main(), so tests can drive the client in-process.
add_library(p2p_client_core STATIC
    app.cpp
    client_session.cpp
    host_session.cpp
    matchmaker_client.cpp
    options.cpp
    puncher.cpp
    relay_io.cpp)

target_include_directories(p2p_client_core PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_client_core PUBLIC p2p_protocol p2p_game)
p2p_target_defaults(p2p_client_core)

add_executable(peer_client
    main.cpp)

target_link_libraries(peer_client PRIVATE p2p_client_core)
p2p_target_defaults(peer_client)
