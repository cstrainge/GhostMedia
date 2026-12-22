add_library(GhostMediaWinStreaming STATIC
    media_crypto.cpp
    packet_pacer.cpp
    stream_session.cpp
    tone_source.cpp)

target_include_directories(GhostMediaWinStreaming PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinStreaming
    PUBLIC
        GhostMedia::Core
        GhostMedia::Runtime
    PRIVATE
        avrt)
target_compile_features(GhostMediaWinStreaming PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(GhostMediaWinStreaming PRIVATE /W4 /permissive-)
else()
    target_compile_options(GhostMediaWinStreaming PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(GM_BUILD_TESTS)
    add_executable(GhostMediaWinStreamingTests tests/streaming_tests.cpp)
    target_link_libraries(GhostMediaWinStreamingTests PRIVATE GhostMediaWinStreaming)
    if(MSVC)
        target_compile_options(GhostMediaWinStreamingTests PRIVATE /W4 /permissive-)
    endif()

    # Separate CTest entries so the timed scenarios run in parallel.
    foreach(scenario steady stall path_loss)
        add_test(NAME win_streaming_${scenario}
            COMMAND GhostMediaWinStreamingTests ${scenario})
        set_tests_properties(win_streaming_${scenario} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
