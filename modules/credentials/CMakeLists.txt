if(NOT COMMAND klina_enable_warnings)
    function(klina_enable_warnings target)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4)
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endfunction()
endif()

# Platform credential stores. Secrets never leave this module as plaintext
# configuration; Resolve() is called by transport adapters only.
add_library(klina_credentials STATIC)
target_include_directories(klina_credentials PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(klina_credentials PUBLIC cxx_std_17)
target_link_libraries(klina_credentials PUBLIC klina_security)

if(UNIX)
    target_sources(klina_credentials PRIVATE src/FileCredentialStore.cpp)
endif()

if(APPLE)
    target_sources(klina_credentials PRIVATE src/MacKeychainCredentialStore.cpp)
    target_link_libraries(klina_credentials PRIVATE
        "-framework Security"
        "-framework CoreFoundation")
else()
    # UnavailableCredentialStore is header-only; nothing else to compile.
    target_sources(klina_credentials PRIVATE src/UnavailableCredentialStore.cpp)
endif()

klina_enable_warnings(klina_credentials)

if(APPLE)
    # Token provisioning helper: secret on stdin, opaque reference on stdout.
    add_executable(klina_keychain host/klina_keychain.cpp)
    target_link_libraries(klina_keychain PRIVATE klina_credentials)
    klina_enable_warnings(klina_keychain)
endif()

