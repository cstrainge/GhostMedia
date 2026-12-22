add_executable(GhostMediaPair main.cpp ../../app/app.rc)
target_link_libraries(GhostMediaPair PRIVATE GhostMediaWinPairing)

if(MSVC)
    target_compile_options(GhostMediaPair PRIVATE /W4 /permissive-)
endif()
