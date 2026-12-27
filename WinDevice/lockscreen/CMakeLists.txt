# A Windows service that lets the paired computer unlock this PC. The installer registers it.
add_executable(GhostMediaLockScreen WIN32 main.cpp)
gm_add_program_info(GhostMediaLockScreen GhostMediaLockScreen.exe "GhostMedia lock screen control")
target_link_libraries(GhostMediaLockScreen PRIVATE GhostMediaWinInput advapi32 user32 wtsapi32)
target_compile_features(GhostMediaLockScreen PRIVATE cxx_std_20)
if(MSVC)
    target_link_options(GhostMediaLockScreen PRIVATE /ENTRY:wmainCRTStartup)
    target_compile_options(GhostMediaLockScreen PRIVATE /W4 /permissive-)
endif()
