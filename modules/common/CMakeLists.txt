if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

add_library(klina_common STATIC
    src/Error.cpp
    src/Health.cpp
    src/Json.cpp
    src/Uuid.cpp
    src/Log.cpp
)
target_include_directories(klina_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(klina_common PUBLIC cxx_std_17)

find_package(Threads REQUIRED)
target_link_libraries(klina_common PUBLIC Threads::Threads)

klina_enable_warnings(klina_common)

