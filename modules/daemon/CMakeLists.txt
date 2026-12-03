if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Daemon composition skeleton. It owns no tool execution, no network and no
# credential material: it connects the client contract to AgentRuntime and the
# durable task store. DeviceService turns authenticated IPC requests into
# ordinary tool calls through the injected IToolInvoker.
find_package(Threads REQUIRED)

add_library(klina_daemon STATIC
    src/AssistantBackends.cpp
    src/BridgeSupervisor.cpp
    src/DaemonIpcHandler.cpp
    src/DaemonService.cpp
    src/DeviceService.cpp
    src/TurnStreamHub.cpp
    src/VisualRuntimeContext.cpp
)
target_include_directories(klina_daemon PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_daemon
    PUBLIC klina_agents klina_client klina_domain
    PUBLIC klina_ipc klina_protocol klina_memory
    PUBLIC klina_home
    # The read-only Visual Project service shares artifact verification with
    # the desktop DisplayHost; the daemon never re-implements path or hash
    # checks.
    PUBLIC klina_artifacts
    # The assistant backends are composed here, so their public headers are
    # part of the daemon API.
    PUBLIC klina_intelligence
    PRIVATE klina_credentials
    # DaemonService owns the worker pool; the public header exposes std::thread.
    PUBLIC Threads::Threads
)
target_compile_features(klina_daemon PUBLIC cxx_std_17)
klina_enable_warnings(klina_daemon)

# Daemon host process. Simulator-only: there is no real Home Assistant path.
option(KLINA_BUILD_DAEMON_HOST "Build the local daemon host process" ON)

if(KLINA_BUILD_DAEMON_HOST)
    add_executable(klina_daemon_host host/main.cpp)
    target_link_libraries(klina_daemon_host PRIVATE
        klina_daemon
        klina_agents
        klina_intelligence
        klina_memory
        klina_storage
        klina_tools
        klina_home
        klina_home_tools
        klina_credentials
        klina_security
        klina_ipc
        klina_protocol
    )
    # Repository path of the standard bridge script. The daemon manages that
    # exact file; KLINA_CLAUDE_BRIDGE_SCRIPT overrides it at runtime.
    target_compile_definitions(klina_daemon_host PRIVATE
        KLINA_BRIDGE_SCRIPT_PATH="${CMAKE_SOURCE_DIR}/tools/claude_agent_bridge/bridge.py")
    klina_enable_warnings(klina_daemon_host)
endif()

