# Shared artifact verification. The desktop's DisplayHost and the daemon's
# read-only Visual Project service both link this module; there is exactly one
# manifest/path/symlink/size/hash validation implementation. It has no WebKit,
# OpenGL or display-host dependency so the daemon can use it headlessly.
add_library(klina_artifacts STATIC
    src/ArtifactTypes.cpp
    src/ArtifactStore.cpp
    src/ArtifactRead.cpp
    src/Sha256.cpp
)
target_include_directories(klina_artifacts PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(klina_artifacts PUBLIC klina_common)
target_compile_features(klina_artifacts PUBLIC cxx_std_17)
if(COMMAND klina_enable_warnings)
    klina_enable_warnings(klina_artifacts)
endif()
