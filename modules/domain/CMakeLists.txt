if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Semantic IDs, stable contracts and canonical request fingerprints.
add_library(klina_domain STATIC
    src/ToolCall.cpp
)
target_include_directories(klina_domain PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(klina_domain PUBLIC cxx_std_17)
target_link_libraries(klina_domain PUBLIC klina_common)
klina_enable_warnings(klina_domain)

