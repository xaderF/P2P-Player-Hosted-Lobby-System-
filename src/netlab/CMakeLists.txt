add_executable(netlab
    main.cpp
    process.cpp
    scenario.cpp)

target_include_directories(netlab PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(netlab PRIVATE p2p_platform)
p2p_target_defaults(netlab)
# Scenarios drive these; build them whenever netlab is built.
add_dependencies(netlab peer_client matchmaker)
