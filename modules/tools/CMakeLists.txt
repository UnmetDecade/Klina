if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Tool execution plane: registry, deterministic policy, the single write
# executor and the process-local dispatch linearization point.
add_library(klina_tools STATIC
    src/McpClient.cpp
    src/PolicyEngine.cpp
    src/ProcessDispatchCoordinator.cpp
    src/ToolExecutor.cpp
)
target_include_directories(klina_tools PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_tools PUBLIC klina_domain klina_security)
klina_enable_warnings(klina_tools)

