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

# Durable stores. No network code lives here.
add_library(klina_storage STATIC
    src/SqliteDatabase.cpp
    src/Migrations.cpp
    src/SqliteStores.cpp
)
target_include_directories(klina_storage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(klina_storage PUBLIC cxx_std_17)
target_link_libraries(klina_storage PUBLIC klina_common klina_domain klina_security)
target_link_libraries(klina_storage PRIVATE SQLite::SQLite3)
klina_enable_warnings(klina_storage)

