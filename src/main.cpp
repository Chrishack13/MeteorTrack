#include <windows.h>
#include <dwmapi.h>
#include <tchar.h>
#include <GL/gl.h>

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

#include "imgui/imgui.h"
#include "imgui/implot/implot.h"
#include "imgui/imgui_image.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_opengl3.h"

#include "core/backend.h"
#include "core/style.h"
#include "resources.h"

#include "app_config.h"
#include "gpredict_tracker.h"
#include "meteor_receiver.h"
#include "ui_dashboard.h"

#include <cstdio>
#include <filesystem>
#include <string>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace
{
    struct WGLWindowData
    {
        HDC hDC = nullptr;
    };

    HGLRC g_hRC = nullptr;
    WGLWindowData g_mainWindow{};
    int g_width = 1600;
    int g_height = 940;
    bool g_minimized = false;

    // IMPORTANT: Enable PROCESS-WIDE DPI awareness (not just thread-local!)
    // so both Win32 mouse/client coordinates AND the GPU OpenGL WGL swapchain
    // agree 100% on physical framebuffer pixels (zero clipping, zero click offset!).
    void enableProcessDpiAwareness()
    {
        HMODULE user32 = ::LoadLibraryA("user32.dll");
        if (user32)
        {
            using SetProcDpiCtxFn = BOOL(WINAPI *)(DPI_AWARENESS_CONTEXT);
            auto fn = reinterpret_cast<SetProcDpiCtxFn>(::GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
            if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
                return;
        }
        HMODULE shcore = ::LoadLibraryA("shcore.dll");
        if (shcore)
        {
            using SetProcDpiFn = HRESULT(WINAPI *)(int);
            auto fn = reinterpret_cast<SetProcDpiFn>(::GetProcAddress(shcore, "SetProcessDpiAwareness"));
            if (fn && SUCCEEDED(fn(2))) // PROCESS_PER_MONITOR_DPI_AWARE
                return;
        }
        ::SetProcessDPIAware();
    }

    bool enableWglVsync(int interval)
    {
        using wglSwapIntervalEXT_t = BOOL(WINAPI *)(int);
        auto fn = reinterpret_cast<wglSwapIntervalEXT_t>(wglGetProcAddress("wglSwapIntervalEXT"));
        if (fn)
            return fn(interval) != FALSE;
        return false;
    }

    bool createDeviceWGL(HWND hWnd, WGLWindowData *data)
    {
        HDC hDc = ::GetDC(hWnd);
        PIXELFORMATDESCRIPTOR pfd = {};
        pfd.nSize = sizeof(pfd);
        pfd.nVersion = 1;
        pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA;
        pfd.cColorBits = 32;

        const int pf = ::ChoosePixelFormat(hDc, &pfd);
        if (pf == 0)
            return false;
        if (::SetPixelFormat(hDc, pf, &pfd) == FALSE)
            return false;
        ::ReleaseDC(hWnd, hDc);

        data->hDC = ::GetDC(hWnd);
        if (!g_hRC)
            g_hRC = wglCreateContext(data->hDC);
        return g_hRC != nullptr;
    }

    void cleanupDeviceWGL(HWND hWnd, WGLWindowData *data)
    {
        wglMakeCurrent(nullptr, nullptr);
        ::ReleaseDC(hWnd, data->hDC);
    }

    LRESULT WINAPI wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
            return true;

        switch (msg)
        {
        case WM_SIZE:
            g_minimized = (wParam == SIZE_MINIMIZED);
            if (!g_minimized)
            {
                g_width = LOWORD(lParam);
                g_height = HIWORD(lParam);
            }
            return 0;
        case WM_SYSCOMMAND:
            if ((wParam & 0xfff0) == SC_KEYMENU)
                return 0;
            break;
        case WM_DESTROY:
            ::PostQuitMessage(0);
            return 0;
        }
        return ::DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    void bindSatDumpOpenGLCallbacks()
    {
        GLint max_tex = 4096;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &max_tex);
        maxTextureSize = static_cast<size_t>(max_tex);

        makeImageTexture = []() -> unsigned int {
            GLuint tex = 0;
            glGenTextures(1, &tex);
            return static_cast<unsigned int>(tex);
        };

        updateImageTexture = [](unsigned int tex_id, uint32_t *buffer, int width, int height) {
            if (!tex_id || !buffer || width <= 0 || height <= 0)
                return;
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex_id));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, buffer);
            glBindTexture(GL_TEXTURE_2D, 0);
        };

        updateMMImageTexture = [](unsigned int tex_id, uint32_t *buffer, int width, int height) {
            if (!tex_id || !buffer || width <= 0 || height <= 0)
                return;
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(tex_id));
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, buffer);
            glBindTexture(GL_TEXTURE_2D, 0);
        };

        deleteImageTexture = [](unsigned int tex_id) {
            if (tex_id)
            {
                GLuint t = static_cast<GLuint>(tex_id);
                glDeleteTextures(1, &t);
            }
        };
    }

    void applyAerospaceDarkTheme(float dpi_scale)
    {
        style::setStyle();
        ImGuiStyle &s = ImGui::GetStyle();
        s.WindowRounding = 4.0f;
        s.ChildRounding = 5.0f;
        s.FrameRounding = 4.0f;
        s.GrabRounding = 4.0f;
        s.ScrollbarSize = 13.0f * dpi_scale;
        s.FramePadding = ImVec2(6.0f * dpi_scale, 3.5f * dpi_scale);
        s.ItemSpacing = ImVec2(6.0f * dpi_scale, 4.5f * dpi_scale);

        ImVec4 *c = s.Colors;
        c[ImGuiCol_WindowBg]        = ImVec4(0.05f, 0.07f, 0.10f, 1.00f);
        c[ImGuiCol_ChildBg]         = ImVec4(0.07f, 0.09f, 0.13f, 1.00f);
        c[ImGuiCol_PopupBg]         = ImVec4(0.08f, 0.11f, 0.16f, 0.98f);
        c[ImGuiCol_Border]          = ImVec4(0.18f, 0.27f, 0.38f, 0.70f);
        c[ImGuiCol_FrameBg]         = ImVec4(0.11f, 0.15f, 0.22f, 1.00f);
        c[ImGuiCol_FrameBgHovered]  = ImVec4(0.16f, 0.23f, 0.33f, 1.00f);
        c[ImGuiCol_FrameBgActive]   = ImVec4(0.20f, 0.30f, 0.44f, 1.00f);
        c[ImGuiCol_Button]          = ImVec4(0.14f, 0.24f, 0.36f, 1.00f);
        c[ImGuiCol_ButtonHovered]   = ImVec4(0.20f, 0.35f, 0.52f, 1.00f);
        c[ImGuiCol_ButtonActive]    = ImVec4(0.12f, 0.45f, 0.65f, 1.00f);
        c[ImGuiCol_Header]          = ImVec4(0.14f, 0.28f, 0.42f, 0.85f);
        c[ImGuiCol_HeaderHovered]   = ImVec4(0.20f, 0.38f, 0.56f, 0.90f);
        c[ImGuiCol_SliderGrab]      = ImVec4(0.25f, 0.72f, 0.95f, 1.00f);
        c[ImGuiCol_CheckMark]       = ImVec4(0.30f, 0.90f, 0.60f, 1.00f);
        c[ImGuiCol_TableHeaderBg]   = ImVec4(0.10f, 0.15f, 0.22f, 1.00f);
    }
}

int main(int argc, char **argv)
{
    bool smoke_test_mode = false;
    for (int i = 1; i < argc; ++i)
    {
        if (std::string(argv[i]) == "--smoke-test")
            smoke_test_mode = true;
    }

    // MUST be called first, before creating windows or initializing OpenGL!
    enableProcessDpiAwareness();

    std::string satdump_bin = std::string(SATDUMP_SDK_ROOT) + "/bin";
    SetDllDirectoryA(satdump_bin.c_str());

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandle(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"MeteorTrackWindowClass";
    ::RegisterClassExW(&wc);

    HWND hwnd = ::CreateWindowW(
        wc.lpszClassName,
        L"MeteorTrack - Unified Meteor Satellite Ground Station (SatDump DSP + Gpredict SGP4)",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, g_width, g_height,
        nullptr, nullptr, wc.hInstance, nullptr);

    if (!hwnd || !createDeviceWGL(hwnd, &g_mainWindow))
    {
        cleanupDeviceWGL(hwnd, &g_mainWindow);
        ::DestroyWindow(hwnd);
        ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    BOOL use_dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &use_dark, sizeof(use_dark));

    wglMakeCurrent(g_mainWindow.hDC, g_hRC);
    bool vsync_ok = enableWglVsync(1);

    if (!smoke_test_mode)
    {
        ::ShowWindow(hwnd, SW_SHOWMAXIMIZED);
        ::UpdateWindow(hwnd);
    }

    RECT init_rect{};
    if (::GetClientRect(hwnd, &init_rect))
    {
        g_width = init_rect.right - init_rect.left;
        g_height = init_rect.bottom - init_rect.top;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();

    ImGuiIO &io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;

    ImGui_ImplWin32_InitForOpenGL(hwnd);
    ImGui_ImplOpenGL3_Init("#version 130");

    bindSatDumpOpenGLCallbacks();
    backend::rebuildFonts = []() {
        ImGui_ImplOpenGL3_DestroyFontsTexture();
        ImGui_ImplOpenGL3_CreateFontsTexture();
    };

    float dpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd);
    if (dpi < 1.0f || dpi > 2.5f) dpi = 1.0f;
    // Keep font crisp and compact on 1080p @ 125%-150% displays so all 3 columns fit comfortably
    float effective_scale = std::min(dpi, 1.15f);
    backend::device_scale = effective_scale;
    ui_scale = effective_scale;

    meteortrack::AppConfig cfg;
    cfg.load();

    meteortrack::MeteorReceiver receiver;
    if (!receiver.initialize(cfg.satdump_root, false))
    {
        if (!smoke_test_mode)
            MessageBoxA(hwnd, "Failed to initialize SatDump core engine. Ensure SatDump is installed at C:\\Program Files\\SatDump.", "MeteorTrack Error", MB_ICONERROR);
        return 2;
    }

    try
    {
        style::setFonts(effective_scale);
        applyAerospaceDarkTheme(effective_scale);
        backend::rebuildFonts();
    }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "Theme/Font init warning: %s\n", e.what());
    }

    meteortrack::GpredictTracker tracker;
    meteortrack::MissionDashboard dashboard(cfg, tracker, receiver);
    dashboard.initResources();

    if (smoke_test_mode)
    {
        const char *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
        std::fprintf(stderr, "[smoke] GL_RENDERER=%s | vsync=%d | dpi=%.2f (eff=%.2f) | client=%dx%d\n",
                     renderer ? renderer : "null", vsync_ok ? 1 : 0, dpi, effective_scale, g_width, g_height);
    }

    bool done = false;
    int frame_count = 0;
    while (!done)
    {
        MSG msg;
        while (::PeekMessage(&msg, nullptr, 0U, 0U, PM_REMOVE))
        {
            ::TranslateMessage(&msg);
            ::DispatchMessage(&msg);
            if (msg.message == WM_QUIT)
                done = true;
        }
        if (done)
            break;

        if (g_minimized)
        {
            Sleep(50);
            continue;
        }

        // Always read exact live client rect (1:1 match with WGL framebuffer & mouse coords!)
        RECT cr{};
        if (::GetClientRect(hwnd, &cr))
        {
            int cw = cr.right - cr.left;
            int ch = cr.bottom - cr.top;
            if (cw > 0 && ch > 0)
            {
                g_width = cw;
                g_height = ch;
            }
        }

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplWin32_NewFrame();
        // Guarantee 1:1 physical pixel correspondence between OpenGL viewport and Win32 mouse
        io.DisplaySize = ImVec2(static_cast<float>(g_width), static_cast<float>(g_height));
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        ImGui::NewFrame();

        dashboard.renderFrame(io.DisplaySize.x, io.DisplaySize.y);

        ImGui::Render();
        glViewport(0, 0, g_width, g_height);
        glClearColor(0.04f, 0.06f, 0.09f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

        ::SwapBuffers(g_mainWindow.hDC);

        if (smoke_test_mode && ++frame_count >= 10)
            done = true;

        if (!vsync_ok)
            Sleep(16);
    }

    cfg.save();

    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImPlot::DestroyContext();
    ImGui::DestroyContext();

    cleanupDeviceWGL(hwnd, &g_mainWindow);
    wglDeleteContext(g_hRC);
    ::DestroyWindow(hwnd);
    ::UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}
