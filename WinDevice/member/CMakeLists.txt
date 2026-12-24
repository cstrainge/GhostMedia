add_library(GhostMediaWinMember STATIC
    attach_points.cpp
    attached_streams.cpp
    audio_streams.cpp
    device_session.cpp
    member_channel.cpp
    member_network.cpp
    signed_group.cpp)

target_include_directories(GhostMediaWinMember PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinMember PUBLIC GhostMedia::Core GhostMedia::Runtime GhostMediaWinStreaming)
target_compile_features(GhostMediaWinMember PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(GhostMediaWinMember PRIVATE /W4 /permissive-)
endif()

if(GM_BUILD_TESTS)
    add_executable(GhostMediaWinMemberTests tests/member_tests.cpp)
    target_link_libraries(GhostMediaWinMemberTests PRIVATE GhostMediaWinMember GhostMediaWinPairing) # The hub needs a listener, too.
    if(MSVC)
        target_compile_options(GhostMediaWinMemberTests PRIVATE /W4 /permissive-)
    endif()
    add_executable(GhostMediaWinMemberMediaTests tests/media_tests.cpp)
    target_link_libraries(GhostMediaWinMemberMediaTests PRIVATE GhostMediaWinStreaming)
    if(MSVC)
        target_compile_options(GhostMediaWinMemberMediaTests PRIVATE /W4 /permissive-)
    endif()
    foreach(scenario sound_from_opener sound_from_acceptor microphone_from_opener microphone_from_acceptor)
        add_test(NAME win_member_${scenario} COMMAND GhostMediaWinMemberMediaTests ${scenario})
        set_tests_properties(win_member_${scenario} PROPERTIES TIMEOUT 30)
    endforeach()
    # Separate CTest entries so the timed scenarios run in parallel.
    foreach(scenario group connect update takeover join refused conflict silence removed audio audio_changes audio_path
             network_meet network_restart network_change network_join devices clipboard clipboard_changes attach network_late_answer camera camera_changes input input_changes starting_routes membership approvals stops move_hub)
        add_test(NAME win_member_${scenario} COMMAND GhostMediaWinMemberTests ${scenario})
        set_tests_properties(win_member_${scenario} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
