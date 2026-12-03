cmake_minimum_required(VERSION 3.16)
project(Klina VERSION 0.1.0 LANGUAGES C CXX)

# The display host's web backend is Objective-C++ on macOS. CMake 4 only
# permits enabling a language in the top-level project, so it is enabled here
# rather than inside the assistant subdirectory.
if(APPLE)
    enable_language(OBJC)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

function(klina_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Foundation modules. They stay independent of rendering and of the
# legacy assistant_core; the desktop and daemon consume them later.
# ---------------------------------------------------------------------------
add_subdirectory(modules/common)
add_subdirectory(modules/domain)
add_subdirectory(modules/client)
add_subdirectory(modules/security)
add_subdirectory(modules/credentials)
add_subdirectory(modules/storage)
add_subdirectory(modules/protocol)
add_subdirectory(modules/ipc)
add_subdirectory(modules/artifacts)
add_subdirectory(modules/agents)
add_subdirectory(modules/home)
add_subdirectory(modules/tools)
add_subdirectory(modules/home_tools)
add_subdirectory(modules/memory)
add_subdirectory(modules/intelligence)
add_subdirectory(modules/daemon)
add_subdirectory(modules/client_ipc)

# Local read-only web console (POSIX loopback HTTP). It reads the daemon
# database read-only and never joins the daemon process or its IPC socket.
if(UNIX)
    add_subdirectory(modules/console)
endif()

option(KLINA_BUILD_RENDERING "Build the class-opengl engine" ON)
option(KLINA_BUILD_ASSISTANT "Build the assistant desktop application" ON)
option(KLINA_BUILD_TESTS "Build product tests (CTest + vendored doctest)" OFF)

if(KLINA_BUILD_RENDERING)
    add_subdirectory(class-opengl)
endif()

if(KLINA_BUILD_ASSISTANT)
    add_subdirectory(assistant)
endif()

if(KLINA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
