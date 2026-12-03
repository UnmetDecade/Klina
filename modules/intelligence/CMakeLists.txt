if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Intelligence Plane. Providers propose JSON plans; tools are never
# executed here and no provider sees credentials.
add_library(klina_intelligence STATIC
    src/AssistantConfig.cpp
    src/AssistantEngine.cpp
    src/Conversation.cpp
    src/HttpTransport.cpp
    src/LLM.cpp
    src/LocalLLM.cpp
    src/Planning.cpp
    src/RemoteLLM.cpp
)
target_include_directories(klina_intelligence PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)

target_link_libraries(klina_intelligence
    PUBLIC klina_domain klina_memory
)
find_package(CURL REQUIRED)
target_link_libraries(klina_intelligence PRIVATE CURL::libcurl)
target_compile_features(klina_intelligence PUBLIC cxx_std_17)
klina_enable_warnings(klina_intelligence)

