add_executable(GhostMediaStreamTone main.cpp)
target_link_libraries(GhostMediaStreamTone PRIVATE GhostMediaWinStreaming)

if(MSVC)
    target_compile_options(GhostMediaStreamTone PRIVATE /W4 /permissive-)
endif()
