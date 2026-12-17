# Game layer (PLANNING.md §2.1): the pure simulation and the client-side
# interpolator. No sockets, no clock reads, no raylib.
add_library(p2p_game STATIC
    interpolator.cpp
    predictor.cpp
    simulation.cpp)

target_include_directories(p2p_game PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(p2p_game PUBLIC p2p_protocol)
p2p_target_defaults(p2p_game)
