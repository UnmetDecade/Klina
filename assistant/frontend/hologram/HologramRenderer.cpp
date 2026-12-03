#include "frontend/hologram/HologramRenderer.h"

#include <glad/gl.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "engine/Core/GLCall.h"
#include "klina/common/Log.h"
#include "engine/Renderer/Buffer.h"
#include "engine/Renderer/Framebuffer.h"
#include "engine/Renderer/Mesh.h"
#include "engine/Renderer/PostProcess.h"
#include "engine/Renderer/Renderer.h"
#include "engine/Renderer/Shader.h"
#include "engine/Renderer/Texture.h"
#include "engine/Renderer/VertexArray.h"
#include "frontend/hologram/detail/AssetRegistry.h"
#include "frontend/hologram/detail/Dof.h"
#include "frontend/hologram/detail/FixedScene.h"
#include "frontend/hologram/detail/HologramInternal.h"
#include "frontend/hologram/detail/KhseAnnotations.h"
#include "frontend/hologram/detail/PrimitiveDraw.h"

// Stage B (visual feedback loop): encode the audited frame as JPEG so the MCP
// tool can hand the brain the picture it just composed. stb_image_write is a
// single-header public-domain encoder vendored under third_party/stb; it is
// included here as the one implementation TU.
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

namespace klina::hologram
{

// The renderer owns the GPU pipeline; geometry construction lives in detail/.
// Pulling the internals in here keeps the draw loop readable and makes the
// boundary between "build geometry" and "upload and draw" explicit.
using namespace detail;

namespace
{

unsigned int HalfExtent(int value)
{
    return std::max(1u, static_cast<unsigned int>(value) / 2u);
}

} // namespace

struct HologramRenderer::Impl
{
    const Palette& palette;
    int width;
    int height;

    Scene scene;
    FrameGeometry frame;
    // The orb assembly is built separately so it can be transformed as one
    // piece when it docks; stars and corner badges stay put.
    FrameGeometry core;

    // True-3D channel. `frame.scene3d` points here for each build, so scene
    // layers can push world-space meshes alongside their 2D geometry.
    Frame3D frame3d;
    std::unique_ptr<Shader> mesh3dShader;
    // World-space ribbons (orbits, rings, curve strokes). They run through the
    // same depth prepass and additive colour pass as the meshes, so a loop can
    // pass behind a planet instead of painting over it.
    std::unique_ptr<Shader> line3dShader;
    // One GPU mesh per shared CPU resource. A KHSE turn owns its mesh
    // resources: when the turn is replaced they are freed, and the allocator
    // hands the same address to the next document's meshes. A cache keyed by
    // the raw pointer alone would then draw the previous turn's geometry for
    // a new part (a box dressed as the old scene's sun). Every entry therefore
    // pins its resource, so an address cannot be reused while it is cached.
    // `Mesh` inside detail/ is the CPU .obj mesh; the engine's GPU mesh is
    // the global ::Mesh, so the cache spells it out.
    struct CachedGpuMesh
    {
        std::shared_ptr<const MeshResource3D> resource;
        std::unique_ptr<::Mesh> mesh;
    };
    std::unordered_map<const MeshResource3D*, CachedGpuMesh> mesh3dCache;
    // One GPU texture per resolved asset-texture path. Loads happen on first
    // draw; a failed load is remembered so the instance draws untextured and
    // the failure is logged once rather than every frame.
    std::unordered_map<std::string, std::unique_ptr<Texture>>
        mesh3dTextureCache;
    std::unordered_set<std::string> mesh3dTextureFailed;
    // Offline-baked Chinese atlas. Failure is non-fatal: text falls back to the
    // existing 5x7 dot matrix.
    TextAtlas textAtlas;
    // Particle sprite atlas (particles:star_atlas). Optional: when the pack is
    // absent or unreadable the star sprites fall back to round points.
    std::unique_ptr<Texture> starAtlas;

    std::unique_ptr<Shader> spriteShader;
    std::unique_ptr<Shader> starShader;
    std::unique_ptr<Shader> lineShader;
    std::unique_ptr<Shader> softLineShader;
    std::unique_ptr<Shader> glowShader;
    std::unique_ptr<Shader> textShader;
    std::unique_ptr<Shader> backgroundShader;
    std::unique_ptr<Shader> backdropShader;
    std::unique_ptr<Shader> brightShader;
    std::unique_ptr<Shader> blurShader;
    std::shared_ptr<Shader> outputShader;

    VertexBuffer spriteBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexBuffer starBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexBuffer lineBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexBuffer softLineBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexBuffer glowBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexBuffer textBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexBuffer line3dBuffer{nullptr, 0, GL_DYNAMIC_DRAW};
    VertexArray spriteArray;
    VertexArray starArray;
    VertexArray lineArray;
    VertexArray softLineArray;
    VertexArray glowArray;
    VertexArray textArray;
    VertexArray line3dArray;

    VertexBuffer screenBuffer{nullptr, 0, GL_STATIC_DRAW};
    VertexArray screenArray;

    std::unique_ptr<PostProcess> postProcess;
    // True-3D HDR target. It is separate from the main scene so its depth can
    // be a sampleable texture rather than a renderbuffer; the 3D channel is
    // depth-of-field processed and then added into the main scene before any
    // 2D overlay is drawn. Empty 3D frames never touch this target, which is
    // what keeps pure-2D output bit-identical.
    std::unique_ptr<Framebuffer> scene3dTarget;
    std::unique_ptr<Shader> dofShader;
    std::unique_ptr<Framebuffer> bloomBright;
    std::unique_ptr<Framebuffer> bloomBlurA;
    std::unique_ptr<Framebuffer> bloomBlurB;

    Impl(int widthPx, int heightPx, const std::string& fontPack)
        : palette(OrbPalette())
        , width(widthPx)
        , height(heightPx)
    {
        const std::string assetDir = ASSET_DIR;

        textAtlas.Load(ContentRoot(), fontPack);

        // The particle atlas is optional content. It goes through the same
        // pack/licence/sha256 resolution as models; if the pack is absent or
        // unreadable, textured star sprites fall back to round points.
        {
            const scene::AssetRef starRef{"particles", "star_atlas"};
            ResolvedAsset resolved;
            std::string error;
            if (AssetRegistry::Instance().Resolve(starRef, resolved, error))
            {
                try
                {
                    starAtlas = std::make_unique<Texture>(resolved.path);
                }
                catch (const std::exception& exception)
                {
                    LOG_WARN("Star atlas: " << exception.what());
                }
            }
            else
            {
                LOG_WARN("Star atlas: " << error);
            }
        }

        spriteShader = std::make_unique<Shader>(
            assetDir + "/shaders/ui.vert",
            assetDir + "/shaders/ui_sprite.frag");
        starShader = std::make_unique<Shader>(
            assetDir + "/shaders/ui.vert",
            assetDir + "/shaders/ui_star.frag");
        lineShader = std::make_unique<Shader>(
            assetDir + "/shaders/ui.vert",
            assetDir + "/shaders/ui_line.frag");
        softLineShader = std::make_unique<Shader>(
            assetDir + "/shaders/ui.vert",
            assetDir + "/shaders/ui_softline.frag");
        glowShader = std::make_unique<Shader>(
            assetDir + "/shaders/ui.vert",
            assetDir + "/shaders/ui_glow.frag");
        textShader = std::make_unique<Shader>(
            assetDir + "/shaders/ui_text.vert",
            assetDir + "/shaders/ui_text.frag");
        backgroundShader = std::make_unique<Shader>(
            assetDir + "/shaders/postprocess.vert",
            assetDir + "/shaders/" + kBackgroundShader);
        backdropShader = std::make_unique<Shader>(
            KhseBackdropVertexSource(), KhseBackdropFragmentSource());
        brightShader = std::make_unique<Shader>(
            assetDir + "/shaders/postprocess.vert",
            assetDir + "/shaders/hdr_bright.frag");
        blurShader = std::make_unique<Shader>(
            assetDir + "/shaders/postprocess.vert",
            assetDir + "/shaders/hdr_blur.frag");

        // The holographic material is a custom shader, not the engine's PBR
        // material: fresnel rim, scanlines, one upper-left light. It draws
        // into the same HDR target as the 2D canvas, so bloom stays identical.
        mesh3dShader = std::make_unique<Shader>(
            HologramMeshVertexSource(), HologramMeshFragmentSource());
        line3dShader = std::make_unique<Shader>(
            HologramLineVertexSource(), HologramLineFragmentSource());

        const VertexAttribute uiAttributes[] = {
            {2, GL_FLOAT, false, sizeof(UiVertex), offsetof(UiVertex, position)},
            {4, GL_FLOAT, false, sizeof(UiVertex), offsetof(UiVertex, color)},
            {1, GL_FLOAT, false, sizeof(UiVertex), offsetof(UiVertex, size)},
            {1, GL_FLOAT, false, sizeof(UiVertex), offsetof(UiVertex, edge)},
            {2, GL_FLOAT, false, sizeof(UiVertex), offsetof(UiVertex, local)},
            {1, GL_FLOAT, false, sizeof(UiVertex),
             offsetof(UiVertex, viewDepth)},
        };

        spriteArray.Bind();
        spriteArray.AddVertexBuffer(spriteBuffer, uiAttributes, 6);
        spriteArray.Unbind();

        starArray.Bind();
        starArray.AddVertexBuffer(starBuffer, uiAttributes, 6);
        starArray.Unbind();

        lineArray.Bind();
        lineArray.AddVertexBuffer(lineBuffer, uiAttributes, 6);
        lineArray.Unbind();

        softLineArray.Bind();
        softLineArray.AddVertexBuffer(softLineBuffer, uiAttributes, 6);
        softLineArray.Unbind();

        glowArray.Bind();
        glowArray.AddVertexBuffer(glowBuffer, uiAttributes, 6);
        glowArray.Unbind();

        const VertexAttribute textAttributes[] = {
            {2, GL_FLOAT, false, sizeof(TextVertex),
             offsetof(TextVertex, position)},
            {2, GL_FLOAT, false, sizeof(TextVertex), offsetof(TextVertex, uv)},
            {4, GL_FLOAT, false, sizeof(TextVertex),
             offsetof(TextVertex, color)},
        };
        textArray.Bind();
        textArray.AddVertexBuffer(textBuffer, textAttributes, 3);
        textArray.Unbind();

        const VertexAttribute line3dAttributes[] = {
            {3, GL_FLOAT, false, sizeof(LineVertex3D),
             offsetof(LineVertex3D, position)},
            {4, GL_FLOAT, false, sizeof(LineVertex3D),
             offsetof(LineVertex3D, color)},
        };
        line3dArray.Bind();
        line3dArray.AddVertexBuffer(line3dBuffer, line3dAttributes, 2);
        line3dArray.Unbind();

        const float screenQuadVertices[] = {
            -1.0f, -1.0f, 0.0f, 0.0f,
             1.0f, -1.0f, 1.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 1.0f,
            -1.0f, -1.0f, 0.0f, 0.0f,
             1.0f,  1.0f, 1.0f, 1.0f,
            -1.0f,  1.0f, 0.0f, 1.0f,
        };
        screenBuffer.SetData(screenQuadVertices, sizeof(screenQuadVertices));

        const VertexAttribute screenAttributes[] = {
            {2, GL_FLOAT, false, 4 * sizeof(float), 0},
            {2, GL_FLOAT, false, 4 * sizeof(float), 2 * sizeof(float)},
        };
        screenArray.Bind();
        screenArray.AddVertexBuffer(screenBuffer, screenAttributes, 2);
        screenArray.Unbind();

        BuildScene(scene);
        BuildStars(scene.stars, width, height);

        postProcess = std::make_unique<PostProcess>(
            static_cast<unsigned int>(width),
            static_cast<unsigned int>(height), true);
        outputShader = std::make_shared<Shader>(
            assetDir + "/shaders/postprocess.vert",
            assetDir + "/shaders/" + kOutputShader);
        postProcess->SetOutputTransform(outputShader, true);

        // The 3D target keeps an RGBA16F colour plus a real depth texture.
        // GL 3.3 core guarantees DEPTH_COMPONENT24 is a renderable,
        // sampleable attachment; the DOF and soft-particle passes read it.
        scene3dTarget = std::make_unique<Framebuffer>(
            static_cast<unsigned int>(width),
            static_cast<unsigned int>(height), true, false, true);
        dofShader = std::make_unique<Shader>(
            assetDir + "/shaders/postprocess.vert",
            assetDir + "/shaders/hdr_dof_composite.frag");

        bloomBright = std::make_unique<Framebuffer>(
            HalfExtent(width), HalfExtent(height), true);
        bloomBlurA = std::make_unique<Framebuffer>(
            HalfExtent(width), HalfExtent(height), true);
        bloomBlurB = std::make_unique<Framebuffer>(
            HalfExtent(width), HalfExtent(height), true);

        frame.sprites.reserve(16384);
        frame.starSprites.reserve(4096);
        frame.lines.reserve(65536);
        frame.softLines.reserve(65536);
        frame.glows.reserve(512);
        frame.texts.reserve(2048u * 6u);
        // Orbits, rings and curves share this buffer; a solar scene's eight
        // 128-point loops fit without a mid-frame reallocation.
        frame3d.lines.vertices.reserve(kMaxLine3DVertices / 2u);
    }

    void Resize(int widthPx, int heightPx)
    {
        if (widthPx <= 0 || heightPx <= 0)
        {
            return;
        }
        width = widthPx;
        height = heightPx;

        postProcess->Resize(static_cast<unsigned int>(width),
                            static_cast<unsigned int>(height));
        scene3dTarget->Resize(static_cast<unsigned int>(width),
                              static_cast<unsigned int>(height));
        bloomBright->Resize(HalfExtent(width), HalfExtent(height));
        bloomBlurA->Resize(HalfExtent(width), HalfExtent(height));
        bloomBlurB->Resize(HalfExtent(width), HalfExtent(height));
        BuildStars(scene.stars, width, height);
    }

    ::Mesh& GpuMesh(const std::shared_ptr<const MeshResource3D>& resource)
    {
        auto it = mesh3dCache.find(resource.get());
        if (it == mesh3dCache.end())
        {
            CachedGpuMesh entry;
            entry.resource = resource;
            entry.mesh =
                std::make_unique<::Mesh>(resource->vertices, resource->indices);
            it = mesh3dCache.emplace(resource.get(), std::move(entry)).first;
        }
        return *it->second.mesh;
    }

    // Turns end and their meshes stay pinned so their addresses remain valid
    // cache keys. A long session would otherwise keep every past scene's GPU
    // buffers alive. Dropping the whole cache between frames is safe (every
    // live instance is re-uploaded on demand) and keeps the bound simple.
    void TrimMesh3DCache()
    {
        constexpr std::size_t kMaxCachedMeshes = 256;
        if (mesh3dCache.size() > kMaxCachedMeshes)
        {
            mesh3dCache.clear();
        }
    }

    // Lazy asset texture. A missing or undecodable PNG leaves the instance
    // untextured; the material shader already treats that as its original
    // path, so the fallback is visually and byte-wise the old draw.
    Texture* MeshTexture(const std::string& path)
    {
        if (path.empty())
        {
            return nullptr;
        }
        auto cached = mesh3dTextureCache.find(path);
        if (cached != mesh3dTextureCache.end())
        {
            return cached->second.get();
        }
        if (mesh3dTextureFailed.count(path) != 0)
        {
            return nullptr;
        }
        try
        {
            auto texture = std::make_unique<Texture>(path);
            Texture* raw = texture.get();
            mesh3dTextureCache.emplace(path, std::move(texture));
            return raw;
        }
        catch (const std::exception& exception)
        {
            mesh3dTextureFailed.insert(path);
            LOG_WARN("Mesh texture: " << exception.what()
                                      << " (drawing untextured)");
            return nullptr;
        }
    }

    // Draws the true-3D channel into the HDR scene target. Two passes:
    // a depth-only prepass so overlapping volumes resolve correctly, then an
    // additive colour pass at equal depth. The 2D canvas afterwards remains a
    // depth-less overlay, exactly as before.
    void DrawMeshChannel(const Frame3D& stage3d, float time)
    {
        if (stage3d.meshes.empty() && stage3d.lines.Empty())
        {
            return;
        }
        TrimMesh3DCache();

        // Upper-left key light by default (the old screen-space bodies' light).
        // A frame may raise it towards the top of the frame; mixed KHSE scenes
        // do, because a near-axis light flattens a body seen from the side.
        const glm::vec3 lightDirView = glm::normalize(stage3d.keyLight);

        // A scene that contains a star is lit by that star. Resolve its centre
        // once in world space; each mesh then receives it in its own view
        // space, because the channel may hold more than one stage camera.
        // Scenes without a star keep the key light above, byte for byte.
        bool hasStar = false;
        glm::vec3 starWorld(0.0f);
        for (const MeshInstance3D& instance : stage3d.meshes)
        {
            if (instance.proceduralPlanet != 5)
            {
                continue;
            }
            const glm::vec4 starOrigin =
                instance.model * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            starWorld = glm::vec3(
                glm::inverse(instance.camera.view) * starOrigin);
            hasStar = true;
            break;
        }

        // Cinematic distance tint for the whole 3D channel. It is a pure
        // function of the palette and view distance, so two runs of one plan
        // still match pixel for pixel.
        const glm::vec3 fogColor =
            Lrgb(glm::mix(palette.particleCool, palette.star, 0.45f)) * 0.18f;
        const auto applyFog = [fogColor](Shader& shader)
        {
            shader.SetUniform("uFogColor", fogColor);
            shader.SetUniform("uFogNear", kStageFogNear);
            shader.SetUniform("uFogFar", kStageFogFar);
            shader.SetUniform("uFogStrength", kStageFogStrength);
        };

        GLCall(glEnable(GL_DEPTH_TEST));
        GLCall(glDepthFunc(GL_LESS));
        GLCall(glDepthMask(GL_TRUE));
        GLCall(glDisable(GL_BLEND));
        // The sphere's indices wind inward; shading uses the stored normals,
        // so both faces must rasterise. The depth prepass discards the back.
        GLCall(glDisable(GL_CULL_FACE));
        // The SDF cube is seen from outside; culling stays off for it too so
        // the camera can sit inside a bounding cube without losing the entry
        // surface.

        const glm::vec3 keyLightColor = stage3d.keyLightColor;
        const float keyLightIntensity = stage3d.keyLightIntensity;
        const auto applyMesh = [this, time, lightDirView, hasStar, starWorld,
                                keyLightColor, keyLightIntensity,
                                &applyFog](const MeshInstance3D& instance)
        {
            // Mesh::Draw unbinds the program when it returns, so every
            // instance re-binds before touching uniforms. Without this the
            // second body silently inherited the first body's transform.
            mesh3dShader->Bind();
            mesh3dShader->SetUniform("uTime", time);
            mesh3dShader->SetUniform("uLightDirView", lightDirView);
            mesh3dShader->SetUniform("uLightColor", keyLightColor);
            mesh3dShader->SetUniform("uLightIntensity", keyLightIntensity);
            // The star, when there is one, in this instance's view space. The
            // shader uses it only for procedural bodies; a textured planet
            // keeps its material shading.
            mesh3dShader->SetUniform("uStarLightOn", hasStar ? 1.0f : 0.0f);
            mesh3dShader->SetUniform(
                "uStarLightPos",
                glm::vec3(instance.camera.view * glm::vec4(starWorld, 1.0f)));
            applyFog(*mesh3dShader);
            const HologramMaterial3D& material = instance.material;
            mesh3dShader->SetUniform("uView", instance.camera.view);
            mesh3dShader->SetUniform("uViewProjection",
                                     instance.camera.viewProjection);
            mesh3dShader->SetUniform("uModel", instance.model);
            mesh3dShader->SetUniform("uNormalMatrix",
                                     instance.normalMatrix);
            mesh3dShader->SetUniform("uColor", material.color);
            mesh3dShader->SetUniform("uRimColor", material.rimColor);
            // The surface pass uses its own alpha; material.opacity remains
            // the edge weight used by the wireframe pass.
            mesh3dShader->SetUniform("uOpacity", instance.surfaceOpacity);
            mesh3dShader->SetUniform("uRimStrength", material.rimStrength);
            mesh3dShader->SetUniform("uRimPower", material.rimPower);
            mesh3dShader->SetUniform("uDiffuse", material.diffuse);
            mesh3dShader->SetUniform("uAmbient", material.ambient);
            mesh3dShader->SetUniform("uScanline", material.scanline);
            mesh3dShader->SetUniform("uEmissive", material.emissive);
            mesh3dShader->SetUniform("uSpecular", material.specular);
            mesh3dShader->SetUniform("uShininess", material.shininess);
            mesh3dShader->SetUniform("uFillStrength", material.fillStrength);

            // Unit 2 is free through the whole frame: unit 0 carries the UI
            // atlas and unit 1 the true-3D depth texture.
            Texture* texture = MeshTexture(instance.texturePath);
            mesh3dShader->SetUniform("uTexture", 2);
            mesh3dShader->SetUniform("uUseTexture", texture != nullptr ? 1 : 0);
            mesh3dShader->SetUniform("uTextureScale", instance.textureScale);
            mesh3dShader->SetUniform("uTextureTint", instance.textureTint);
            mesh3dShader->SetUniform("uProceduralPlanet",
                                     texture == nullptr
                                         ? instance.proceduralPlanet : 0);
            if (texture != nullptr)
            {
                texture->Bind(2);
            }
        };

        // Ribbons are CPU-expanded into world-space triangles once per frame;
        // both passes then draw the same buffer. Uploading here keeps the
        // depth prepass and the colour pass identical without a second copy.
        const bool hasLines = !stage3d.lines.Empty();
        if (hasLines)
        {
            line3dBuffer.SetData(
                stage3d.lines.vertices.data(),
                stage3d.lines.vertices.size() * sizeof(LineVertex3D),
                GL_DYNAMIC_DRAW);
        }
        // NDC depth bias for edges that trace a painted surface. See the line
        // vertex shader: coplanar strokes need this to win LEQUAL.
        constexpr float kSurfaceEdgeNudge = 2.5e-4f;
        const auto drawLines = [this, time, &stage3d, fogColor, hasLines](
                                   bool biased, float weight = 1.0f,
                                   float depthNudge = 0.0f)
        {
            if (!hasLines)
            {
                return;
            }
            Shader& shader = *line3dShader;
            shader.Bind();
            shader.SetUniform("uTime", time);
            // A restrained scanline: lines are read, so the band must not
            // break the stroke the way it does on a large body.
            shader.SetUniform("uScanline", 0.20f);
            shader.SetUniform("uWeight", weight);
            shader.SetUniform("uDepthNudge", depthNudge);
            shader.SetUniform("uView", stage3d.lines.camera.view);
            shader.SetUniform("uViewProjection",
                              stage3d.lines.camera.viewProjection);
            // Lines follow the batch's own depth window: a KHSE scene sizes it
            // around its real subject, other frames keep the stage constants.
            shader.SetUniform("uFogColor", fogColor);
            shader.SetUniform("uFogNear", stage3d.lines.fogNear);
            shader.SetUniform("uFogFar", stage3d.lines.fogFar);
            shader.SetUniform("uFogStrength", stage3d.lines.fogStrength);
            shader.SetUniform("uDepthFade",
                              std::clamp(stage3d.lines.depthFade, 0.0f, 1.0f));
            // The three strands overlap at every joint, and their interpolated
            // depths differ by a fraction of a pixel. Without a tiny
            // camera-ward bias the colour pass loses some core fragments to a
            // neighbouring strand's prepass depth, which reads as dashes.
            if (biased)
            {
                GLCall(glEnable(GL_POLYGON_OFFSET_FILL));
                GLCall(glPolygonOffset(-1.0f, -1.0f));
            }
            line3dArray.Bind();
            GLCall(glDrawArrays(
                GL_TRIANGLES, 0,
                static_cast<GLsizei>(stage3d.lines.vertices.size())));
            line3dArray.Unbind();
            if (biased)
            {
                GLCall(glDisable(GL_POLYGON_OFFSET_FILL));
            }
            shader.Unbind();
        };

        // Mixed solid/wire scenes composite surfaces in true alpha; the
        // historical hologram frames keep the additive look. Classification is
        // per instance, once per frame:
        //  - face > 0        : paints a lit surface. >= 0.999 is opaque and
        //                      writes depth in the prepass.
        //  - face in (0,1)   : transparent surface (a casing); drawn back to
        //                      front with alpha, never writes depth, so the
        //                      internals behind it stay visible.
        //  - face == 0 or    : occluder only. It fills the depth buffer so the
        //    `depthOnly`       wire pass hides edges behind the body, but no
        //                      face is painted (the historical wireframe look).
        const bool alphaSurfaces =
            stage3d.surfaceBlend == SurfaceBlend3D::Alpha;
        const auto faceAlpha = [](const MeshInstance3D& instance)
        {
            if (instance.depthOnly)
            {
                return 0.0f;
            }
            return std::clamp(instance.surfaceOpacity, 0.0f, 1.0f);
        };
        const auto hasFace = [&faceAlpha](const MeshInstance3D& instance)
        { return faceAlpha(instance) > 0.001f; };

        bool paintsSurfaces = false;
        for (const MeshInstance3D& instance : stage3d.meshes)
        {
            if (instance.mesh && !instance.mesh->indices.empty()
                && hasFace(instance))
            {
                paintsSurfaces = true;
                break;
            }
        }

        // Depth prepass: no colour, nearest surface per pixel.
        GLCall(glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE));
        for (const MeshInstance3D& instance : stage3d.meshes)
        {
            if (!instance.mesh || instance.mesh->indices.empty())
            {
                continue;
            }
            // A transparent surface must not hide what is behind it; only
            // opaque faces and explicit occluders write depth.
            if (alphaSurfaces && hasFace(instance) && faceAlpha(instance) < 0.999f)
            {
                continue;
            }
            applyMesh(instance);
            GpuMesh(instance.mesh).Draw(*mesh3dShader);
        }
        // Ribbons write depth in the prepass so DOF and the 2D soft-particle
        // pass see them exactly like a mesh surface.
        drawLines(false);

        // Colour pass: draw only the surface the prepass kept. Depth writes
        // are off so overlapping instanced surfaces do not fight over the
        // buffer.
        GLCall(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE));
        GLCall(glEnable(GL_BLEND));
        GLCall(glDepthFunc(GL_LEQUAL));
        GLCall(glDepthMask(GL_FALSE));
        if (!alphaSurfaces)
        {
            GLCall(glBlendFunc(GL_SRC_ALPHA, GL_ONE));
        }
        // KHSE scenes opt into surfaces per part. A home-scene frame keeps the
        // old "draw every body" behaviour; a KHSE wireframe frame paints only
        // the parts whose appearance asks for a face, while the ribbon pass
        // still supplies every part's structural edges.
        const bool paintAll = !stage3d.wireframe;
        if (paintAll || paintsSurfaces)
        {
            GLCall(glBlendFunc(
                GL_SRC_ALPHA, alphaSurfaces ? GL_ONE_MINUS_SRC_ALPHA : GL_ONE));
            if (alphaSurfaces)
            {
                // Transparent casings need a stable back-to-front order; a
                // solid pass first, then the transparent instances sorted by
                // their centre's view depth, farthest first.
                std::vector<const MeshInstance3D*> transparent;
                for (const MeshInstance3D& instance : stage3d.meshes)
                {
                    if (!instance.mesh || instance.mesh->indices.empty()
                        || !hasFace(instance))
                    {
                        continue;
                    }
                    if (faceAlpha(instance) < 0.999f)
                    {
                        transparent.push_back(&instance);
                        continue;
                    }
                    applyMesh(instance);
                    GpuMesh(instance.mesh).Draw(*mesh3dShader);
                }
                const auto viewDepth = [](const MeshInstance3D& instance)
                {
                    return (instance.camera.view * instance.model
                            * glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)).z;
                };
                std::sort(transparent.begin(), transparent.end(),
                          [&viewDepth](const MeshInstance3D* a,
                                       const MeshInstance3D* b)
                          { return viewDepth(*a) < viewDepth(*b); });
                for (const MeshInstance3D* instance : transparent)
                {
                    applyMesh(*instance);
                    GpuMesh(instance->mesh).Draw(*mesh3dShader);
                }
            }
            else
            {
                for (const MeshInstance3D& instance : stage3d.meshes)
                {
                    if (!instance.mesh || instance.mesh->indices.empty())
                    {
                        continue;
                    }
                    if (stage3d.wireframe && !hasFace(instance))
                    {
                        continue;
                    }
                    applyMesh(instance);
                    GpuMesh(instance.mesh).Draw(*mesh3dShader);
                }
            }
        }
        if (stage3d.wireframe && !paintsSurfaces)
        {
            // Far-side underlay: the same ribbons with depth ignored at a
            // fraction of the weight. A depth-tested cage alone leaves a
            // sphere as a bowl of front-half arcs; the faint far side closes
            // it into a globe arc by arc, and internals read through a
            // casing the way a hologram should. Once a scene paints real
            // surfaces the underlay would draw a ghost double edge over every
            // solid body, so it is skipped.
            GLCall(glDepthFunc(GL_ALWAYS));
            drawLines(true, 0.30f);
            GLCall(glDepthFunc(GL_LEQUAL));
        }
        // Edges are emissive strokes. Once real surfaces are painted they
        // become outlines instead: additive white over a lit body burns to a
        // bleached band, so in the mixed mode the strokes composite in alpha
        // and darken/enrich the surface they trace. A pure wireframe KHSE
        // frame keeps the additive hologram look.
        GLCall(glBlendFunc(GL_SRC_ALPHA,
                           (alphaSurfaces && paintsSurfaces)
                               ? GL_ONE_MINUS_SRC_ALPHA
                               : GL_ONE));
        // A stroke that traces a painted face shares its depth, so nudge it
        // toward the eye; a pure wireframe batch is not coplanar with anything
        // and keeps the historical behaviour byte for byte.
        drawLines(true, 1.0f,
                  (alphaSurfaces && paintsSurfaces) ? kSurfaceEdgeNudge
                                                    : 0.0f);
        mesh3dShader->Unbind();
        GLCall(glActiveTexture(GL_TEXTURE0));

        // Hand the canvas back in the state the 2D layers expect.
        GLCall(glDepthMask(GL_TRUE));
        GLCall(glDepthFunc(GL_LESS));
        GLCall(glDisable(GL_DEPTH_TEST));
    }

    // Adds the depth-of-field processed 3D target into the scene target that
    // is currently bound. Additive, exactly like the old direct 3D draw, so
    // in-focus pixels keep the same brightness; only defocused neighbourhoods
    // change. Called only when the frame has 3D content.
    void CompositeDof(const Frame3D& stage3d)
    {
        float nearPlane = kDofNearPlane;
        float farPlane = kDofFarPlane;
        if (!stage3d.meshes.empty())
        {
            nearPlane = stage3d.meshes.front().camera.nearPlane;
            farPlane = stage3d.meshes.front().camera.farPlane;
        }
        else if (!stage3d.lines.Empty())
        {
            nearPlane = stage3d.lines.camera.nearPlane;
            farPlane = stage3d.lines.camera.farPlane;
        }

        GLCall(glDisable(GL_DEPTH_TEST));
        GLCall(glEnable(GL_BLEND));
        GLCall(glBlendFunc(GL_ONE, GL_ONE));

        dofShader->Bind();
        dofShader->SetUniform("uSceneTexture", 0);
        dofShader->SetUniform("uDepthTexture", 1);
        dofShader->SetUniform("uResolution",
                              glm::vec2(static_cast<float>(width),
                                        static_cast<float>(height)));
        dofShader->SetUniform("uNear", nearPlane);
        dofShader->SetUniform("uFar", farPlane);
        dofShader->SetUniform("uFocusDistance", kDofFocusDistance);
        dofShader->SetUniform(
            "uCocStrength",
            kDofCocStrength
                * std::clamp(stage3d.post.dofStrength, 0.0f, 2.0f));
        dofShader->SetUniform("uMaxBlurPixels",
                              ScaledMaxBlurPixels(width));

        GLCall(glActiveTexture(GL_TEXTURE0));
        GLCall(glBindTexture(GL_TEXTURE_2D,
                             scene3dTarget->GetColorAttachmentID()));
        GLCall(glActiveTexture(GL_TEXTURE1));
        GLCall(glBindTexture(GL_TEXTURE_2D,
                             scene3dTarget->GetDepthAttachmentID()));

        screenArray.Bind();
        GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
        screenArray.Unbind();

        dofShader->Unbind();
        GLCall(glActiveTexture(GL_TEXTURE0));
        GLCall(glDisable(GL_BLEND));
    }

    // Hands one 2D shader the soft-particle inputs. `enabled` is false for a
    // frame without true-3D content: the shader then skips the depth lookup
    // altogether, so a pure-2D canvas is bit-identical to the pre-3D build
    // even though the depth attachment still exists. Only vertices with a
    // positive view depth ever fade; HUD strokes keep view depth 0.
    void ApplySoftParticles(Shader& shader,
                            const Frame3D& stage3d,
                            bool enabled,
                            const glm::vec2& resolution)
    {
        shader.SetUniform("uResolution", resolution);
        shader.SetUniform("uSoftParticles", enabled ? 1 : 0);
        if (!enabled)
        {
            return;
        }

        float nearPlane = kDofNearPlane;
        float farPlane = kDofFarPlane;
        if (!stage3d.meshes.empty())
        {
            nearPlane = stage3d.meshes.front().camera.nearPlane;
            farPlane = stage3d.meshes.front().camera.farPlane;
        }
        else if (!stage3d.lines.Empty())
        {
            nearPlane = stage3d.lines.camera.nearPlane;
            farPlane = stage3d.lines.camera.farPlane;
        }

        shader.SetUniform("uDepthTexture", 1);
        shader.SetUniform("uNear", nearPlane);
        shader.SetUniform("uFar", farPlane);
        shader.SetUniform("uFadeDistance", kSoftParticleFadeDistance);
    }

    void Render(const HologramFrame& state)
    {
        if (state.width != width || state.height != height)
        {
            Resize(state.width, state.height);
        }

        const float time = state.time;
        const float thinkMix = std::clamp(state.thinkMix, 0.0f, 1.0f);
        const float speakMix = std::clamp(state.speakMix, 0.0f, 1.0f);

        // Continuous equivalent of the old discrete mode table.
        const float speed = 0.58f + 1.07f * thinkMix + 0.47f * speakMix;
        const float breath =
            0.5f + 0.5f * std::sin(time * (1.1f + 1.7f * thinkMix));
        const float speakPulse = 0.5f + 0.5f * std::sin(time * 7.5f);
        const float pulse = glm::mix(breath, speakPulse, speakMix);

        const float rotY = time * 0.17f * speed;
        const float rotX = -0.12f + std::sin(time * 0.23f) * 0.08f;

        const glm::vec2 center(static_cast<float>(width) * 0.5f,
                               static_cast<float>(height) * 0.5f);
        const float radius =
            static_cast<float>(std::min(width, height)) * 0.36f
            * (1.0f + 0.012f * std::sin(time * 0.6f));
        const float roll = 0.05f * std::sin(time * 0.13f);

        Projector project;
        project.cosY = std::cos(rotY);
        project.sinY = std::sin(rotY);
        project.cosX = std::cos(rotX);
        project.sinX = std::sin(rotX);
        project.rollCos = std::cos(roll);
        project.rollSin = std::sin(roll);
        project.center = center;
        project.radius = radius;

        // A Focus scene takes over the centre, so the orb makes room instead
        // of being cut away: it shrinks to the size of the answer badge, then
        // travels to the top-left corner. Both stages overlap slightly, and
        // the reverse order on the way back means it reaches the centre
        // before it grows again.
        const float dock = std::clamp(state.orbDock, 0.0f, 1.0f);
        const float dockRadius = 72.0f * state.dpr; // the answer badge body
        // Shrink completes before the travel starts, so on entry the orb is
        // small first and then flies to the corner; unwinding does the exact
        // reverse (home first, then grow).
        const float shrink = glm::smoothstep(0.0f, 0.50f, dock);
        const float travel = glm::smoothstep(0.40f, 1.0f, dock);
        const float dockScale = std::max(dockRadius / radius, 0.02f);
        const float coreScale = glm::mix(1.0f, dockScale, shrink);
        const glm::vec2 dockAnchor(dockRadius + 64.0f * state.dpr,
                                   dockRadius + 64.0f * state.dpr);
        const glm::vec2 coreCenter = glm::mix(center, dockAnchor, travel);

        frame.Clear();
        // The 3D sink is per-frame and non-owning. Clearing it here (instead
        // of inside FrameGeometry::Clear) is what keeps the 2D canvas type
        // independent of the 3D channel.
        frame3d.Clear();
        frame.scene3d = &frame3d;

        const bool sceneBackdrop = state.extra3d != nullptr
            && state.extra3d->backdrop.enabled;
        if (!state.blackBackdrop && !sceneBackdrop)
        {
            PushStars(scene, palette, time, state.dpr, frame);
        }
        BuildFrame(scene, project, palette, time, speed, pulse,
                   thinkMix, speakMix, state.audioLevel,
                   center, radius, state.dpr, state.effects, core);
        PushPresentationSignal(core, time, state.activityMix, state.errorMix,
                               center, radius, state.dpr, palette);
        if (dock > 0.0005f)
        {
            TransformGeometry(core, center, coreCenter, coreScale);
        }
        AppendGeometry(frame, core);

        // Fixed scenes (home devices / weather): the renderer owns the text
        // atlas, so the caller supplies only the facts. The scene takes over
        // the stage while its mix is up; the orb has already docked by then.
        if (state.fixedScene != nullptr)
        {
            PushFixedScene(frame, &frame3d, *state.fixedScene, palette,
                           textAtlas, width, height, state.dpr);
        }

        // Corner indicators. During an answer the orb itself is the indicator:
        // the docked orb sits in the top-left, so nothing occupies the
        // bottom-right where the scene needs to breathe.
        PushBeacon(frame, time, state.listenMix,
                   width, height, state.dpr, palette);
        PushVoiceSynapse(frame, time, thinkMix,
                         width, height, state.dpr, palette);

        // Caller-built true-3D content (KHSE): meshes, effect ribbons,
        // particles and the document backdrop. Meshes and ribbons join the
        // same depth prepass and receive their structural edges from the
        // wireframe pass below; particles are converted to the existing
        // textured point-sprite batch after that pass.
        if (state.extra3d != nullptr)
        {
            frame3d.meshes.insert(frame3d.meshes.end(),
                                  state.extra3d->meshes.begin(),
                                  state.extra3d->meshes.end());
            if (!state.extra3d->lines.vertices.empty())
            {
                frame3d.lines.camera = state.extra3d->lines.camera;
                frame3d.lines.vertices.insert(
                    frame3d.lines.vertices.end(),
                    state.extra3d->lines.vertices.begin(),
                    state.extra3d->lines.vertices.end());
            }
            frame3d.particles.insert(frame3d.particles.end(),
                                     state.extra3d->particles.begin(),
                                     state.extra3d->particles.end());
            if (state.extra3d->backdrop.enabled)
            {
                frame3d.backdrop = state.extra3d->backdrop;
            }
            frame3d.wireframe = frame3d.wireframe || state.extra3d->wireframe;
            // The blending contract and the key light are part of the KHSE
            // frame, not of the host frame: dropping them here silently ran
            // every mixed-surface scene down the additive wireframe path.
            frame3d.surfaceBlend = state.extra3d->surfaceBlend;
            frame3d.keyLight = state.extra3d->keyLight;
            frame3d.keyLightColor = state.extra3d->keyLightColor;
            frame3d.keyLightIntensity = state.extra3d->keyLightIntensity;
        }

        // KHSE annotations: the layout module already decided where every
        // label sits, which labels are hidden, and how each leader is routed.
        // Leaders go into the HUD line batch (text is drawn last, so the
        // strokes stay under the glyphs).
        if (state.khseText != nullptr)
        {
            for (const detail::KhseAnnotationLeader& leader :
                 state.khseText->leaders)
            {
                PushLine(frame.lines, leader.from, leader.to, leader.color,
                         leader.width);
            }
            for (const TextRun& run : state.khseText->runs)
            {
                PushText(frame, textAtlas, run);
            }
        }
        // Live reply text is last: it stays legible over a scene, and a
        // partial sentence is better than a silent screen while TTS or the
        // artifact catches up.
        if (state.replyText != nullptr)
        {
            PushText(frame, textAtlas, *state.replyText);
        }

        // KHSE wireframe: derive the structural edges from every mesh instance
        // once all layers have submitted geometry. The meshes themselves stay
        // in the list as depth-only occluders, which is what removes hidden
        // edges when the colour pass skips surface fills.
        BuildWireframePass3D(frame3d, width, height, state.dpr);

        // Effect particles reuse the star-sprite batch, so they sample the
        // same atlas and fade against the true-3D depth buffer.
        for (const ParticleSprite3D& particle : frame3d.particles)
        {
            PushStarSprite(frame.starSprites, particle.position,
                           particle.color, particle.sizePx, particle.cell,
                           particle.viewDepth);
        }

        // --- Scene pass into the HDR target ---
        postProcess->BeginScene();
        Renderer::Clear(0.0f, 0.0f, 0.0f, 1.0f);

        GLCall(glDisable(GL_DEPTH_TEST));
        GLCall(glDisable(GL_BLEND));

        if (frame3d.backdrop.enabled)
        {
            // The document owns the field: gradient, glow, stars and nebula.
            const Backdrop3D& backdrop = frame3d.backdrop;
            backdropShader->Bind();
            backdropShader->SetUniform("uResolution",
                                       glm::vec2(static_cast<float>(width),
                                                 static_cast<float>(height)));
            backdropShader->SetUniform("uTime", time);
            backdropShader->SetUniform("uTopColor", backdrop.topColor);
            backdropShader->SetUniform("uBottomColor", backdrop.bottomColor);
            backdropShader->SetUniform("uGlowColor", backdrop.glowColor);
            backdropShader->SetUniform(
                "uGlowCenter",
                glm::vec2(backdrop.glowCenter.x * static_cast<float>(width),
                          backdrop.glowCenter.y * static_cast<float>(height)));
            backdropShader->SetUniform(
                "uGlowRadius",
                backdrop.glowSize * static_cast<float>(std::max(width, height)));
            backdropShader->SetUniform("uGlowStrength", backdrop.glowStrength);
            backdropShader->SetUniform("uStars", backdrop.stars);
            backdropShader->SetUniform("uNebula", backdrop.nebula);
            backdropShader->SetUniform("uVignette", backdrop.vignette);
            int modeIndex = 1;
            if (backdrop.mode == "solid") { modeIndex = 0; }
            else if (backdrop.mode == "starfield") { modeIndex = 2; }
            else if (backdrop.mode == "nebula") { modeIndex = 3; }
            else if (backdrop.mode == "atmosphere") { modeIndex = 4; }
            else if (backdrop.mode == "grid") { modeIndex = 5; }
            else if (backdrop.mode == "noise") { modeIndex = 6; }
            else if (backdrop.mode == "minimal") { modeIndex = 7; }
            backdropShader->SetUniform("uMode", modeIndex);
            backdropShader->SetUniform("uParallax", backdrop.parallax);
            backdropShader->SetUniform("uGrid", backdrop.grid);
            backdropShader->SetUniform("uHaze", backdrop.haze);
            screenArray.Bind();
            GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
            screenArray.Unbind();
            backdropShader->Unbind();
        }
        else
        {
            backgroundShader->Bind();
            backgroundShader->SetUniform(
                "uResolution",
                glm::vec2(static_cast<float>(width),
                          static_cast<float>(height)));
            // The background haze travels with the orb: as it docks, the hot
            // spot moves from the centre out to the Focus scene instead of
            // staying behind at a place nothing occupies any more.
            const glm::vec2 hazeCenter = center;
            const float hazeRadius =
                static_cast<float>(std::max(width, height)) * 0.68f;
            backgroundShader->SetUniform("uCenter", hazeCenter);
            backgroundShader->SetUniform("uHazeRadius", hazeRadius);
            backgroundShader->SetUniform(
                "uBlackout", state.blackBackdrop ? 1.0f : 0.0f);
            screenArray.Bind();
            GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
            screenArray.Unbind();
            backgroundShader->Unbind();
        }

        // True 3D sits between the backdrop and the 2D canvas, but it renders
        // into its own HDR target so its depth can be sampled. The DOF pass
        // then adds the blurred result into the main scene. An empty 3D frame
        // skips this entire branch, byte for byte the old 2D path.
        if (!frame3d.Empty())
        {
            scene3dTarget->Bind();
            GLCall(glViewport(0, 0, width, height));
            GLCall(glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE));
            GLCall(glDepthMask(GL_TRUE));
            GLCall(glClearColor(0.0f, 0.0f, 0.0f, 0.0f));
            GLCall(glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));

            DrawMeshChannel(frame3d, time);

            // Back to the scene target for the additive composite. The 2D
            // canvas is drawn afterwards and never sees the 3D depth buffer.
            postProcess->BeginScene();
            CompositeDof(frame3d);
        }

        // The 3D channel leaves depth test enabled on the shared context. The
        // 2D canvas is a pure overlay: if the test leaks into these draws, the
        // scene3d depth buffer cuts the ribbons into shards along the mesh
        // silhouettes. Reset it here, before any 2D batch.
        GLCall(glDisable(GL_DEPTH_TEST));
        GLCall(glEnable(GL_BLEND));
        GLCall(glBlendFunc(GL_SRC_ALPHA, GL_ONE));
        GLCall(glEnable(GL_PROGRAM_POINT_SIZE));

        const glm::vec2 resolution(static_cast<float>(width),
                                   static_cast<float>(height));

        // The true-3D depth lives on unit 1 so the particle atlas can keep
        // unit 0. Frames without 3D content disable the shader branch and
        // never sample it.
        const bool softParticles = !frame3d.Empty();
        GLCall(glActiveTexture(GL_TEXTURE1));
        GLCall(glBindTexture(GL_TEXTURE_2D,
                             scene3dTarget->GetDepthAttachmentID()));
        GLCall(glActiveTexture(GL_TEXTURE0));

        if (!frame.sprites.empty())
        {
            spriteBuffer.SetData(frame.sprites.data(),
                                 frame.sprites.size() * sizeof(UiVertex),
                                 GL_DYNAMIC_DRAW);
            spriteShader->Bind();
            ApplySoftParticles(*spriteShader, frame3d, softParticles,
                               resolution);
            Renderer::DrawArrays(spriteArray, *spriteShader, GL_POINTS,
                                 static_cast<GLsizei>(frame.sprites.size()));
        }

        if (!frame.lines.empty())
        {
            lineBuffer.SetData(frame.lines.data(),
                               frame.lines.size() * sizeof(UiVertex),
                               GL_DYNAMIC_DRAW);
            lineShader->Bind();
            ApplySoftParticles(*lineShader, frame3d, softParticles,
                               resolution);
            Renderer::DrawArrays(lineArray, *lineShader, GL_TRIANGLES,
                                 static_cast<GLsizei>(frame.lines.size()));
        }

        if (!frame.softLines.empty())
        {
            softLineBuffer.SetData(frame.softLines.data(),
                                   frame.softLines.size() * sizeof(UiVertex),
                                   GL_DYNAMIC_DRAW);
            softLineShader->Bind();
            ApplySoftParticles(*softLineShader, frame3d, softParticles,
                               resolution);
            Renderer::DrawArrays(softLineArray, *softLineShader, GL_TRIANGLES,
                                 static_cast<GLsizei>(frame.softLines.size()));
        }

        if (!frame.glows.empty())
        {
            glowBuffer.SetData(frame.glows.data(),
                               frame.glows.size() * sizeof(UiVertex),
                               GL_DYNAMIC_DRAW);
            glowShader->Bind();
            ApplySoftParticles(*glowShader, frame3d, softParticles,
                               resolution);
            Renderer::DrawArrays(glowArray, *glowShader, GL_TRIANGLES,
                                 static_cast<GLsizei>(frame.glows.size()));
        }

        // Textured star flares and glows from the particle atlas. Additive like
        // every other layer and drawn after the smooth glows so the sprite
        // edges stay crisp. Without the atlas the same points draw through the
        // procedural round sprite shader, so geometry is never lost.
        if (!frame.starSprites.empty())
        {
            starBuffer.SetData(frame.starSprites.data(),
                               frame.starSprites.size() * sizeof(UiVertex),
                               GL_DYNAMIC_DRAW);
            if (starAtlas)
            {
                starShader->Bind();
                ApplySoftParticles(*starShader, frame3d, softParticles,
                                   resolution);
                starShader->SetUniform("uAtlas", 0);
                starAtlas->Bind(0);
                Renderer::DrawArrays(
                    starArray, *starShader, GL_POINTS,
                    static_cast<GLsizei>(frame.starSprites.size()));
            }
            else
            {
                spriteShader->Bind();
                ApplySoftParticles(*spriteShader, frame3d, softParticles,
                                   resolution);
                Renderer::DrawArrays(
                    starArray, *spriteShader, GL_POINTS,
                    static_cast<GLsizei>(frame.starSprites.size()));
            }
        }

        // Text last: it must sit above the HUD lines and glows but still go
        // through the HDR scene target so bloom picks up its glow.
        if (!frame.texts.empty() && textAtlas.Valid())
        {
            textBuffer.SetData(frame.texts.data(),
                               frame.texts.size() * sizeof(TextVertex),
                               GL_DYNAMIC_DRAW);
            textShader->Bind();
            textShader->SetUniform("uResolution", resolution);
            textShader->SetUniform("uAtlas", 0);
            textAtlas.GetTexture()->Bind(0);
            Renderer::DrawArrays(textArray, *textShader, GL_TRIANGLES,
                                 static_cast<GLsizei>(frame.texts.size()));
        }

        postProcess->EndScene();

        // --- Bloom on the HDR scene ---
        const unsigned int finalTexture = postProcess->Render();
        unsigned int bloomTexture = 0;

        {
            const unsigned int bloomWidth = bloomBright->GetWidth();
            const unsigned int bloomHeight = bloomBright->GetHeight();

            GLCall(glDisable(GL_BLEND));
            GLCall(glDisable(GL_DEPTH_TEST));

            bloomBright->Bind();
            GLCall(glViewport(0, 0,
                              static_cast<GLsizei>(bloomWidth),
                              static_cast<GLsizei>(bloomHeight)));
            brightShader->Bind();
            brightShader->SetUniform("u_ScreenTexture", 0);
            brightShader->SetUniform("u_Threshold", 0.60f);
            GLCall(glActiveTexture(GL_TEXTURE0));
            GLCall(glBindTexture(GL_TEXTURE_2D, finalTexture));

            screenArray.Bind();
            GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
            screenArray.Unbind();
            brightShader->Unbind();

            for (int pass = 0; pass < 2; ++pass)
            {
                bloomBlurA->Bind();
                GLCall(glViewport(0, 0,
                                  static_cast<GLsizei>(bloomWidth),
                                  static_cast<GLsizei>(bloomHeight)));
                blurShader->Bind();
                blurShader->SetUniform("u_ScreenTexture", 0);
                blurShader->SetUniform("u_Horizontal", 1);
                GLCall(glActiveTexture(GL_TEXTURE0));
                GLCall(glBindTexture(GL_TEXTURE_2D,
                                     pass == 0
                                         ? bloomBright->GetColorAttachmentID()
                                         : bloomBlurB->GetColorAttachmentID()));

                screenArray.Bind();
                GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
                screenArray.Unbind();
                blurShader->Unbind();

                bloomBlurB->Bind();
                GLCall(glViewport(0, 0,
                                  static_cast<GLsizei>(bloomWidth),
                                  static_cast<GLsizei>(bloomHeight)));
                blurShader->Bind();
                blurShader->SetUniform("u_ScreenTexture", 0);
                blurShader->SetUniform("u_Horizontal", 0);
                GLCall(glActiveTexture(GL_TEXTURE0));
                GLCall(glBindTexture(GL_TEXTURE_2D,
                                     bloomBlurA->GetColorAttachmentID()));

                screenArray.Bind();
                GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
                screenArray.Unbind();
                blurShader->Unbind();
            }

            bloomTexture = bloomBlurB->GetColorAttachmentID();
        }

        // --- Final tone-mapped output with vignette ---
        Framebuffer::Unbind();
        GLCall(glViewport(0, 0, width, height));
        GLCall(glDisable(GL_DEPTH_TEST));
        GLCall(glDisable(GL_BLEND));

        outputShader->Bind();
        outputShader->SetUniform("u_ScreenTexture", 0);
        outputShader->SetUniform("u_BloomTexture", 1);
        outputShader->SetUniform("u_UseBloom", 1);
        outputShader->SetUniform(
            "u_BloomStrength",
            std::clamp(frame3d.post.bloomStrength, 0.0f, 2.0f));
        outputShader->SetUniform("uResolution", resolution);
        outputShader->SetUniform("uCenter", center);
        outputShader->SetUniform("uVignetteInner", radius * 0.45f);
        outputShader->SetUniform(
            "uVignetteOuter",
            static_cast<float>(std::max(width, height)) * 0.72f);

        GLCall(glActiveTexture(GL_TEXTURE0));
        GLCall(glBindTexture(GL_TEXTURE_2D, finalTexture));
        GLCall(glActiveTexture(GL_TEXTURE1));
        GLCall(glBindTexture(GL_TEXTURE_2D, bloomTexture));

        screenArray.Bind();
        GLCall(glDrawArrays(GL_TRIANGLES, 0, 6));
        screenArray.Unbind();
        outputShader->Unbind();
    }

    void SaveScreenshot(const std::string& path) const
    {
        std::vector<unsigned char> pixels(
            static_cast<std::size_t>(width)
            * static_cast<std::size_t>(height) * 3u);
        GLCall(glPixelStorei(GL_PACK_ALIGNMENT, 1));
        GLCall(glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE,
                            pixels.data()));
        SaveBmp(path, width, height, pixels);
        LOG_INFO("Saved " << path);
    }

    // Final composite -> top-down RGB8 with its longest edge capped at
    // maxEdge. One readback and one pass: the flip and the box average happen
    // together so thin rules and glyph stems survive the reduction.
    std::vector<unsigned char> ReadFrameDownsampled(int maxEdge, int& outWidth,
                                                    int& outHeight) const
    {
        outWidth = width;
        outHeight = height;
        if (width <= 0 || height <= 0)
        {
            return {};
        }
        std::vector<unsigned char> pixels(
            static_cast<std::size_t>(width)
            * static_cast<std::size_t>(height) * 3u);
        GLCall(glPixelStorei(GL_PACK_ALIGNMENT, 1));
        GLCall(glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE,
                            pixels.data()));

        const int longest = std::max(width, height);
        if (maxEdge > 0 && longest > maxEdge)
        {
            const double scale = static_cast<double>(maxEdge) / longest;
            outWidth = std::max(1, static_cast<int>(
                                       std::lround(width * scale)));
            outHeight = std::max(1, static_cast<int>(
                                        std::lround(height * scale)));
        }

        std::vector<unsigned char> image(
            static_cast<std::size_t>(outWidth)
            * static_cast<std::size_t>(outHeight) * 3u);
        for (int y = 0; y < outHeight; ++y)
        {
            const int sy0 = static_cast<int>(
                static_cast<long long>(y) * height / outHeight);
            const int sy1 = std::max(
                sy0 + 1, static_cast<int>(static_cast<long long>(y + 1)
                                          * height / outHeight));
            for (int x = 0; x < outWidth; ++x)
            {
                const int sx0 = static_cast<int>(
                    static_cast<long long>(x) * width / outWidth);
                const int sx1 = std::max(
                    sx0 + 1, static_cast<int>(static_cast<long long>(x + 1)
                                              * width / outWidth));
                unsigned long long sumR = 0;
                unsigned long long sumG = 0;
                unsigned long long sumB = 0;
                unsigned long long count = 0;
                for (int sy = sy0; sy < sy1; ++sy)
                {
                    const unsigned char* row =
                        pixels.data()
                        + static_cast<std::size_t>(height - 1 - sy)
                              * static_cast<std::size_t>(width) * 3u;
                    for (int sx = sx0; sx < sx1; ++sx)
                    {
                        sumR += row[sx * 3 + 0];
                        sumG += row[sx * 3 + 1];
                        sumB += row[sx * 3 + 2];
                        ++count;
                    }
                }
                unsigned char* dst =
                    image.data()
                    + (static_cast<std::size_t>(y) * outWidth
                       + static_cast<std::size_t>(x))
                          * 3u;
                dst[0] = static_cast<unsigned char>(sumR / count);
                dst[1] = static_cast<unsigned char>(sumG / count);
                dst[2] = static_cast<unsigned char>(sumB / count);
            }
        }
        return image;
    }

    bool SaveFrameJpeg(const std::string& path, int maxEdge,
                       int quality) const
    {
        if (path.empty())
        {
            return false;
        }
        int outWidth = 0;
        int outHeight = 0;
        const std::vector<unsigned char> image =
            ReadFrameDownsampled(maxEdge, outWidth, outHeight);
        if (image.empty())
        {
            return false;
        }
        const int clampedQuality = std::clamp(quality, 1, 100);
        return stbi_write_jpg(path.c_str(), outWidth, outHeight, 3,
                              image.data(), clampedQuality) != 0;
    }

    bool SaveFramePng(const std::string& path, int maxEdge) const
    {
        if (path.empty())
        {
            return false;
        }
        int outWidth = 0;
        int outHeight = 0;
        const std::vector<unsigned char> image =
            ReadFrameDownsampled(maxEdge, outWidth, outHeight);
        if (image.empty())
        {
            return false;
        }
        return stbi_write_png(path.c_str(), outWidth, outHeight, 3,
                              image.data(), outWidth * 3) != 0;
    }
};

HologramRenderer::HologramRenderer(int width, int height,
                                   const std::string& fontPack)
    : m_Impl(std::make_unique<Impl>(width, height, fontPack))
{
}

HologramRenderer::~HologramRenderer() = default;

void HologramRenderer::Resize(int width, int height)
{
    m_Impl->Resize(width, height);
}

void HologramRenderer::Render(const HologramFrame& frame)
{
    m_Impl->Render(frame);
}

void HologramRenderer::SaveScreenshot(const std::string& path) const
{
    m_Impl->SaveScreenshot(path);
}

bool HologramRenderer::SaveFrameJpeg(const std::string& path, int maxEdge,
                                     int quality) const
{
    return m_Impl->SaveFrameJpeg(path, maxEdge, quality);
}

bool HologramRenderer::SaveFramePng(const std::string& path, int maxEdge) const
{
    return m_Impl->SaveFramePng(path, maxEdge);
}

} // namespace klina::hologram
