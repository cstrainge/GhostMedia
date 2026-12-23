# Connects the clipboard exchange to the real Windows clipboard.
add_library(GhostMediaWinClipboard STATIC clipboard_contents.cpp windows_clipboard.cpp)
target_include_directories(GhostMediaWinClipboard PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinClipboard PUBLIC GhostMediaWinStreaming PRIVATE user32 gdi32 ole32 windowscodecs)
target_compile_features(GhostMediaWinClipboard PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(GhostMediaWinClipboard PRIVATE /W4 /permissive-)
endif()

if(GM_BUILD_TESTS)
    # Runs on a window station of its own, so it never touches the user's clipboard.
    add_executable(GhostMediaWinClipboardTests tests/clipboard_tests.cpp)
    target_link_libraries(GhostMediaWinClipboardTests PRIVATE GhostMediaWinClipboard user32 gdi32)
    if(MSVC)
        target_compile_options(GhostMediaWinClipboardTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_clipboard_windows COMMAND GhostMediaWinClipboardTests)
    set_tests_properties(win_clipboard_windows PROPERTIES TIMEOUT 60)
endif()
