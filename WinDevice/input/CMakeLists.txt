# input_source decides when the mouse goes to the other computer and when it comes home. It
# uses no Windows interface, so that every case can be tested. mouse_capture connects it to
# the real mouse and keyboard, and input_target decides the same for being controlled. key_map names the keys. desk knows where each edge leads.
add_library(GhostMediaWinInput STATIC desk.cpp injector.cpp input_source.cpp input_target.cpp key_map.cpp lock_screen.cpp monitors.cpp mouse_capture.cpp release_guard.cpp)
target_include_directories(GhostMediaWinInput PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinInput PUBLIC GhostMedia::Core PRIVATE advapi32 user32 wtsapi32)
target_compile_features(GhostMediaWinInput PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(GhostMediaWinInput PRIVATE /W4 /permissive-)
endif()

if(GM_BUILD_TESTS)
    add_executable(GhostMediaWinInputTests tests/input_source_tests.cpp)
    target_link_libraries(GhostMediaWinInputTests PRIVATE GhostMediaWinInput)
    if(MSVC)
        target_compile_options(GhostMediaWinInputTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_input_source COMMAND GhostMediaWinInputTests)

    add_executable(GhostMediaWinInputTargetTests tests/input_target_tests.cpp)
    target_link_libraries(GhostMediaWinInputTargetTests PRIVATE GhostMediaWinInput)
    if(MSVC)
        target_compile_options(GhostMediaWinInputTargetTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_input_target COMMAND GhostMediaWinInputTargetTests)

    add_executable(GhostMediaWinLockScreenTests tests/lock_screen_tests.cpp)
    target_link_libraries(GhostMediaWinLockScreenTests PRIVATE GhostMediaWinInput)
    if(MSVC)
        target_compile_options(GhostMediaWinLockScreenTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_lock_screen COMMAND GhostMediaWinLockScreenTests)

    add_executable(GhostMediaWinDeskTests tests/desk_tests.cpp)
    target_link_libraries(GhostMediaWinDeskTests PRIVATE GhostMediaWinInput user32)
    if(MSVC)
        target_compile_options(GhostMediaWinDeskTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_desk COMMAND GhostMediaWinDeskTests)

    # Injects a little movement of its own, so it is run by hand on a desktop.
    add_executable(GhostMediaWinMouseTests tests/mouse_capture_tests.cpp)
    target_link_libraries(GhostMediaWinMouseTests PRIVATE GhostMediaWinInput user32)
    if(MSVC)
        target_compile_options(GhostMediaWinMouseTests PRIVATE /W4 /permissive-)
    endif()

    # Kills a process that holds F14, so it is run by hand too.
    add_executable(GhostMediaWinReleaseGuardTests tests/release_guard_tests.cpp)
    target_link_libraries(GhostMediaWinReleaseGuardTests PRIVATE GhostMediaWinInput user32)
    if(MSVC)
        target_compile_options(GhostMediaWinReleaseGuardTests PRIVATE /W4 /permissive-)
    endif()

    # Moves the real pointer and presses F14, so it is run by hand too.
    add_executable(GhostMediaWinInjectionTests tests/input_injection_tests.cpp)
    target_link_libraries(GhostMediaWinInjectionTests PRIVATE GhostMediaWinInput user32)
    if(MSVC)
        target_compile_options(GhostMediaWinInjectionTests PRIVATE /W4 /permissive-)
    endif()
endif()
