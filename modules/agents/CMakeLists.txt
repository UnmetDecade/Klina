if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Agent registry, deterministic scheduler and the runtime that submits every
# write through IToolInvoker. The runtime has no network and no storage
# implementation of its own.
add_library(klina_agents STATIC
    src/Agents.cpp
    src/AgentRuntime.cpp
    src/Automation.cpp
    src/ExternalAgent.cpp
)
target_include_directories(klina_agents PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_agents
    PUBLIC klina_domain
    PRIVATE klina_protocol
)
target_compile_features(klina_agents PUBLIC cxx_std_17)
klina_enable_warnings(klina_agents)

