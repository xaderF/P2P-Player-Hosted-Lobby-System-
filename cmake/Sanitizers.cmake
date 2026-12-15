# AddressSanitizer + UndefinedBehaviorSanitizer for Debug builds.
#
# Applied globally (not per-target) so that third-party code such as
# GoogleTest is instrumented the same way as our own code; mixing
# instrumented and uninstrumented C++ can cause false positives.

if(P2P_ENABLE_SANITIZERS AND CMAKE_BUILD_TYPE STREQUAL "Debug")
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set(_p2p_san_flags -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
        add_compile_options(${_p2p_san_flags})
        add_link_options(${_p2p_san_flags})
        message(STATUS "p2p: sanitizers enabled (address, undefined)")
    else()
        message(WARNING "p2p: sanitizers requested but not supported for ${CMAKE_CXX_COMPILER_ID}")
    endif()
endif()
