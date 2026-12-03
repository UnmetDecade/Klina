if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Desktop-side client for the local daemon. It speaks only the versioned IPC
# envelope over AF_UNIX; it holds the local daemon token and never any Home
# Assistant credential.
add_library(klina_client_ipc STATIC
    src/DaemonAssistantClient.cpp
)
target_include_directories(klina_client_ipc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_client_ipc
    PUBLIC klina_client klina_ipc klina_protocol
)
target_compile_features(klina_client_ipc PUBLIC cxx_std_17)
klina_enable_warnings(klina_client_ipc)

# Recovery CLI: submit one text turn and print the event stream.
add_executable(klina_say host/klina_say.cpp)
target_link_libraries(klina_say PRIVATE
    klina_client klina_ipc klina_protocol
)
klina_enable_warnings(klina_say)

