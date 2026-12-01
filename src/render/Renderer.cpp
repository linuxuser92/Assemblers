#include "Renderer.h"
#include "config/Config.h"
#include "Game.h"
#include "menu/Menu.h"

#include <imgui_impl_dx12.h>

#include <algorithm>
#include <cmath>

Renderer g_renderer;

namespace
{
    constexpr float kBaseFontSize = 16.0f;
    constexpr float kHeaderFontSize = 20.0f;

    // The theme is captured unscaled so DPI/user-scale changes can be re-applied
    // without compounding ScaleAllSizes() on every frame.
    ImGuiStyle g_baseStyle;
    bool g_styleInitialized = false;
    float g_uiScale = 1.0f;

    ImFont* g_headerFont = nullptr;

    ImVec4 Accent(float alpha = 1.0f)
    {
        return ImVec4(0.32f, 0.79f, 1.0f, alpha);
    }

    ImVec4 AccentDim(float alpha = 1.0f)
    {
        return ImVec4(0.20f, 0.52f, 0.74f, alpha);
    }
}

float UiScale()
{
    return g_uiScale;
}

ImFont* UiHeaderFont()
{
    return g_headerFont;
}

bool Renderer::Init(ID3D12Device* device, ID3D12CommandQueue* queue, IDXGISwapChain3* swapChain, HWND hwnd)
{
    if (m_ready) return true;
    if (!device || !queue || !swapChain) return false;

    Log("Renderer::Init called (device=%p queue=%p swap=%p hwnd=%p)",
        device, queue, swapChain, hwnd);

    // Dear ImGui requires an explicit context before GetIO()/backend init.
    if (!ImGui::GetCurrentContext())
    {
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr; // avoid stale off-screen window positions
        Log("Renderer: ImGui context created");
    }

    m_device = device;
    m_queue = queue;
    m_swapChain = swapChain;

    DXGI_SWAP_CHAIN_DESC desc = {};
    HRESULT hr = swapChain->GetDesc(&desc);
    if (FAILED(hr))
    {
        Log("Renderer: GetDesc failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }

    m_bufferCount = (std::max)(1U, desc.BufferCount);
    m_hwnd = hwnd ? hwnd : desc.OutputWindow;
    Log("Renderer: desc buffers=%u size=%ux%u hwnd=%p", m_bufferCount,
        desc.BufferDesc.Width, desc.BufferDesc.Height, m_hwnd);

    ComPtr<ID3D12Resource> backBuffer;
    hr = swapChain->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr))
    {
        Log("Renderer: GetBuffer(0) failed (hr=0x%08X)", static_cast<unsigned>(hr));
        return false;
    }
    m_rtvFormat = backBuffer->GetDesc().Format;
    Log("Renderer: back buffer format=%d", static_cast<int>(m_rtvFormat));

    // Use a fixed-size RTV heap. The game may resize the swap chain and change the
    // buffer count, so never size this from the initial description alone.
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc = {};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = kMaxSwapChainBuffers;
    rtvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    if (FAILED(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap))))
    {
        Log("Renderer: failed to create RTV heap");
        return false;
    }
    m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    Log("Renderer: RTV heap ready");

    // Shader-visible SRV heap for ImGui's font texture.
    D3D12_DESCRIPTOR_HEAP_DESC srvDesc = {};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = 1;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_srvHeap))))
    {
        Log("Renderer: failed to create SRV heap");
        return false;
    }
    Log("Renderer: SRV heap ready");

    if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocator))) ||
        FAILED(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocator.Get(),
                                           nullptr, IID_PPV_ARGS(&m_commandList))) ||
        FAILED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence))))
    {
        Log("Renderer: failed to create command list/fence");
        return false;
    }
    m_commandList->Close();
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent)
    {
        Log("Renderer: failed to create fence event");
        return false;
    }
    Log("Renderer: command list/fence ready");

    // Back buffers are acquired per frame in EndFrame. We deliberately do not keep
    // references to them here, because that blocks the game's ResizeBuffers call.
    m_backBufferPtrs.assign(kMaxSwapChainBuffers, nullptr);
    m_rtvCreated.assign(kMaxSwapChainBuffers, 0);
    m_width = desc.BufferDesc.Width;
    m_height = desc.BufferDesc.Height;
    Log("Renderer: render target slots ready");

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.DisplaySize = ImVec2(static_cast<float>(desc.BufferDesc.Width),
                            static_cast<float>(desc.BufferDesc.Height));
    io.DeltaTime = 1.0f / 60.0f;

    // Mouse input uses read-only window queries plus ImGui's event queue. We never
    // subclass the game window or write ImGui's legacy MouseDown/MousePos fields.
    m_mouseEnabled = !Config::g_settings.disableImGuiInput;
    Log("ImGui mouse input %s (event API; no window subclassing)",
        m_mouseEnabled ? "enabled" : "disabled");

#if IMGUI_VERSION_NUM >= 19150
    ImGui_ImplDX12_InitInfo initInfo = {};
    initInfo.Device = m_device.Get();
    initInfo.CommandQueue = m_queue.Get();
    initInfo.NumFramesInFlight = static_cast<int>(m_bufferCount);
    initInfo.RTVFormat = m_rtvFormat;
    initInfo.SrvDescriptorHeap = m_srvHeap.Get();
    initInfo.LegacySingleSrvCpuDescriptor = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
    initInfo.LegacySingleSrvGpuDescriptor = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
    m_imguiInitialized = ImGui_ImplDX12_Init(&initInfo);
#else
    ImGui_ImplDX12_Init(m_device.Get(), static_cast<int>(m_bufferCount), m_rtvFormat,
                        m_srvHeap.Get(),
                        m_srvHeap->GetCPUDescriptorHandleForHeapStart(),
                        m_srvHeap->GetGPUDescriptorHandleForHeapStart());
    m_imguiInitialized = true;
#endif
    if (!m_imguiInitialized)
    {
        Log("Renderer: ImGui D3D12 init failed");
        return false;
    }

    // Theme, font and DPI scale must be ready before the first NewFrame() builds
    // the font atlas.
    RefreshUiScale();

    m_ready = true;

    RECT rect = {};
    if (m_hwnd && GetClientRect(m_hwnd, &rect))
        g_game.SetViewport(static_cast<float>(rect.right - rect.left),
                           static_cast<float>(rect.bottom - rect.top));
    else
        g_game.SetViewport(static_cast<float>(desc.BufferDesc.Width),
                           static_cast<float>(desc.BufferDesc.Height));

    Log("Renderer ready: %u buffers, format %d, hwnd %p", m_bufferCount,
        static_cast<int>(m_rtvFormat), m_hwnd);
    return true;
}

void Renderer::ApplyTheme(ImGuiStyle& style)
{
    // Reset this style, not just the current context style. Without passing &style,
    // any previously applied/old theme could survive on `style`.
    ImGui::StyleColorsDark(&style);
    ImVec4* c = style.Colors;

    const ImVec4 accent = Accent();
    const ImVec4 accentDim = AccentDim();
    const ImVec4 text(0.91f, 0.94f, 0.98f, 1.00f);
    const ImVec4 textDisabled(0.50f, 0.55f, 0.64f, 1.00f);
    const ImVec4 windowBg(0.043f, 0.051f, 0.071f, 0.97f);
    const ImVec4 childBg(0.055f, 0.065f, 0.090f, 0.96f);
    const ImVec4 popupBg(0.060f, 0.072f, 0.100f, 0.99f);
    const ImVec4 border(0.16f, 0.21f, 0.29f, 0.75f);
    const ImVec4 frameBg(0.090f, 0.110f, 0.145f, 1.00f);
    const ImVec4 frameBgHovered(0.130f, 0.170f, 0.225f, 1.00f);
    const ImVec4 titleBg(0.035f, 0.043f, 0.062f, 1.00f);
    const ImVec4 titleBgActive(0.075f, 0.115f, 0.180f, 1.00f);
    const ImVec4 header(0.16f, 0.42f, 0.60f, 0.60f);
    const ImVec4 headerHovered(0.22f, 0.56f, 0.78f, 0.72f);
    const ImVec4 headerActive(0.26f, 0.64f, 0.88f, 0.88f);

    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = textDisabled;
    c[ImGuiCol_WindowBg] = windowBg;
    c[ImGuiCol_ChildBg] = childBg;
    c[ImGuiCol_PopupBg] = popupBg;
    c[ImGuiCol_Border] = border;
    c[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_FrameBg] = frameBg;
    c[ImGuiCol_FrameBgHovered] = frameBgHovered;
    c[ImGuiCol_FrameBgActive] = ImVec4(0.16f, 0.30f, 0.42f, 1.00f);
    c[ImGuiCol_TitleBg] = titleBg;
    c[ImGuiCol_TitleBgActive] = titleBgActive;
    c[ImGuiCol_TitleBgCollapsed] = titleBg;
    c[ImGuiCol_MenuBarBg] = ImVec4(0.060f, 0.072f, 0.100f, 1.00f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.035f, 0.041f, 0.056f, 0.90f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.20f, 0.24f, 0.31f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.30f, 0.36f, 0.46f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive] = accent;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = ImVec4(0.24f, 0.62f, 0.88f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = accent;
    c[ImGuiCol_Button] = ImVec4(0.110f, 0.135f, 0.180f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.170f, 0.380f, 0.540f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.220f, 0.550f, 0.790f, 1.00f);
    c[ImGuiCol_Header] = header;
    c[ImGuiCol_HeaderHovered] = headerHovered;
    c[ImGuiCol_HeaderActive] = headerActive;
    c[ImGuiCol_Separator] = ImVec4(0.13f, 0.16f, 0.22f, 0.95f);
    c[ImGuiCol_SeparatorHovered] = ImVec4(0.26f, 0.52f, 0.70f, 0.80f);
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = ImVec4(0.24f, 0.52f, 0.70f, 0.26f);
    c[ImGuiCol_ResizeGripHovered] = ImVec4(0.30f, 0.64f, 0.86f, 0.60f);
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_Tab] = ImVec4(0.070f, 0.085f, 0.120f, 1.00f);
    c[ImGuiCol_TabHovered] = headerHovered;
    c[ImGuiCol_TabSelected] = ImVec4(0.12f, 0.30f, 0.44f, 1.00f);
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = ImVec4(0.050f, 0.060f, 0.085f, 1.00f);
    c[ImGuiCol_TabDimmedSelected] = ImVec4(0.09f, 0.20f, 0.30f, 1.00f);
    c[ImGuiCol_TabDimmedSelectedOverline] = Accent(0.55f);
    c[ImGuiCol_PlotLines] = accent;
    c[ImGuiCol_PlotLinesHovered] = ImVec4(0.55f, 0.88f, 1.00f, 1.00f);
    c[ImGuiCol_PlotHistogram] = accent;
    c[ImGuiCol_PlotHistogramHovered] = ImVec4(0.55f, 0.88f, 1.00f, 1.00f);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.085f, 0.100f, 0.135f, 1.00f);
    c[ImGuiCol_TableBorderStrong] = ImVec4(0.16f, 0.19f, 0.26f, 1.00f);
    c[ImGuiCol_TableBorderLight] = ImVec4(0.11f, 0.13f, 0.18f, 1.00f);
    c[ImGuiCol_TableRowBg] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1.0f, 1.0f, 1.0f, 0.025f);
    c[ImGuiCol_TextLink] = accent;
    c[ImGuiCol_TextSelectedBg] = Accent(0.35f);
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_NavWindowingHighlight] = Accent(0.70f);
    c[ImGuiCol_NavWindowingDimBg] = ImVec4(0.02f, 0.02f, 0.03f, 0.55f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.02f, 0.02f, 0.03f, 0.60f);

    // Metrics are intentionally written at 96 DPI and scaled later.
    style.WindowPadding = ImVec2(14.0f, 12.0f);
    style.FramePadding = ImVec2(9.0f, 5.0f);
    style.CellPadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(9.0f, 7.0f);
    style.ItemInnerSpacing = ImVec2(7.0f, 5.0f);
    style.IndentSpacing = 20.0f;
    style.ScrollbarSize = 13.0f;
    style.GrabMinSize = 11.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.TabBorderSize = 0.0f;
    style.WindowRounding = 10.0f;
    style.ChildRounding = 7.0f;
    style.PopupRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.ScrollbarRounding = 8.0f;
    style.GrabRounding = 6.0f;
    style.TabRounding = 6.0f;
    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);
    style.WindowMenuButtonPosition = ImGuiDir_None;
    style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    style.SelectableTextAlign = ImVec2(0.0f, 0.5f);
    style.SeparatorTextBorderSize = 1.0f;
    style.SeparatorTextAlign = ImVec2(0.0f, 0.5f);
    style.SeparatorTextPadding = ImVec2(0.0f, 5.0f);
    style.AntiAliasedLines = true;
    style.AntiAliasedLinesUseTex = true;
    style.AntiAliasedFill = true;
    style.Alpha = 1.0f;
    style.DisabledAlpha = 0.55f;
    style.HoverStationaryDelay = 0.15f;
    style.HoverDelayShort = 0.25f;
    style.HoverDelayNormal = 0.40f;

    (void)accentDim;
}

void Renderer::LoadFonts()
{
    ImGuiIO& io = ImGui::GetIO();

    // Load once. Runtime font-atlas rebuilds can invalidate backend textures and
    // make the overlay disappear, so scaling is handled via FontScaleMain/FontScaleDpi.
    if (io.Fonts->Fonts.Size > 0 && io.FontDefault)
        return;

    wchar_t winDir[MAX_PATH] = {};
    wchar_t bodyFile[MAX_PATH] = {};
    wchar_t headerFile[MAX_PATH] = {};
    char bodyPath[MAX_PATH * 4] = {};
    char headerPath[MAX_PATH * 4] = {};

    if (GetWindowsDirectoryW(winDir, MAX_PATH))
    {
        swprintf_s(bodyFile, L"%s\\Fonts\\segoeui.ttf", winDir);
        if (GetFileAttributesW(bodyFile) != INVALID_FILE_ATTRIBUTES)
            WideCharToMultiByte(CP_UTF8, 0, bodyFile, -1, bodyPath, sizeof(bodyPath), nullptr, nullptr);

        // Segoe UI Semibold for section headers. Falls back to the body font when absent.
        swprintf_s(headerFile, L"%s\\Fonts\\seguisb.ttf", winDir);
        if (GetFileAttributesW(headerFile) == INVALID_FILE_ATTRIBUTES)
            swprintf_s(headerFile, L"%s\\Fonts\\segoeuib.ttf", winDir);
        if (GetFileAttributesW(headerFile) != INVALID_FILE_ATTRIBUTES)
            WideCharToMultiByte(CP_UTF8, 0, headerFile, -1, headerPath, sizeof(headerPath), nullptr, nullptr);
    }

    ImFontConfig cfg;
    cfg.OversampleH = 2;
    cfg.OversampleV = 1;
    cfg.PixelSnapH = false;

    ImFont* font = nullptr;
    if (bodyPath[0])
        font = io.Fonts->AddFontFromFileTTF(bodyPath, kBaseFontSize, &cfg,
                                            io.Fonts->GetGlyphRangesDefault());
    if (!font)
        font = io.Fonts->AddFontDefaultVector(&cfg);
    if (!font)
        font = io.Fonts->AddFontDefault();

    ImFont* header = nullptr;
    if (headerPath[0])
    {
        ImFontConfig headerCfg = cfg;
        headerCfg.OversampleH = 2;
        header = io.Fonts->AddFontFromFileTTF(headerPath, kHeaderFontSize, &headerCfg,
                                              io.Fonts->GetGlyphRangesDefault());
    }
    if (!header) header = font;
    g_headerFont = header;

    io.FontDefault = font;
    Log("Renderer: fonts body=%s header=%s (%.0f/%.0f px base)",
        bodyPath[0] ? bodyPath : "ImGui default",
        headerPath[0] ? headerPath : "body fallback",
        kBaseFontSize, kHeaderFontSize);
}

void Renderer::RefreshUiScale()
{
    if (!ImGui::GetCurrentContext()) return;

    float userScale = Config::g_settings.uiScale;
    if (!(userScale > 0.0f)) userScale = 1.0f;
    userScale = (std::min)((std::max)(userScale, 0.75f), 2.0f);

    UINT dpi = 96;
    if (Config::g_settings.uiDpiScale && m_hwnd && IsWindow(m_hwnd))
    {
        const UINT windowDpi = GetDpiForWindow(m_hwnd);
        if (windowDpi >= 48) dpi = windowDpi;
    }

    if (g_styleInitialized && dpi == m_lastDpi && userScale == m_lastUserScale)
        return;

    ImGuiStyle& style = ImGui::GetStyle();
    if (!g_styleInitialized)
    {
        ApplyTheme(style);
        LoadFonts();
        g_baseStyle = style;

        // Rebuild backend device objects after changing fonts. In ImGui 1.93.x
        // the DX12 backend owns font textures; this prevents stale/old font
        // texture state after switching from the default atlas to Segoe UI.
        if (m_imguiInitialized)
            ImGui_ImplDX12_CreateDeviceObjects();

        g_styleInitialized = true;
    }

    const float dpiScale = static_cast<float>(dpi) / 96.0f;
    style = g_baseStyle;
    style.FontScaleMain = userScale;
    style.FontScaleDpi = dpiScale;

    const float total = userScale * dpiScale;
    if (std::fabs(total - 1.0f) > 0.001f)
        style.ScaleAllSizes(total);

    g_uiScale = total;
    m_lastDpi = dpi;
    m_lastUserScale = userScale;

    Log("UI scale: dpi %u (%.2fx) x user %.2fx = %.2fx", dpi, dpiScale, userScale, total);
}

bool Renderer::EnsureRenderTarget(UINT index, ID3D12Resource* buffer)
{
    if (!buffer || index >= kMaxSwapChainBuffers || !m_device || !m_rtvHeap) return false;
    if (m_rtvCreated[index] && m_backBufferPtrs[index] == buffer) return true;

    // Only happens on init/resize. Wait for our previous overlay commands so we do
    // not overwrite a descriptor the GPU may still be reading.
    WaitForGpu();

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(index) * m_rtvDescriptorSize;
    m_device->CreateRenderTargetView(buffer, nullptr, rtv);
    m_backBufferPtrs[index] = buffer;
    m_rtvCreated[index] = 1;
    return true;
}

void Renderer::SyncSwapChainSize()
{
    DXGI_SWAP_CHAIN_DESC desc = {};
    if (FAILED(m_swapChain->GetDesc(&desc))) return;

    if (desc.BufferDesc.Width != m_width || desc.BufferDesc.Height != m_height ||
        desc.BufferCount != m_bufferCount)
    {
        Log("Renderer: swap chain resized to %ux%u (%u buffers); recreating RTVs",
            desc.BufferDesc.Width, desc.BufferDesc.Height, desc.BufferCount);
        m_width = desc.BufferDesc.Width;
        m_height = desc.BufferDesc.Height;
        m_bufferCount = desc.BufferCount;
        std::fill(m_rtvCreated.begin(), m_rtvCreated.end(), 0);
        std::fill(m_backBufferPtrs.begin(), m_backBufferPtrs.end(), nullptr);
    }

    g_game.SetViewport(static_cast<float>(m_width), static_cast<float>(m_height));
}

namespace
{
    bool ClientSizeMatches(HWND hwnd, const ImVec2& viewport)
    {
        if (!hwnd || !IsWindow(hwnd)) return false;
        RECT rect = {};
        if (!GetClientRect(hwnd, &rect)) return false;

        const float width = static_cast<float>(rect.right - rect.left);
        const float height = static_cast<float>(rect.bottom - rect.top);
        return width > 0.0f && height > 0.0f &&
               std::fabs(width - viewport.x) < 80.0f &&
               std::fabs(height - viewport.y) < 80.0f;
    }
}

HWND Renderer::FindGameWindow() const
{
    const ImVec2 viewport = g_game.Viewport();

    if (ClientSizeMatches(m_hwnd, viewport)) return m_hwnd;

    HWND foreground = GetForegroundWindow();
    if (ClientSizeMatches(foreground, viewport)) return foreground;

    struct Search
    {
        ImVec2 viewport;
        HWND result;
    } search{ viewport, nullptr };

    EnumWindows([](HWND hwnd, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != GetCurrentProcessId()) return TRUE;
        if (!IsWindowVisible(hwnd)) return TRUE;
        if (!ClientSizeMatches(hwnd, s->viewport)) return TRUE;
        s->result = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));

    return search.result;
}

ImVec2 Renderer::PollMousePosition()
{
    const ImVec2 viewport = g_game.Viewport();
    POINT cursor = {};
    if (!GetCursorPos(&cursor)) return { -FLT_MAX, -FLT_MAX };

    HWND hwnd = FindGameWindow();
    if (hwnd && IsWindow(hwnd))
    {
        POINT client = cursor;
        if (ScreenToClient(hwnd, &client))
        {
            const ImVec2 pos(static_cast<float>(client.x), static_cast<float>(client.y));
            if (pos.x >= -1.0f && pos.y >= -1.0f &&
                pos.x <= viewport.x + 1.0f && pos.y <= viewport.y + 1.0f)
            {
                if (!m_mouseOriginLogged)
                {
                    Log("ImGui mouse: using window client origin (hwnd=%p, pos=%.0f,%.0f)",
                        hwnd, pos.x, pos.y);
                    m_mouseOriginLogged = true;
                }
                return pos;
            }
        }
    }

    const ImVec2 raw(static_cast<float>(cursor.x), static_cast<float>(cursor.y));
    if (!m_mouseOriginLogged)
    {
        Log("ImGui mouse: no matching HWND; using screen coords (pos=%.0f,%.0f)",
            raw.x, raw.y);
        m_mouseOriginLogged = true;
    }
    if (raw.x >= -1.0f && raw.y >= -1.0f &&
        raw.x <= viewport.x + 1.0f && raw.y <= viewport.y + 1.0f)
        return raw;
    return { -FLT_MAX, -FLT_MAX };
}

void Renderer::BeginFrame()
{
    if (!m_ready) return;

    SyncSwapChainSize();
    RefreshUiScale();

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = g_game.Viewport();
    io.DeltaTime = 1.0f / 60.0f;

    if (m_mouseEnabled && Menu::AnyWindowOpen())
    {
        const ImVec2 pos = PollMousePosition();
        io.AddMousePosEvent(pos.x, pos.y);

        // Queue only transitions. On the first active frame we seed the previous
        // state so a button already held when the menu opens does not click it.
        static const int vks[3] = { VK_LBUTTON, VK_RBUTTON, VK_MBUTTON };
        for (int i = 0; i < 3; ++i)
        {
            const bool down = (GetAsyncKeyState(vks[i]) & 0x8000) != 0;
            if (!m_mouseReady)
            {
                m_mouseDown[i] = down;
            }
            else if (down != m_mouseDown[i])
            {
                io.AddMouseButtonEvent(i, down);
                m_mouseDown[i] = down;
            }
        }
        m_mouseReady = true;
    }
    else
    {
        if (m_mouseReady)
        {
            for (int i = 0; i < 3; ++i)
            {
                if (m_mouseDown[i]) io.AddMouseButtonEvent(i, false);
                m_mouseDown[i] = false;
            }
        }
        m_mouseReady = false;
        io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }

    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
}

void Renderer::WaitForGpu()
{
    if (!m_fence || !m_fenceEvent || m_fenceValue == 0) return;
    if (m_fence->GetCompletedValue() >= m_fenceValue) return;

    m_fence->SetEventOnCompletion(m_fenceValue, m_fenceEvent);
    WaitForSingleObject(m_fenceEvent, INFINITE);
}

void Renderer::EndFrame()
{
    if (!m_ready) return;

    // No CPU-side wait on the hot path: overlay commands are submitted to the game
    // queue before the game's own Present. A short wait happens only if the swap
    // chain was resized and a new RTV must replace one the GPU may still be using.

    ImGui::Render();
    ImDrawData* drawData = ImGui::GetDrawData();
    if (!drawData || !drawData->CmdListsCount) return;

    const UINT frameIndex = m_swapChain->GetCurrentBackBufferIndex();
    if (frameIndex >= kMaxSwapChainBuffers) return;

    // Acquire the current buffer for this frame only. Persistent references would
    // block the game's ResizeBuffers call when the window is maximized/restored.
    ComPtr<ID3D12Resource> backBuffer;
    if (FAILED(m_swapChain->GetBuffer(frameIndex, IID_PPV_ARGS(&backBuffer))) ||
        !EnsureRenderTarget(frameIndex, backBuffer.Get()))
    {
        Log("Renderer: failed to prepare back buffer %u", frameIndex);
        return;
    }

    if (FAILED(m_allocator->Reset()) ||
        FAILED(m_commandList->Reset(m_allocator.Get(), nullptr)))
    {
        Log("Renderer: command list reset failed");
        return;
    }

    D3D12_RESOURCE_BARRIER barrier = {};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = backBuffer.Get();
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    m_commandList->ResourceBarrier(1, &barrier);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += static_cast<SIZE_T>(frameIndex) * m_rtvDescriptorSize;
    m_commandList->OMSetRenderTargets(1, &rtv, FALSE, nullptr);

    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    m_commandList->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(drawData, m_commandList.Get());

    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    m_commandList->ResourceBarrier(1, &barrier);
    m_commandList->Close();

    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_queue->ExecuteCommandLists(1, lists);

    // The game queue is shared with the game, so the original Present already waits
    // for these commands. Signal only for the next frame's allocator-reuse check;
    // waiting here would stall the render thread and can trip the game's watchdog.
    ++m_fenceValue;
    m_queue->Signal(m_fence.Get(), m_fenceValue);
}

void Renderer::Shutdown()
{
    if (!m_ready) return;

    if (m_imguiInitialized)
        ImGui_ImplDX12_Shutdown();
    if (ImGui::GetCurrentContext())
        ImGui::DestroyContext();
    m_commandList.Reset();
    m_allocator.Reset();
    m_fence.Reset();
    m_fenceValue = 0;
    if (m_fenceEvent) CloseHandle(m_fenceEvent);
    m_fenceEvent = nullptr;
    m_backBufferPtrs.clear();
    m_rtvCreated.clear();
    m_srvHeap.Reset();
    m_rtvHeap.Reset();
    m_swapChain.Reset();
    m_queue.Reset();
    m_device.Reset();
    m_ready = false;
    m_imguiInitialized = false;
    g_styleInitialized = false;
    g_uiScale = 1.0f;
    g_headerFont = nullptr;
    m_lastDpi = 0;
    m_lastUserScale = -1.0f;
    Log("Renderer shut down.");
}
