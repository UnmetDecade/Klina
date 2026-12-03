if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Home tool handlers. They know the home gateway and generic tool contracts,
# never the executor, policy or rendering.
add_library(klina_home_tools STATIC
    src/HomeTools.cpp
)
target_include_directories(klina_home_tools PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_home_tools PUBLIC klina_domain klina_home)
klina_enable_warnings(klina_home_tools)

