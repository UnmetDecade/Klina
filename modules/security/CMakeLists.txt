if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Security contracts and in-memory implementations: audit, command
# journal, emergency stop, permission revocation, dispatch linearization.
add_library(klina_security INTERFACE)
target_include_directories(klina_security INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(klina_security INTERFACE cxx_std_17)
target_link_libraries(klina_security INTERFACE klina_domain)

