if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Local IPC: AF_UNIX transport with length-prefixed, versioned envelopes and
# a Hello/access-token handshake. No network sockets.
add_library(klina_ipc STATIC
    src/IpcClient.cpp
    src/IpcServer.cpp
    src/RuntimePaths.cpp
    src/SocketIo.cpp
)
target_include_directories(klina_ipc
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(klina_ipc
    PUBLIC klina_common klina_protocol
)
target_compile_features(klina_ipc PUBLIC cxx_std_17)
find_package(Threads REQUIRED)
target_link_libraries(klina_ipc PUBLIC Threads::Threads)
klina_enable_warnings(klina_ipc)

