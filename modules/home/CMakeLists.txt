if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Home abstraction, the simulator adapter and the Home Assistant mapping.
# The network transport is only compiled when KLINA_BUILD_HA is ON; even then
# real writes stay behind the executor, policy and write gate.
option(KLINA_BUILD_HA
    "Compile the Home Assistant REST transport (does not enable real writes)" OFF)

set(KLINA_HOME_SOURCES
    src/SimulatorAdapter.cpp
    src/HomeAssistantClient.cpp
    src/HomeAssistantAdapter.cpp
    src/HomeAssistantMapping.cpp
    src/HomeEventNormalizer.cpp
)

if(KLINA_BUILD_HA)
    find_package(CURL REQUIRED)
    list(APPEND KLINA_HOME_SOURCES src/CurlHttpClient.cpp)
endif()

add_library(klina_home STATIC ${KLINA_HOME_SOURCES})
target_include_directories(klina_home PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_home
    PUBLIC klina_domain klina_security
    PRIVATE klina_common
)
if(KLINA_BUILD_HA)
    target_link_libraries(klina_home PRIVATE CURL::libcurl)
    target_compile_definitions(klina_home PUBLIC KLINA_HA_TRANSPORT=1)
endif()
klina_enable_warnings(klina_home)

