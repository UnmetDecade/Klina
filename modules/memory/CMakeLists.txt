if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Minimal memory: explicit consent, no credentials, lexical recall.
add_library(klina_memory STATIC
    src/MemoryManager.cpp
)
target_include_directories(klina_memory PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_memory PUBLIC klina_domain)
target_compile_features(klina_memory PUBLIC cxx_std_17)
klina_enable_warnings(klina_memory)

