if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Client seam consumed by the desktop. It owns the turn-submission contract and
# presentation-neutral event vocabulary; it must not depend on the assistant
# core, rendering or any transport library.
add_library(klina_client STATIC
    src/ClientEvents.cpp
)
target_include_directories(klina_client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_client PUBLIC klina_domain)
target_compile_features(klina_client PUBLIC cxx_std_17)

klina_enable_warnings(klina_client)

