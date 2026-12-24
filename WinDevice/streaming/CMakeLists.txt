add_library(GhostMediaWinStreaming STATIC
    attached_link.cpp
    camera_connection.cpp
    capture_queue.cpp
    clipboard_connection.cpp
    clipboard_exchange.cpp
    clipboard_group.cpp
    input_connection.cpp
    loopback_source.cpp
    media_channel.cpp
    media_crypto.cpp
    microphone_device.cpp
    microphone_feeder.cpp
    microphone_playout.cpp
    packet_pacer.cpp
    server_announcer.cpp
    server_browser.cpp
    stream_connection.cpp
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
        dnsapi
        ole32
        ws2_32)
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

    add_executable(GhostMediaWinMicrophoneTests tests/microphone_tests.cpp)
    target_link_libraries(GhostMediaWinMicrophoneTests PRIVATE GhostMediaWinStreaming)
    if(MSVC)
        target_compile_options(GhostMediaWinMicrophoneTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_microphone_playout COMMAND GhostMediaWinMicrophoneTests)

    add_executable(GhostMediaWinClipboardExchangeTests tests/clipboard_exchange_tests.cpp)
    target_link_libraries(GhostMediaWinClipboardExchangeTests PRIVATE GhostMediaWinStreaming)
    if(MSVC)
        target_compile_options(GhostMediaWinClipboardExchangeTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_clipboard_exchange COMMAND GhostMediaWinClipboardExchangeTests)
    foreach(seed 1 2 3 4)
        add_test(NAME win_clipboard_random_${seed} COMMAND GhostMediaWinClipboardExchangeTests ${seed})
    endforeach()

    # Separate CTest entries so the timed scenarios run in parallel.
    foreach(scenario steady stall path_loss server_id rekey rekey_failure reconnect first_server moved_server microphone microphone_permission microphone_revoked microphone_regranted microphone_rekey microphone_path_loss camera camera_permission camera_failure camera_old_server input input_failure input_old_server clipboard clipboard_failure clipboard_old_server)
        add_test(NAME win_streaming_${scenario}
            COMMAND GhostMediaWinStreamingTests ${scenario})
        set_tests_properties(win_streaming_${scenario} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
