#pragma once

// RAII wrapper around an off-screen render target: a color texture attachment
// plus a depth buffer.
//
// Color formats:
//   hdr=false, sRGBColorSpace=false -> GL_RGB8     (default, legacy behavior)
//   hdr=false, sRGBColorSpace=true  -> GL_SRGB8    (GPU encodes linear -> sRGB
//                                                   when the framebuffer is
//                                                   written; sampling decodes)
//   hdr=true                        -> GL_RGBA16F  (linear, values above 1.0
//                                                   are preserved)
//
// Depth formats:
//   depthTexture=false -> GL_DEPTH24_STENCIL8 renderbuffer (legacy behavior)
//   depthTexture=true  -> GL_DEPTH_COMPONENT24 texture, sampleable as a plain
//                         sampler2D. Stencil is dropped: the renderer does not
//                         use stencil, and GL 3.3 core guarantees depth-only
//                         texture attachments.
class Framebuffer
{
public:
    // width/height are the attachment resolution. The color texture and the
    // depth attachment are created by Invalidate().
    Framebuffer(unsigned int width, unsigned int height,
                bool hdr = false,
                bool sRGBColorSpace = false,
                bool depthTexture = false);
    ~Framebuffer();

    Framebuffer(const Framebuffer&) = delete;
    Framebuffer& operator=(const Framebuffer&) = delete;

    Framebuffer(Framebuffer&& other) noexcept;
    Framebuffer& operator=(Framebuffer&& other) noexcept;

    void Bind() const;
    static void Unbind();
    void Resize(unsigned int width, unsigned int height);

    unsigned int GetColorAttachmentID() const;
    // Texture name when the framebuffer was created with depthTexture=true,
    // 0 otherwise. Bind it on a texture unit to sample the window-space depth.
    unsigned int GetDepthAttachmentID() const;
    unsigned int GetWidth() const;
    unsigned int GetHeight() const;
    bool IsHDR() const { return m_IsHDR; }
    bool HasDepthTexture() const { return m_DepthIsTexture; }

private:
    void Invalidate();
    void ReleaseAttachments();

    unsigned int m_RendererID = 0;
    unsigned int m_ColorAttachment = 0;
    unsigned int m_DepthAttachment = 0;
    unsigned int m_Width = 0;
    unsigned int m_Height = 0;
    bool m_IsHDR = false;
    // Only meaningful when m_IsHDR is false.
    bool m_IsSRGB = false;
    bool m_DepthIsTexture = false;
};
