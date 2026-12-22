# Decides when the mouse goes to the other computer and when it comes home. It uses no
# Windows interface, so that every case can be tested.
add_library(GhostMediaWinInput STATIC input_source.cpp)
target_include_directories(GhostMediaWinInput PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinInput PUBLIC GhostMedia::Core)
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
endif()
