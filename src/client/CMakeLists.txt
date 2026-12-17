# Everything but main(), so tests can drive the client in-process.
add_library(p2p_client_core STATIC
    app.cpp
    client_session.cpp
    host_session.cpp
    lobby_model.cpp
    matchmaker_client.cpp
    options.cpp
    puncher.cpp
    relay_io.cpp
    ui_action.cpp)

target_include_directories(p2p_client_core PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_client_core PUBLIC p2p_protocol p2p_game)
p2p_target_defaults(p2p_client_core)

add_executable(peer_client
    main.cpp)

target_link_libraries(peer_client PRIVATE p2p_client_core)
p2p_target_defaults(peer_client)

# The raylib window (PLANNING.md §2.2, ui/). Only peer_client links it: the
# libraries above stay raylib-free, so tests never need it.
if(P2P_BUILD_UI)
    include(FetchContent)
    set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(BUILD_GAMES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(raylib
        URL https://github.com/raysan5/raylib/archive/refs/tags/5.5.tar.gz
        URL_HASH SHA256=aea98ecf5bc5c5e0b789a76de0083a21a70457050ea4cc2aec7566935f5e258e
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SYSTEM)  # our -Werror flags don't apply to raylib's headers
    FetchContent_MakeAvailable(raylib)

    target_sources(peer_client PRIVATE ui/window.cpp)
    target_compile_definitions(peer_client PRIVATE P2P_WITH_UI=1)
    target_link_libraries(peer_client PRIVATE raylib)
endif()
