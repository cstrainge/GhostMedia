add_executable(GhostMediaApp WIN32 main.cpp mouse_sharing.cpp streamer.cpp)
gm_add_program_info(GhostMediaApp GhostMedia.exe "GhostMedia")
set_target_properties(GhostMediaApp PROPERTIES OUTPUT_NAME GhostMedia)
target_link_libraries(GhostMediaApp PRIVATE GhostMediaWinCamera GhostMediaWinInput GhostMediaWinPairing shell32 advapi32)
target_compile_features(GhostMediaApp PRIVATE cxx_std_20)
add_dependencies(GhostMediaApp GhostMediaPair) # The menu opens it.

if(MSVC)
    target_compile_options(GhostMediaApp PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4 /permissive->)
endif()
