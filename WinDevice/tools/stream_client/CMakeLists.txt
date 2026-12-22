add_executable(GhostMediaStreamClient main.cpp)
target_link_libraries(GhostMediaStreamClient PRIVATE GhostMediaWinPairing)

if(MSVC)
    target_compile_options(GhostMediaStreamClient PRIVATE /W4 /permissive-)
endif()
