# Fuzz targets (PLANNING.md Phase 8). The targets themselves are a library,
# also linked into p2p_tests for a seeded replay on every build. With
# P2P_FUZZ=ON (preset `fuzz`, a clang with libFuzzer) each also becomes a
# real fuzzer binary.

add_library(p2p_fuzz_targets STATIC targets.cpp)
target_include_directories(p2p_fuzz_targets PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(p2p_fuzz_targets PUBLIC p2p_protocol p2p_transport)
p2p_target_defaults(p2p_fuzz_targets)

if(P2P_FUZZ)
    foreach(target IN ITEMS decode header connection)
        add_executable(fuzz_${target} fuzz_${target}.cpp)
        target_link_libraries(fuzz_${target} PRIVATE p2p_fuzz_targets)
        p2p_target_defaults(fuzz_${target})
        target_compile_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
        target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
    endforeach()
endif()
