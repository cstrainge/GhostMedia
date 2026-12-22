# The installer runs this program as administrator, so it carries its own C++ runtime.
# WIN32 keeps a console window from flashing up; the installer still gets its output.
add_executable(GhostMediaSetup WIN32 driver_setup.cpp)
gm_add_program_info(GhostMediaSetup GhostMediaSetup.exe "GhostMedia driver setup")
set_target_properties(GhostMediaSetup PROPERTIES
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(GhostMediaSetup PRIVATE advapi32 cfgmgr32 crypt32 newdev setupapi user32)
target_compile_features(GhostMediaSetup PRIVATE cxx_std_20)

if(MSVC)
    target_link_options(GhostMediaSetup PRIVATE /ENTRY:wmainCRTStartup)
    target_compile_options(GhostMediaSetup PRIVATE /W4 /permissive-)
endif()
