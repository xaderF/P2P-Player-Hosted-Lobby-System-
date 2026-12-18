# p2p_target_defaults(<target>)
#
# Applies the project's warning set to one of our own targets. Kept
# per-target so third-party dependencies are not built with -Werror.

function(p2p_target_defaults target)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
            -Wsign-conversion
            -Wold-style-cast
            -Wnon-virtual-dtor
            -Woverloaded-virtual
            -Wimplicit-fallthrough)
        # Clang's -Wnull-dereference flags literal null dereferences. GCC's
        # runs after inlining at -O2/-O3 and, with libstdc++ and GoogleTest,
        # reports paths it can't rule out (e.g. after an ASSERT that
        # returns): false positives in std::string and gtest.h at -O3.
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${target} PRIVATE -Wnull-dereference)
        endif()
        if(P2P_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()
