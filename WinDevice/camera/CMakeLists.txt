# The Windows camera service loads this DLL, so it carries its own C++ runtime.
add_library(GhostMediaCamera MODULE camera_source.cpp picture_reader.cpp camera.def)
gm_add_program_info(GhostMediaCamera GhostMediaCamera.dll "GhostMedia camera")
set_target_properties(GhostMediaCamera PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(GhostMediaCamera PRIVATE mfplat mfuuid mf ole32 runtimeobject)
target_compile_features(GhostMediaCamera PRIVATE cxx_std_20)
target_compile_options(GhostMediaCamera PRIVATE /W4 /permissive-)

# The app's side: decodes video and passes pictures to the DLL.
add_library(GhostMediaWinCamera STATIC camera_feeder.cpp video_decoder.cpp virtual_camera.cpp)
target_include_directories(GhostMediaWinCamera PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinCamera PUBLIC GhostMediaWinStreaming PRIVATE advapi32 mfplat mfsensorgroup mfuuid mf ole32 strmiids wmcodecdspuuid)
target_compile_features(GhostMediaWinCamera PUBLIC cxx_std_20)
target_compile_options(GhostMediaWinCamera PRIVATE /W4 /permissive-)

add_executable(GhostMediaWinCameraTests tests/camera_tests.cpp tests/test_encoder.cpp tests/test_pattern.cpp)
target_link_libraries(GhostMediaWinCameraTests PRIVATE
    GhostMediaWinCamera mfplat mfuuid mf mfreadwrite mfsensorgroup ole32 strmiids wmcodecdspuuid)
target_compile_options(GhostMediaWinCameraTests PRIVATE /W4 /permissive-)
add_dependencies(GhostMediaWinCameraTests GhostMediaCamera)
if(GM_BUILD_TESTS)
    # Measures picture against voice. Run by hand.
    add_executable(GhostMediaWinSyncRecorder tests/sync_recorder.cpp)
    target_link_libraries(GhostMediaWinSyncRecorder PRIVATE mf mfplat mfreadwrite mfuuid ole32)
    target_compile_features(GhostMediaWinSyncRecorder PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(GhostMediaWinSyncRecorder PRIVATE /W4 /permissive-)
    endif()

    add_test(NAME ghostmedia_win_camera_source COMMAND GhostMediaWinCameraTests source $<TARGET_FILE:GhostMediaCamera>)
    add_test(NAME ghostmedia_win_camera_decoder COMMAND GhostMediaWinCameraTests decoder)
    add_test(NAME ghostmedia_win_camera_delay COMMAND GhostMediaWinCameraTests delay)
endif()
