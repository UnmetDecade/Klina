if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

# Local web console. Data views read the daemon database read-only; the device
# page forwards token-authenticated control requests to the daemon over the
# local Unix socket. It never writes daemon state directly.
add_library(klina_console STATIC
    src/ConsoleAssets.cpp
    src/ConsoleQueries.cpp
    src/ConsoleServer.cpp
    src/ListQuery.cpp
    src/DeviceClient.cpp
    src/HomeConnection.cpp
    src/DaemonLauncher.cpp
)
target_include_directories(klina_console
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(klina_console PUBLIC cxx_std_17)
target_link_libraries(klina_console
    PUBLIC klina_common
    PUBLIC klina_ipc
    PUBLIC klina_protocol
    PRIVATE SQLite::SQLite3 Threads::Threads klina_domain klina_security
    PRIVATE klina_credentials
    PRIVATE klina_intelligence
)
target_compile_definitions(klina_console
    PRIVATE KLINA_CONSOLE_WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
)
klina_enable_warnings(klina_console)

add_executable(klina_console_host host/main.cpp)
target_link_libraries(klina_console_host
    PRIVATE klina_console klina_ipc
)
target_compile_definitions(klina_console_host
    PRIVATE KLINA_CONSOLE_WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
)
klina_enable_warnings(klina_console_host)

