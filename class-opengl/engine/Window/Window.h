#pragma once

#include <functional>
#include <string>

struct GLFWwindow;

// RAII wrapper around a GLFW window and its OpenGL 3.3 core context.
class Window
{
public:
    // msaaSamples <= 0 disables multisampling. visible=false creates the
    // context and its framebuffer without ever showing a window, for headless
    // renders: an offscreen tool must not flash a window over the desktop.
    Window(int width, int height, const std::string& title, bool vsync = true,
           int msaaSamples = 4, bool visible = true, bool fullscreen = false,
           int monitorIndex = -1, const std::string& monitorName = "");
    ~Window();

    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    Window(Window&& other) noexcept;
    Window& operator=(Window&& other) noexcept;

    bool ShouldClose() const;
    void SetShouldClose(bool shouldClose = true);
    void SwapBuffers();
    void PollEvents();

    // Seconds since GLFW was initialised.
    double GetTime() const;
    // Display scale factor (2.0 on Retina); use it for pixel-sized HUD art.
    float GetContentScale() const;
    void SetCursorVisible(bool visible);
    // Pointer capture for free-look cameras. Captured hides the pointer and
    // keeps reporting relative motion even past the window edge. Releasing
    // restores the visibility chosen with SetCursorVisible.
    void SetCursorCaptured(bool captured);
    bool IsCursorCaptured() const { return m_CursorCaptured; }
    // Raw (unaccelerated) motion while captured; ignored by platforms that do
    // not support it.
    void SetRawMouseMotion(bool enabled);
    bool IsFocused() const;
    void GetCursorPos(double& xPos, double& yPos) const;
    // Changes the title shown in the OS window chrome.
    void SetTitle(const std::string& title);

    using FramebufferSizeCallback = std::function<void(int width, int height)>;
    using KeyCallback = std::function<void(int key, int scancode, int action, int mods)>;
    using CursorPosCallback = std::function<void(double xPos, double yPos)>;
    using ScrollCallback = std::function<void(double xOffset, double yOffset)>;
    using MouseButtonCallback =
        std::function<void(int button, int action, int mods)>;
    using FocusCallback = std::function<void(bool focused)>;

    void SetFramebufferSizeCallback(FramebufferSizeCallback callback);
    void SetKeyCallback(KeyCallback callback);
    void SetCursorPosCallback(CursorPosCallback callback);
    void SetScrollCallback(ScrollCallback callback);
    void SetMouseButtonCallback(MouseButtonCallback callback);
    void SetFocusCallback(FocusCallback callback);

    int GetWidth() const { return m_Width; }
    int GetHeight() const { return m_Height; }
    int GetMSAASamples() const { return m_MSAASamples; }
    GLFWwindow* GetNativeHandle() const { return m_Window; }

private:
    static void FramebufferSizeCallbackBridge(GLFWwindow* window, int width, int height);
    static void KeyCallbackBridge(GLFWwindow* window, int key, int scancode, int action, int mods);
    static void CursorPosCallbackBridge(GLFWwindow* window, double xPos, double yPos);
    static void ScrollCallbackBridge(GLFWwindow* window, double xOffset, double yOffset);
    static void MouseButtonCallbackBridge(GLFWwindow* window, int button,
                                          int action, int mods);
    static void FocusCallbackBridge(GLFWwindow* window, int focused);

    void Destroy();

    GLFWwindow* m_Window = nullptr;
    int m_Width = 0;
    int m_Height = 0;
    int m_MSAASamples = 0;
    bool m_CursorVisible = true;
    bool m_CursorCaptured = false;

    FramebufferSizeCallback m_FramebufferSizeCallback;
    KeyCallback m_KeyCallback;
    CursorPosCallback m_CursorPosCallback;
    ScrollCallback m_ScrollCallback;
    MouseButtonCallback m_MouseButtonCallback;
    FocusCallback m_FocusCallback;
};
