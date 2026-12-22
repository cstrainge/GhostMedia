add_library(GhostMediaWinStreaming STATIC
    capture_queue.cpp
    loopback_source.cpp
    media_crypto.cpp
    microphone_device.cpp
    packet_pacer.cpp
    stream_session.cpp
    stream_supervisor.cpp
    tone_source.cpp)

target_include_directories(GhostMediaWinStreaming PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinStreaming
    PUBLIC
        GhostMedia::Core
        GhostMedia::Runtime
    PRIVATE
        avrt
        cfgmgr32
        ole32)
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

    add_executable(GhostMediaWinCaptureTests tests/capture_tests.cpp)
    target_link_libraries(GhostMediaWinCaptureTests PRIVATE GhostMediaWinStreaming ole32)
    if(MSVC)
        target_compile_options(GhostMediaWinCaptureTests PRIVATE /W4 /permissive-)
    endif()
    # The "device" scenario needs an audio device, so it is run by hand.
    foreach(scenario queue late_bursts drift_none drift_fast drift_slow)
        add_test(NAME win_capture_${scenario}
            COMMAND GhostMediaWinCaptureTests ${scenario})
    endforeach()

    # Separate CTest entries so the timed scenarios run in parallel.
    foreach(scenario steady stall path_loss server_id rekey rekey_failure reconnect)
        add_test(NAME win_streaming_${scenario}
            COMMAND GhostMediaWinStreamingTests ${scenario})
        set_tests_properties(win_streaming_${scenario} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
