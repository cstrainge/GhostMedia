include(GNUInstallDirs)

add_library(gm_core STATIC
    core/gm_clipboard.cpp
    core/gm_control.cpp
    core/gm_crypto.cpp
    core/gm_desk.cpp
    core/gm_core.cpp
    core/gm_group.cpp
    core/gm_member.cpp
    core/gm_route.cpp
    core/gm_session.cpp
    core/gm_input.cpp
    core/gm_jitter.cpp
    core/gm_media.cpp
    core/gm_state.cpp
    core/gm_video.cpp)

add_library(GhostMedia::Core ALIAS gm_core)

set_target_properties(gm_core PROPERTIES
    EXPORT_NAME Core
    PUBLIC_HEADER include/ghostmedia/gm_core.h)

target_include_directories(gm_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

target_compile_features(gm_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(gm_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(gm_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(GM_BUILD_TESTS)
    add_executable(gm_core_tests
        tests/gm_core_tests.cpp)

    target_link_libraries(gm_core_tests PRIVATE GhostMedia::Core)

    if(MSVC)
        target_compile_options(gm_core_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_core_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME gm_core_tests COMMAND gm_core_tests)

    add_executable(gm_jitter_tests
        tests/gm_jitter_tests.cpp)

    target_link_libraries(gm_jitter_tests PRIVATE GhostMedia::Core)

    if(MSVC)
        target_compile_options(gm_jitter_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_jitter_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME gm_jitter_tests COMMAND gm_jitter_tests)

    add_executable(gm_phase2_vectors_tests
        tests/gm_phase2_vectors_tests.cpp)

    target_link_libraries(gm_phase2_vectors_tests PRIVATE GhostMedia::Core)
    target_compile_definitions(gm_phase2_vectors_tests PRIVATE
        GM_PHASE2_VECTOR_FILE="${CMAKE_SOURCE_DIR}/protocol/vectors/phase2_crypto_vectors.json")

    if(MSVC)
        target_compile_options(gm_phase2_vectors_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_phase2_vectors_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME gm_phase2_vectors_tests COMMAND gm_phase2_vectors_tests)

    add_executable(gm_microphone_tests tests/gm_microphone_tests.cpp)
    target_link_libraries(gm_microphone_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_microphone_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_microphone_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_microphone_tests COMMAND gm_microphone_tests)

    add_executable(gm_camera_tests tests/gm_camera_tests.cpp)
    target_link_libraries(gm_camera_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_camera_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_camera_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_camera_tests COMMAND gm_camera_tests)

    add_executable(gm_input_tests tests/gm_input_tests.cpp)
    target_link_libraries(gm_input_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_input_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_input_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_input_tests COMMAND gm_input_tests)

    add_executable(gm_desk_tests tests/gm_desk_tests.cpp)
    target_link_libraries(gm_desk_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_desk_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_desk_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_desk_tests COMMAND gm_desk_tests)

    add_executable(gm_group_tests tests/gm_group_tests.cpp)
    target_link_libraries(gm_group_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_group_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_group_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_group_tests COMMAND gm_group_tests)

    add_executable(gm_route_tests tests/gm_route_tests.cpp)
    target_link_libraries(gm_route_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_route_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_route_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_route_tests COMMAND gm_route_tests)

    add_executable(gm_member_tests tests/gm_member_tests.cpp)
    target_link_libraries(gm_member_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_member_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_member_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_member_tests COMMAND gm_member_tests)

    add_executable(gm_session_tests tests/gm_session_tests.cpp)
    target_link_libraries(gm_session_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_session_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_session_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_session_tests COMMAND gm_session_tests)

    add_executable(gm_clipboard_tests tests/gm_clipboard_tests.cpp)
    target_link_libraries(gm_clipboard_tests PRIVATE GhostMedia::Core)
    if(MSVC)
        target_compile_options(gm_clipboard_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_clipboard_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME gm_clipboard_tests COMMAND gm_clipboard_tests)

    add_executable(gm_core_c_abi_tests
        tests/gm_core_c_abi_tests.c)

    target_link_libraries(gm_core_c_abi_tests PRIVATE GhostMedia::Core)
    set_target_properties(gm_core_c_abi_tests PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        LINKER_LANGUAGE CXX)

    if(MSVC)
        target_compile_options(gm_core_c_abi_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(gm_core_c_abi_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME gm_core_c_abi_tests COMMAND gm_core_c_abi_tests)
endif()

install(TARGETS gm_core
    EXPORT GhostMediaTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ghostmedia)

install(EXPORT GhostMediaTargets
    NAMESPACE GhostMedia::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GhostMedia)
