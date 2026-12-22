add_executable(GhostMediaPair main.cpp)
gm_add_program_info(GhostMediaPair GhostMediaPair.exe "Pair GhostMedia with a server")
target_link_libraries(GhostMediaPair PRIVATE GhostMediaWinPairing)

if(MSVC)
    target_compile_options(GhostMediaPair PRIVATE /W4 /permissive-)
endif()
