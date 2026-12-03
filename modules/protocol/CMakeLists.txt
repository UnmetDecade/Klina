if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Task/snapshot wire contracts. Depends only on domain and client so the
# daemon, storage and future transports can share one representation.
add_library(klina_protocol STATIC
    src/IpcProtocol.cpp
    src/TaskProtocol.cpp
)
target_include_directories(klina_protocol PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_protocol PUBLIC klina_domain klina_client)
target_compile_features(klina_protocol PUBLIC cxx_std_17)
klina_enable_warnings(klina_protocol)

