cmake_minimum_required(VERSION 3.16)
project(ClassOpenGL LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# clangd / IDE tooling picks this up from build/compile_commands.json.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES
   AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

option(ENGINE_WARNINGS_AS_ERRORS "Treat engine compiler warnings as errors" OFF)

function(engine_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(ENGINE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        if(ENGINE_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

# ---------------------------------------------------------------------------
# GLFW (FetchContent)
# ---------------------------------------------------------------------------
include(FetchContent)

set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glfw
    GIT_REPOSITORY https://github.com/glfw/glfw.git
    GIT_TAG        3.4
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(glfw)

# ---------------------------------------------------------------------------
# glm (FetchContent)
# ---------------------------------------------------------------------------
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLM_BUILD_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG        1.0.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(glm)

# ---------------------------------------------------------------------------
# glad (pre-generated OpenGL 3.3 core loader)
# ---------------------------------------------------------------------------
add_library(glad STATIC third_party/glad/src/glad.c)
target_include_directories(glad PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/glad/include)

# ---------------------------------------------------------------------------
# engine
# ---------------------------------------------------------------------------
add_library(engine STATIC
    engine/Window/Window.cpp
    engine/Renderer/Shader.cpp
    engine/Renderer/Buffer.cpp
    engine/Renderer/VertexArray.cpp
    engine/Renderer/Texture.cpp
    engine/Renderer/Camera.cpp
    engine/Renderer/Renderer.cpp
    engine/Renderer/ShaderLibrary.cpp
    engine/Renderer/RenderCommand.cpp
    engine/Renderer/OpenGLRendererAPI.cpp
    engine/Renderer/NullRendererAPI.cpp
    engine/Renderer/Mesh.cpp
    engine/Renderer/Model.cpp
    engine/Renderer/ObjLoader.cpp
    engine/Renderer/TextRenderer.cpp
    engine/Renderer/Framebuffer.cpp
    engine/Renderer/PostProcess.cpp
    engine/Renderer/ShadowMap.cpp
    engine/Renderer/Cubemap.cpp
)
target_include_directories(engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# Vendored stb headers define static helpers we do not call; SYSTEM keeps
# their warnings out of the engine's -Wall -Wextra -Werror build.
target_include_directories(engine SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)
target_link_libraries(engine PUBLIC glad glfw glm::glm)
target_compile_definitions(engine
    PUBLIC $<$<CONFIG:Debug>:DEBUG>
    PUBLIC ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets"
)

# ---------------------------------------------------------------------------
# warnings
# ---------------------------------------------------------------------------
engine_enable_warnings(engine)

# This project is the rendering module only. Applications (the Klina
# assistant, its themes and HUD) live in the sibling `assistant` project and
# consume the `engine` target from here.
