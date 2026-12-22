# Build-Driver.ps1 builds the driver itself. CMake only builds its user-mode tests.
if(GM_BUILD_TESTS)
    add_executable(GhostMediaWinDriverTests tests/render_clock_tests.cpp)
    target_include_directories(GhostMediaWinDriverTests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(GhostMediaWinDriverTests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(GhostMediaWinDriverTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_driver_render_clock COMMAND GhostMediaWinDriverTests)

    # Needs the installed driver, so it is run by hand.
    add_executable(GhostMediaWinEndpointTests tests/endpoint_tests.cpp)
    target_link_libraries(GhostMediaWinEndpointTests PRIVATE GhostMediaWinStreaming ole32 propsys)
    target_compile_features(GhostMediaWinEndpointTests PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(GhostMediaWinEndpointTests PRIVATE /W4 /permissive-)
    endif()
endif()
