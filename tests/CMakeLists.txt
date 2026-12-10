# Product tests. Only current behaviour is covered here; later milestones add
# their own tests together with the feature (see spec section 3.7).

find_package(SQLite3 REQUIRED)

add_executable(klina_tests
    cpp/doctest_main.cpp
    cpp/test_common.cpp
    cpp/test_health.cpp
    cpp/test_console_queries.cpp
    cpp/test_console_assets.cpp
    cpp/test_domain.cpp
    cpp/test_security.cpp
    cpp/test_credentials.cpp
    cpp/test_storage.cpp
    cpp/test_protocol.cpp
    cpp/test_artifacts.cpp
    cpp/test_agents.cpp
    cpp/test_memory.cpp
    cpp/test_context.cpp
    cpp/test_policy.cpp
    cpp/test_tool_executor.cpp
    cpp/test_home_verification.cpp
    cpp/test_intelligence.cpp
    cpp/test_visual_runtime_context.cpp
)
target_include_directories(klina_tests PRIVATE third_party/doctest)
target_link_libraries(klina_tests
    PRIVATE
        klina_common
        klina_domain
        klina_security
        klina_credentials
        klina_storage
        klina_protocol
        klina_artifacts
        klina_agents
        klina_tools
        klina_home
        klina_memory
        klina_intelligence
        klina_console
        klina_daemon
        SQLite::SQLite3
)
target_compile_features(klina_tests PRIVATE cxx_std_17)
if(COMMAND klina_enable_warnings)
    klina_enable_warnings(klina_tests)
endif()

add_test(NAME klina_tests COMMAND klina_tests)
set_tests_properties(klina_tests PROPERTIES LABELS "unit")

# InteractionSession is presentation logic and only needs the client/voice
# interfaces, so this test links the two translation units it touches instead
# of the whole desktop UI (hologram, Display Host, WebKit). It still needs the
# engine to compile the presentation translation units, so it belongs to the
# full application matrix, never the modules-only build.
if(KLINA_BUILD_ASSISTANT AND KLINA_BUILD_RENDERING)
    find_package(Threads REQUIRED)
    add_executable(assistant_interaction_tests
        cpp/doctest_main.cpp
        cpp/test_interaction_session.cpp
        cpp/test_voice_delivery.cpp
        cpp/test_asset_limits.cpp
        ${CMAKE_SOURCE_DIR}/assistant/apps/assistant/InteractionSession.cpp
        ${CMAKE_SOURCE_DIR}/assistant/apps/assistant/TurnTimeline.cpp
        ${CMAKE_SOURCE_DIR}/assistant/apps/assistant/ReplyHonesty.cpp
        ${CMAKE_SOURCE_DIR}/assistant/apps/assistant/perception/VoiceEventQueue.cpp
        ${CMAKE_SOURCE_DIR}/assistant/apps/assistant/perception/WakeDetector.cpp
        ${CMAKE_SOURCE_DIR}/assistant/apps/assistant/perception/SocketWrite.cpp
        ${CMAKE_SOURCE_DIR}/assistant/frontend/scene/CourtesyGate.cpp
    )
    target_include_directories(assistant_interaction_tests
        PRIVATE
            third_party/doctest
            ${CMAKE_SOURCE_DIR}/assistant
    )
    target_link_libraries(assistant_interaction_tests
        PRIVATE
            klina_common
            klina_domain
            klina_client
            hologram
            Threads::Threads
    )
    target_compile_features(assistant_interaction_tests PRIVATE cxx_std_17)
    if(COMMAND klina_enable_warnings)
        klina_enable_warnings(assistant_interaction_tests)
    endif()

    add_test(NAME assistant_interaction_tests COMMAND assistant_interaction_tests)
    set_tests_properties(assistant_interaction_tests PROPERTIES LABELS "unit")
endif()

# Display Host lifecycle/resource tests run with an injected fake backend, so
# they need neither WebKit nor a window. The host core is compiled directly:
# linking klina_display would also drag the native renderer into a unit test.
# The sources only exist in the assistant target set, so the modules-only
# build must report this test as absent rather than claim a pass.
if(KLINA_BUILD_ASSISTANT)
    add_executable(display_host_tests
        cpp/doctest_main.cpp
        cpp/test_display_host.cpp
        ${CMAKE_SOURCE_DIR}/assistant/frontend/display/DisplayHost.cpp
        ${CMAKE_SOURCE_DIR}/assistant/frontend/display/DisplayTypes.cpp
        ${CMAKE_SOURCE_DIR}/assistant/frontend/display/DisplayBackend.cpp
    )
    target_include_directories(display_host_tests
        PRIVATE
            third_party/doctest
            ${CMAKE_SOURCE_DIR}/assistant
    )
    target_link_libraries(display_host_tests
        PRIVATE
            klina_common
            klina_artifacts
    )
    target_compile_features(display_host_tests PRIVATE cxx_std_17)
    if(COMMAND klina_enable_warnings)
        klina_enable_warnings(display_host_tests)
    endif()

    add_test(NAME display_host_tests COMMAND display_host_tests)
    set_tests_properties(display_host_tests PROPERTIES LABELS "unit")
endif()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(
        NAME klina_python_tests
        COMMAND ${Python3_EXECUTABLE} -m unittest discover
                -s ${CMAKE_CURRENT_SOURCE_DIR}/python -p "test_*.py" -v
    )
    set_tests_properties(klina_python_tests PROPERTIES
        LABELS "unit"
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )
else()
    message(STATUS "Python3 not found; klina_python_tests will not be registered")
endif()
