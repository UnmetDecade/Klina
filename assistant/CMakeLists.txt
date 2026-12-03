cmake_minimum_required(VERSION 3.16)
project(KlinaAssistant LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The web display backend is Objective-C++ (WKWebView). It stays in its own
# target so the portable Display Host core never depends on WebKit. CMake 4
# only allows enabling a language at the top-level project, so the superbuild
# enables OBJCXX in the root CMakeLists and this guard only covers a standalone
# assistant build.
if(APPLE AND NOT CMAKE_OBJCXX_COMPILER_LOADED)
    enable_language(OBJC)
    enable_language(OBJCXX)
endif()
set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

# clangd / IDE tooling picks this up from build/compile_commands.json.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES
   AND CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Rendering module. class-opengl is a standalone project; here we only consume
# its `engine` target. In the root superbuild the engine target already exists,
# so this block is skipped.
# ---------------------------------------------------------------------------
if(NOT TARGET engine)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../class-opengl
                     ${CMAKE_CURRENT_BINARY_DIR}/class_opengl
                     EXCLUDE_FROM_ALL)
endif()

# In the root superbuild klina_common already exists. The independent assistant
# build pulls it in so business code no longer reaches into engine headers.
if(NOT TARGET klina_common)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/common
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_common)
endif()

# In the root superbuild these already exist. The independent assistant build
# pulls in the foundation modules it consumes directly.
if(NOT TARGET klina_domain)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/domain
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_domain)
endif()

if(NOT TARGET klina_client)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/client
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_client)
endif()

# Daemon-backed backend: the desktop only needs the local IPC transport and
# its client. The daemon host itself is built by the root project.
if(NOT TARGET klina_protocol)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/protocol
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_protocol)
endif()

if(NOT TARGET klina_ipc)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/ipc
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_ipc)
endif()

if(NOT TARGET klina_client_ipc)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/client_ipc
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_client_ipc)
endif()

# Execution plane: the assistant composes tools, policy, security barriers
# and the simulator gateway. These stay simulator-only; there is no HA client.
if(NOT TARGET klina_security)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/security
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_security)
endif()

if(NOT TARGET klina_home)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/home
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_home)
endif()

if(NOT TARGET klina_tools)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/tools
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_tools)
endif()

if(NOT TARGET klina_home_tools)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/home_tools
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_home_tools)
endif()

# Read-only access to assistant.json for the desktop's theme/voice settings.
if(NOT TARGET klina_memory)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/memory
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_memory)
endif()
if(NOT TARGET klina_intelligence)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../modules/intelligence
                     ${CMAKE_CURRENT_BINARY_DIR}/klina_intelligence)
endif()

function(assistant_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# scene_core: the non-scene utilities that outlived the retired plan contract.
# JSON parsing/UTF-8, pack:name asset references, the speech envelope
# timeline and the courtesy gate. No GL and no scene schema.
# ---------------------------------------------------------------------------
add_library(scene_core STATIC
    frontend/scene/SceneJson.cpp
    frontend/scene/AssetRef.cpp
    frontend/scene/SceneSpeechTimeline.cpp
    frontend/scene/CourtesyGate.cpp
)
target_include_directories(scene_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# ---------------------------------------------------------------------------
# khse: the KHSE Scene Document 1.0 validator and scene runtime. No GL
# dependency, so real documents can be validated headlessly, inside the MCP
# tool, and by the renderer before a frame is compiled.
# ---------------------------------------------------------------------------
add_library(khse STATIC
    frontend/khse/KhseValidate.cpp
    frontend/khse/KhseRuntime.cpp
    frontend/khse/KhseSerialize.cpp
    frontend/khse/KhseTemplateAircraft.cpp
    frontend/khse/KhseTemplateEngine.cpp
    frontend/khse/KhseTemplateSolar.cpp
    frontend/khse/KhseTemplateAtom.cpp
    frontend/khse/KhseTemplateMachine.cpp
    frontend/khse/KhseTemplateGeneric.cpp
    # Fixed scene: home device state always renders its own subject, built
    # from the turn's tool audit. Weather is brain-authored.
    frontend/khse/KhseTemplateHome.cpp
    # Single router: ids, keyword order and registry composition live here.
    frontend/khse/KhseTemplateRouter.cpp
)
target_include_directories(khse PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(khse PUBLIC scene_core)

# ---------------------------------------------------------------------------
# hologram: product front-end rendering layer built on the engine
# ---------------------------------------------------------------------------
add_library(hologram STATIC
    frontend/hologram/Palette.cpp
    frontend/hologram/HologramRenderer.cpp
    # Internal layers. The public surface is HologramRenderer.h; detail/
    # owns the orb, the HUD and the staging primitives.
    frontend/hologram/detail/Geometry.cpp
    frontend/hologram/detail/Hud.cpp
    frontend/hologram/detail/OrbScene.cpp
    frontend/hologram/detail/OrbFrame.cpp
    frontend/hologram/detail/SceneStage.cpp
    # The legacy 5x7 dot fallback used when a text atlas is unavailable.
    frontend/hologram/detail/DotText.cpp
    # True-3D channel: camera that matches StageProjector, shared mesh
    # resources and the holographic material shaders.
    frontend/hologram/detail/Scene3D.cpp
    # KHSE: compiled scene -> Frame3D (meshes as depth occluders,
    # runtime structural edges as the wire colour pass, camera from the shot).
    frontend/hologram/detail/KhseAdapter.cpp
    frontend/hologram/detail/KhseGlm.cpp
    frontend/hologram/detail/KhseAnnotations.cpp
    frontend/hologram/detail/Mesh.cpp
    # Fixed scene: the home-device constellation. It owns its frame.
    frontend/hologram/detail/FixedScene.cpp
    frontend/hologram/detail/FixedSceneHome.cpp
    frontend/hologram/detail/FixedSceneIcons.cpp
    # Text atlas: every label the renderer draws.
    frontend/hologram/detail/TextAtlas.cpp
    # Assets: manifest resolution, sha256 and the star sprite atlas.
    # Runtime is offline; --asset-check reuses the same registry.
    frontend/hologram/detail/AssetRegistry.cpp
    # Scene documents reference vetted local assets as pack:name; this adapter
    # resolves them through the manifest registry and registers the OBJ mesh
    # with the KHSE compiler. No network, no arbitrary paths.
    frontend/hologram/detail/KhseAssetGeometry.cpp
)
target_include_directories(hologram PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# SHA-256 lives in klina_artifacts so the artifact validator and the asset
# registry hash identical bytes with one implementation.
target_link_libraries(hologram PUBLIC klina_artifacts)
# Stage B: stb_image_write encodes the audited frame as JPEG for MCP.
target_include_directories(hologram SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../class-opengl/third_party/stb)
target_compile_definitions(hologram PRIVATE
    KLINA_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets")
target_link_libraries(hologram PUBLIC engine scene_core khse
                      PRIVATE klina_common)

# ---------------------------------------------------------------------------
# klina_display: the Display Host core. It owns display instances, artifact
# verification, lifecycle, limits and backend registration. It has no scene
# format of its own and no WebKit dependency, so it can run headlessly with
# injected backends.
# ---------------------------------------------------------------------------
add_library(klina_display STATIC
    frontend/display/DisplayTypes.cpp
    frontend/display/DisplayBackend.cpp
    frontend/display/DisplayHost.cpp
    frontend/display/NativeDisplayBackend.cpp
)
target_include_directories(klina_display PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# Artifact verification is shared with the daemon through klina_artifacts;
# the display layer only maps its lifecycle limits onto the shared budgets.
target_link_libraries(klina_display PUBLIC klina_common klina_artifacts PRIVATE hologram)

# macOS web backends: Three.js / Canvas / SVG / GLB viewer all share one
# sandboxed WKWebView. Vendored web dependencies live under assets/display and
# are served read-only through klina-display://vendor/.
if(APPLE)
    add_library(klina_display_web STATIC
        frontend/display/WebDisplayBackend.mm
    )
    target_include_directories(klina_display_web
        PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(klina_display_web PRIVATE -fobjc-arc)
    target_compile_definitions(klina_display_web PRIVATE
        KLINA_DISPLAY_VENDOR_DIR="${CMAKE_CURRENT_SOURCE_DIR}/assets/display")
    find_library(WEBKIT_FRAMEWORK WebKit REQUIRED)
    find_library(COCOA_FRAMEWORK Cocoa REQUIRED)
    target_link_libraries(klina_display_web
        PUBLIC klina_display
        PRIVATE ${WEBKIT_FRAMEWORK} ${COCOA_FRAMEWORK} engine)

    # display_cycle: the §10.5 target-environment harness. It drives the real
    # WKWebView backend through load/show/dispose cycles on a hidden window and
    # reports RSS, live instances, staging directories and the GPU facts the
    # platform exposes. It is not part of the app and is not installed.
    add_executable(display_cycle tools/display_cycle/main.cpp)
    target_link_libraries(display_cycle PRIVATE
        klina_display_web klina_common klina_artifacts engine)
    assistant_enable_warnings(display_cycle)
endif()

# ---------------------------------------------------------------------------
# klina_voice: TTS/audio adapter layer. The platform audio framework is linked
# here only; business modules depend on the interfaces.
# ---------------------------------------------------------------------------
add_library(klina_voice STATIC
    apps/assistant/voice/KokoroSynthesizer.cpp
    apps/assistant/voice/SaySynthesizer.cpp
    apps/assistant/voice/AudioPlayer.cpp
)
target_include_directories(klina_voice PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# In-tree default for the Kokoro scripts (repo-root tts/). Installed layouts can
# still override with KLINA_TTS_PYTHON / KLINA_TTS_SCRIPT at runtime.
target_compile_definitions(klina_voice PRIVATE
    KLINA_TTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../tts")
target_link_libraries(klina_voice PUBLIC klina_common)

find_package(Threads REQUIRED)

if(APPLE)
    find_library(AUDIOTOOLBOX_FRAMEWORK AudioToolbox REQUIRED)
    target_link_libraries(klina_voice PRIVATE ${AUDIOTOOLBOX_FRAMEWORK})
endif()

# ---------------------------------------------------------------------------
# assistant_core: protocol -> control -> skills, turn execution. Voice is a
# separate dependency; this target no longer links AudioToolbox itself.
# ---------------------------------------------------------------------------
add_library(assistant_core STATIC
    apps/assistant/AssistantState.cpp
    apps/assistant/AssistantApp.cpp
    apps/assistant/TurnService.cpp
    apps/assistant/control/DeviceSimulator.cpp
    apps/assistant/control/HomeController.cpp
    apps/assistant/skills/SkillRouter.cpp
    apps/assistant/skills/WeatherSkill.cpp
    apps/assistant/skills/LightSkill.cpp
    apps/assistant/skills/ToolLightSkill.cpp
)
target_include_directories(assistant_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(assistant_core PUBLIC Threads::Threads klina_common klina_voice
    klina_domain)

# In-process implementation of IAssistantClient.
add_library(assistant_inprocess_client STATIC
    apps/assistant/InProcessAssistantClient.cpp
)
target_include_directories(assistant_inprocess_client PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(assistant_inprocess_client PUBLIC klina_client PRIVATE assistant_core)

# Presentation shell shared by every theme. It talks to the client contract
# and voice interfaces only, never to assistant_core.
add_library(assistant_ui STATIC
    apps/assistant/AssistantWindow.cpp
    apps/assistant/InteractionSession.cpp
    apps/assistant/TurnTimeline.cpp
    apps/assistant/ExplorationCamera.cpp
    apps/assistant/ReplyHonesty.cpp
    apps/assistant/perception/VoiceEvent.cpp
    apps/assistant/perception/VoicePerception.cpp
    apps/assistant/perception/MicrophoneVoice.cpp
)
target_include_directories(assistant_ui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# The Display Host is part of the shell: every turn can carry an agent-authored
# artifact that some backend renders natively. Only Apple builds can host web
# content, so the WKWebView backend links there; the core host always links.
target_link_libraries(assistant_ui PUBLIC hologram klina_display klina_client
    klina_voice klina_ipc Threads::Threads)
if(APPLE)
    target_link_libraries(assistant_ui PRIVATE klina_display_web)
endif()

# Desktop composition root: the only target that sees both the UI and the
# concrete client. Themes link this, so the UI stays implementation-neutral.
add_library(assistant_composition STATIC
    apps/assistant/DefaultAssistant.cpp
)
target_link_libraries(assistant_composition PUBLIC assistant_ui assistant_inprocess_client
    PRIVATE assistant_core klina_tools klina_security klina_home klina_home_tools
    klina_client_ipc klina_ipc klina_intelligence)

# ---------------------------------------------------------------------------
# the desktop app: one entry point, one look
# ---------------------------------------------------------------------------
add_executable(klina_assistant apps/assistant/main.cpp)
target_link_libraries(klina_assistant PRIVATE assistant_composition)

# ---------------------------------------------------------------------------
# capture_show: offline, fixed-timestep recorder for product footage. It drives
# the renderer with scripted idle/think/answer steps and reads the exact level
# envelope the device player computes; it never opens an audio device and never
# talks to a client or executor. Runs only with KLINA_SHOW_SCRIPT set.
# ---------------------------------------------------------------------------
add_executable(capture_show tools/capture_show/main.cpp)
target_link_libraries(capture_show PRIVATE hologram klina_voice)
assistant_enable_warnings(capture_show)

# ---------------------------------------------------------------------------
# scene_preview: renders one SceneSpec to a BMP so the intent layer's output
# can be inspected without running the whole assistant. It is the preview
# harness for the scene layer.
# ---------------------------------------------------------------------------
add_executable(scene_preview tools/scene_preview/main.cpp)
# The preview reads the persisted scene-label preference from assistant.json,
# so offline preview renders exactly what the desktop would. klina_voice
# supplies LoadAudioEnvelope, the same parser the desktop player uses, so
# voice-locked playback comes from the product path rather than a reader
# written for the preview.
target_link_libraries(scene_preview PRIVATE hologram klina_intelligence
                                             klina_ipc klina_voice)
assistant_enable_warnings(scene_preview)

# ---------------------------------------------------------------------------
# macOS speech helper: a signed .app bundle so LaunchServices/TCC can grant
# microphone and on-device Speech permissions. The assistant talks to it over a
# Unix socket; the helper is not a library.
# ---------------------------------------------------------------------------
if(APPLE)
    find_program(SWIFT_COMPILER swiftc)
    if(SWIFT_COMPILER)
        set(SPEECH_HELPER_APP
            ${CMAKE_CURRENT_BINARY_DIR}/klina_speech_helper.app)
        set(SPEECH_HELPER_BIN
            ${SPEECH_HELPER_APP}/Contents/MacOS/klina_speech_helper)
        set(SPEECH_HELPER_SRC
            ${CMAKE_CURRENT_SOURCE_DIR}/speech_helper/main.swift)
        set(SPEECH_HELPER_PLIST
            ${CMAKE_CURRENT_SOURCE_DIR}/speech_helper/Info.plist)
        add_custom_command(
            OUTPUT ${SPEECH_HELPER_BIN}
            COMMAND ${CMAKE_COMMAND} -E make_directory
                    ${SPEECH_HELPER_APP}/Contents/MacOS
            COMMAND ${SWIFT_COMPILER} -O ${SPEECH_HELPER_SRC}
                    -o ${SPEECH_HELPER_BIN}
                    -framework Speech -framework AVFoundation
            COMMAND ${CMAKE_COMMAND} -E copy ${SPEECH_HELPER_PLIST}
                    ${SPEECH_HELPER_APP}/Contents/Info.plist
            COMMAND codesign --force --deep --sign -
                    ${SPEECH_HELPER_APP}
            DEPENDS ${SPEECH_HELPER_SRC} ${SPEECH_HELPER_PLIST}
            COMMENT "Building the Klina speech helper app"
        )
        add_custom_target(klina_speech_helper ALL
                          DEPENDS ${SPEECH_HELPER_BIN})
        add_dependencies(klina_assistant klina_speech_helper)
    endif()
endif()

# ---------------------------------------------------------------------------
# warnings
# ---------------------------------------------------------------------------
foreach(target
    scene_core
    hologram
    klina_voice
    assistant_core
    assistant_inprocess_client
    assistant_ui
    assistant_composition
    klina_assistant)
    assistant_enable_warnings(${target})
endforeach()
