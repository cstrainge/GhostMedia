add_library(GhostMediaWinMember STATIC
    member_channel.cpp
    signed_group.cpp)

target_include_directories(GhostMediaWinMember PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinMember PUBLIC GhostMedia::Core GhostMedia::Runtime)
target_compile_features(GhostMediaWinMember PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(GhostMediaWinMember PRIVATE /W4 /permissive-)
endif()

if(GM_BUILD_TESTS)
    add_executable(GhostMediaWinMemberTests tests/member_tests.cpp)
    target_link_libraries(GhostMediaWinMemberTests PRIVATE GhostMediaWinMember)
    if(MSVC)
        target_compile_options(GhostMediaWinMemberTests PRIVATE /W4 /permissive-)
    endif()
    # Separate CTest entries so the timed scenarios run in parallel.
    foreach(scenario group connect update takeover join refused conflict silence removed)
        add_test(NAME win_member_${scenario} COMMAND GhostMediaWinMemberTests ${scenario})
        set_tests_properties(win_member_${scenario} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
