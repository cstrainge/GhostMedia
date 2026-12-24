add_library(GhostMediaWinPairing STATIC
    group_store.cpp
    membership.cpp
    pairing_store.cpp
    protected_file.cpp)

target_include_directories(GhostMediaWinPairing PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(GhostMediaWinPairing
    PUBLIC
        GhostMediaWinMember
        GhostMediaWinStreaming
    PRIVATE
        crypt32
        ole32
        shell32)

if(MSVC)
    target_compile_options(GhostMediaWinPairing PRIVATE /W4 /permissive-)
endif()

if(GM_BUILD_TESTS)
    add_executable(GhostMediaWinPairingTests tests/pairing_tests.cpp)
    target_link_libraries(GhostMediaWinPairingTests PRIVATE GhostMediaWinPairing)
    if(MSVC)
        target_compile_options(GhostMediaWinPairingTests PRIVATE /W4 /permissive-)
    endif()
    add_test(NAME win_pairing COMMAND GhostMediaWinPairingTests)
endif()
