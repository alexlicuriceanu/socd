#include "ui/app_window.hpp"

#include <imgui.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace socd::ui {

namespace {

constexpr wchar_t kWindowClassName[] = L"Cs2SocdUtilityWindowClass";
constexpr wchar_t kWindowTitle[] = L"CS2 SOCD Utility";
constexpr UINT kMsgTrayIcon = WM_APP + 100;
constexpr UINT kTrayIconId = 1;

constexpr UINT_PTR kCmdTrayShow = 1001;
constexpr UINT_PTR kCmdTrayToggle = 1002;
constexpr UINT_PTR kCmdTrayExit = 1003;

constexpr int kInitialWindowWidth = 450;
constexpr int kInitialWindowHeight = 680;

std::string virtualKeyToName(socd::VirtualKey vk) {
    if (vk == 0) {
        return "None";
    }
    if (vk >= 'A' && vk <= 'Z') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= '0' && vk <= '9') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return "F" + std::to_string(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return "Num" + std::to_string(vk - VK_NUMPAD0);
    }

    switch (vk) {
        case VK_SPACE: return "Space";
        case VK_TAB: return "Tab";
        case VK_RETURN: return "Enter";
        case VK_BACK: return "Back";
        case VK_ESCAPE: return "Esc";
        case VK_SHIFT:
        case VK_LSHIFT: return "LShift";
        case VK_RSHIFT: return "RShift";
        case VK_CONTROL:
        case VK_LCONTROL: return "LCtrl";
        case VK_RCONTROL: return "RCtrl";
        case VK_MENU:
        case VK_LMENU: return "LAlt";
        case VK_RMENU: return "RAlt";
        case VK_CAPITAL: return "Caps";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_INSERT: return "Ins";
        case VK_DELETE: return "Del";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PgUp";
        case VK_NEXT: return "PgDn";
        case VK_OEM_3: return "`";
        case VK_OEM_MINUS: return "-";
        case VK_OEM_PLUS: return "=";
        case VK_OEM_4: return "[";
        case VK_OEM_6: return "]";
        case VK_OEM_5: return "\\";
        case VK_OEM_1: return ";";
        case VK_OEM_7: return "'";
        case VK_OEM_COMMA: return ",";
        case VK_OEM_PERIOD: return ".";
        case VK_OEM_2: return "/";
        default: break;
    }

    const UINT scanCode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (scanCode != 0) {
        wchar_t buf[32]{};
        const int len = GetKeyNameTextW(static_cast<LONG>(scanCode << 16), buf, 32);
        if (len > 0) {
            std::string ascii;
            ascii.reserve(static_cast<std::size_t>(len));
            for (int i = 0; i < len; ++i) {
                ascii.push_back(buf[i] < 128 ? static_cast<char>(buf[i]) : '?');
            }
            return ascii;
        }
    }

    char hexBuf[16]{};
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%02X", static_cast<unsigned int>(vk));
    return std::string(hexBuf);
}

void drawKeyCap(
    ImDrawList* drawList,
    ImVec2 pos,
    ImVec2 size,
    const std::string& label,
    bool physicalDown,
    bool logicalDown
) {
    const ImVec2 maxPos(pos.x + size.x, pos.y + size.y);
    constexpr float kRounding = 7.0f;

    const ImU32 colIdleFill = IM_COL32(30, 34, 43, 255);
    const ImU32 colIdleBorder = IM_COL32(55, 62, 77, 255);
    const ImU32 colIdleText = IM_COL32(156, 163, 175, 255);

    const ImU32 colPhysOutline = IM_COL32(56, 189, 248, 255); // Cyan outline for physical-only
    const ImU32 colPhysText = IM_COL32(226, 232, 240, 255);

    const ImU32 colLogiFill = IM_COL32(16, 185, 129, 255); // Emerald fill for active logical output
    const ImU32 colLogiBorder = IM_COL32(52, 211, 153, 255);
    const ImU32 colLogiText = IM_COL32(11, 17, 23, 255);

    ImU32 fillCol = colIdleFill;
    ImU32 borderCol = colIdleBorder;
    ImU32 textCol = colIdleText;
    float borderThickness = 1.5f;

    if (logicalDown) {
        fillCol = colLogiFill;
        borderCol = physicalDown ? colPhysOutline : colLogiBorder;
        textCol = colLogiText;
        borderThickness = 2.5f;
    } else if (physicalDown) {
        fillCol = colIdleFill;
        borderCol = colPhysOutline;
        textCol = colPhysText;
        borderThickness = 3.0f;
    }

    drawList->AddRectFilled(pos, maxPos, fillCol, kRounding);
    drawList->AddRect(pos, maxPos, borderCol, kRounding, 0, borderThickness);

    const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
    const ImVec2 textPos(
        pos.x + (size.x - textSize.x) * 0.5f,
        pos.y + (size.y - textSize.y) * 0.5f
    );
    drawList->AddText(textPos, textCol, label.c_str());
}

} // namespace

AppWindow::AppWindow(
    socd::platform::KeyboardHook& hook,
    socd::AppConfig config,
    std::filesystem::path configPath
)
    : hook_(hook),
      config_(std::move(config)),
      configPath_(std::move(configPath)),
      lastObservedEnabled_(config_.enabled) {}

AppWindow::~AppWindow() {
    removeTrayIcon();

    if (imguiInitialized_) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imguiInitialized_ = false;
    }

    cleanupDeviceD3D();

    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (instance_ != nullptr) {
        UnregisterClassW(kWindowClassName, instance_);
    }
}

bool AppWindow::initialize(HINSTANCE instance) {
    instance_ = instance;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = &AppWindow::wndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = kWindowClassName;

    if (RegisterClassExW(&wc) == 0) {
        return false;
    }

    RECT rect{0, 0, kInitialWindowWidth, kInitialWindowHeight};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rect, style, FALSE);

    hwnd_ = CreateWindowExW(
        0,
        kWindowClassName,
        kWindowTitle,
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rect.right - rect.left,
        rect.bottom - rect.top,
        nullptr,
        nullptr,
        instance_,
        this
    );

    if (hwnd_ == nullptr) {
        return false;
    }

    if (!createDeviceD3D(hwnd_)) {
        cleanupDeviceD3D();
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Disable imgui.ini creation next to the binary.
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    applyDarkTheme();

    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(device_, deviceContext_);
    imguiInitialized_ = true;

    addTrayIcon();

    if (config_.startMinimized) {
        minimizedToTray_ = true;
        ShowWindow(hwnd_, SW_HIDE);
    } else {
        minimizedToTray_ = false;
        ShowWindow(hwnd_, SW_SHOWDEFAULT);
        UpdateWindow(hwnd_);
    }

    return true;
}

int AppWindow::run() {
    bool running = true;
    while (running) {
        // When hidden in tray or minimized, block on GetMessageW so CPU usage stays near 0%.
        if (minimizedToTray_ || IsIconic(hwnd_)) {
            MSG msg{};
            const BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
            if (ret <= 0) {
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) {
                running = false;
            }
        }

        if (!running) {
            break;
        }

        if (minimizedToTray_ || IsIconic(hwnd_)) {
            continue;
        }

        if (pendingResizeWidth_ != 0 && pendingResizeHeight_ != 0) {
            cleanupRenderTarget();
            swapChain_->ResizeBuffers(0, pendingResizeWidth_, pendingResizeHeight_, DXGI_FORMAT_UNKNOWN, 0);
            pendingResizeWidth_ = 0;
            pendingResizeHeight_ = 0;
            createRenderTarget();
        }

        renderFrame();
    }

    return 0;
}

LRESULT WINAPI AppWindow::wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }

    auto* self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handleMessage(hWnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT AppWindow::handleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Intercept keypresses during interactive key capture before ImGui consumes them.
    if (captureMode_ != CaptureMode::None && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        const auto vk = static_cast<socd::VirtualKey>(wParam);
        if (vk == VK_ESCAPE) {
            finishCapture(false);
        } else {
            finishCapture(true, vk);
        }
        return 0;
    }

    if (imguiInitialized_ && ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
        return 1;
    }

    switch (msg) {
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) {
                return 0;
            }
            pendingResizeWidth_ = LOWORD(lParam);
            pendingResizeHeight_ = HIWORD(lParam);
            return 0;

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0u) == SC_KEYMENU) {
                return 0; // Disable ALT application menu beep.
            }
            break;

        case kMsgTrayIcon:
            if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                restoreFromTray();
                return 0;
            }
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                showTrayContextMenu();
                return 0;
            }
            return 0;

        case WM_COMMAND: {
            const UINT_PTR cmdId = LOWORD(wParam);
            if (cmdId == kCmdTrayShow) {
                restoreFromTray();
                return 0;
            }
            if (cmdId == kCmdTrayToggle) {
                const bool next = !hook_.snapshot().enabled;
                config_.enabled = next;
                lastObservedEnabled_ = next;
                hook_.setEnabled(next);
                updateTrayTooltip(next);
                persistConfig();
                return 0;
            }
            if (cmdId == kCmdTrayExit) {
                PostMessageW(hWnd, WM_CLOSE, 0, 0);
                return 0;
            }
            break;
        }

        case WM_QUERYENDSESSION:
            hook_.stop();
            persistConfig();
            return TRUE;

        case WM_ENDSESSION:
            if (wParam != 0) {
                hook_.stop();
                persistConfig();
            }
            return 0;

        case WM_CLOSE:
            if (captureMode_ != CaptureMode::None) {
                finishCapture(false);
            }
            persistConfig();
            hook_.onWindowClose();
            removeTrayIcon();
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            hwnd_ = nullptr;
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

bool AppWindow::createDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel{};
    constexpr D3D_FEATURE_LEVEL featureLevelArray[2] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_0,
    };

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        createDeviceFlags,
        featureLevelArray,
        2,
        D3D11_SDK_VERSION,
        &sd,
        &swapChain_,
        &device_,
        &featureLevel,
        &deviceContext_
    );

    if (hr == DXGI_ERROR_UNSUPPORTED) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            createDeviceFlags,
            featureLevelArray,
            2,
            D3D11_SDK_VERSION,
            &sd,
            &swapChain_,
            &device_,
            &featureLevel,
            &deviceContext_
        );
    }

    if (FAILED(hr)) {
        return false;
    }

    createRenderTarget();
    return true;
}

void AppWindow::cleanupDeviceD3D() {
    cleanupRenderTarget();
    if (swapChain_ != nullptr) {
        swapChain_->Release();
        swapChain_ = nullptr;
    }
    if (deviceContext_ != nullptr) {
        deviceContext_->Release();
        deviceContext_ = nullptr;
    }
    if (device_ != nullptr) {
        device_->Release();
        device_ = nullptr;
    }
}

void AppWindow::createRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer != nullptr) {
        device_->CreateRenderTargetView(backBuffer, nullptr, &mainRenderTargetView_);
        backBuffer->Release();
    }
}

void AppWindow::cleanupRenderTarget() {
    if (mainRenderTargetView_ != nullptr) {
        mainRenderTargetView_->Release();
        mainRenderTargetView_ = nullptr;
    }
}

void AppWindow::applyDarkTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 6.0f;
    style.GrabRounding = 6.0f;
    style.WindowPadding = ImVec2(14.0f, 14.0f);
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(8.0f, 8.0f);
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.078f, 0.086f, 0.106f, 1.00f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.110f, 0.122f, 0.149f, 1.00f);
    colors[ImGuiCol_Border] = ImVec4(0.180f, 0.204f, 0.251f, 1.00f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.145f, 0.165f, 0.204f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.196f, 0.224f, 0.278f, 1.00f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.235f, 0.271f, 0.337f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.165f, 0.188f, 0.235f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.227f, 0.263f, 0.329f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.275f, 0.318f, 0.396f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.063f, 0.725f, 0.506f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.173f, 0.204f, 0.263f, 1.00f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.220f, 0.259f, 0.329f, 1.00f);
    colors[ImGuiCol_Text] = ImVec4(0.922f, 0.937f, 0.961f, 1.00f);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.553f, 0.596f, 0.667f, 1.00f);
}

void AppWindow::renderFrame() {
    const socd::platform::HookStateSnapshot snap = hook_.snapshot();

    // Sync hotkey-driven enable/disable changes back to config and tray tooltip.
    if (captureMode_ == CaptureMode::None && snap.enabled != lastObservedEnabled_) {
        lastObservedEnabled_ = snap.enabled;
        config_.enabled = snap.enabled;
        updateTrayTooltip(snap.enabled);
        persistConfig();
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);

    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::Begin("SocdRoot", nullptr, kRootFlags);
    renderHeader(snap);
    ImGui::Spacing();
    renderSettingsPanel(snap);
    ImGui::Spacing();
    renderVisualizer(snap);
    ImGui::End();

    ImGui::Render();
    constexpr float kClearColor[4] = {0.078f, 0.086f, 0.106f, 1.0f};
    deviceContext_->OMSetRenderTargets(1, &mainRenderTargetView_, nullptr);
    deviceContext_->ClearRenderTargetView(mainRenderTargetView_, kClearColor);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    swapChain_->Present(1, 0);
}

void AppWindow::renderHeader(const socd::platform::HookStateSnapshot& snap) {
    ImGui::BeginChild("HeaderBar", ImVec2(0.0f, 54.0f), ImGuiChildFlags_Borders);

    const bool active = snap.enabled;
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.063f, 0.580f, 0.404f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.086f, 0.680f, 0.478f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.047f, 0.480f, 0.333f, 1.0f));
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.240f, 0.260f, 0.310f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.300f, 0.330f, 0.390f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.200f, 0.220f, 0.270f, 1.0f));
    }

    if (ImGui::Button(active ? "SOCD: ON" : "SOCD: OFF", ImVec2(104.0f, 28.0f))) {
        const bool next = !active;
        config_.enabled = next;
        lastObservedEnabled_ = next;
        hook_.setEnabled(next);
        updateTrayTooltip(next);
        persistConfig();
    }
    ImGui::PopStyleColor(3);

    ImGui::SameLine();

    // Active status badge.
    const ImVec2 badgeSize(76.0f, 24.0f);
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const ImVec2 badgePos(cursor.x, cursor.y + 2.0f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImU32 badgeBg = active ? IM_COL32(16, 185, 129, 45) : IM_COL32(217, 119, 6, 45);
    const ImU32 badgeBorder = active ? IM_COL32(16, 185, 129, 200) : IM_COL32(217, 119, 6, 200);
    const ImU32 badgeTextCol = active ? IM_COL32(52, 211, 153, 255) : IM_COL32(251, 191, 36, 255);
    const char* badgeLabel = active ? "ACTIVE" : "PAUSED";

    dl->AddRectFilled(badgePos, ImVec2(badgePos.x + badgeSize.x, badgePos.y + badgeSize.y), badgeBg, 12.0f);
    dl->AddRect(badgePos, ImVec2(badgePos.x + badgeSize.x, badgePos.y + badgeSize.y), badgeBorder, 12.0f, 0, 1.2f);
    const ImVec2 textSize = ImGui::CalcTextSize(badgeLabel);
    dl->AddText(
        ImVec2(badgePos.x + (badgeSize.x - textSize.x) * 0.5f, badgePos.y + (badgeSize.y - textSize.y) * 0.5f),
        badgeTextCol,
        badgeLabel
    );
    ImGui::Dummy(badgeSize);

    // Right-aligned minimize-to-tray button.
    const float buttonWidth = 112.0f;
    const float avail = ImGui::GetContentRegionAvail().x;
    ImGui::SameLine();
    if (avail > buttonWidth) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - buttonWidth));
    }
    if (ImGui::Button("To Tray", ImVec2(buttonWidth, 28.0f))) {
        minimizeToTray();
    }

    ImGui::EndChild();
}

void AppWindow::renderSettingsPanel(const socd::platform::HookStateSnapshot& snap) {
    ImGui::BeginChild("SettingsPanel", ImVec2(0.0f, 345.0f), ImGuiChildFlags_Borders);

    if (ImGui::BeginTabBar("SettingsTabs")) {
        if (ImGui::BeginTabItem("SOCD")) {
            renderSocdSettingsTab(snap);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Auto Counter-Strafe")) {
            renderCounterStrafeTab();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Bhop")) {
            renderBhopTab(snap);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::EndChild();
}

void AppWindow::renderSocdSettingsTab(const socd::platform::HookStateSnapshot& snap) {
    ImGui::Spacing();
    ImGui::TextUnformatted("SOCD Resolution Mode");
    ImGui::Separator();

    const int currentMode = static_cast<int>(snap.mode);
    int selectedMode = currentMode;

    if (ImGui::RadioButton("Last Input (LIP)", &selectedMode, static_cast<int>(socd::SocdMode::LastInputPriority))) {
        config_.mode = socd::SocdMode::LastInputPriority;
        hook_.setMode(config_.mode);
        persistConfig();
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Neutral", &selectedMode, static_cast<int>(socd::SocdMode::Neutral))) {
        config_.mode = socd::SocdMode::Neutral;
        hook_.setMode(config_.mode);
        persistConfig();
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("First Input (FIP)", &selectedMode, static_cast<int>(socd::SocdMode::FirstInputPriority))) {
        config_.mode = socd::SocdMode::FirstInputPriority;
        hook_.setMode(config_.mode);
        persistConfig();
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Opposing Key Pairs");
    ImGui::Separator();

    std::size_t pairToRemove = config_.pairs.size();
    for (std::size_t i = 0; i < config_.pairs.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));

        const bool capturingFirst =
            (captureMode_ == CaptureMode::PairKey && capturePairIndex_ == i && captureSlot_ == 0);
        const bool capturingSecond =
            (captureMode_ == CaptureMode::PairKey && capturePairIndex_ == i && captureSlot_ == 1);

        const std::string firstLabel = capturingFirst ? "Press key..." : virtualKeyToName(config_.pairs[i].first);
        const std::string secondLabel = capturingSecond ? "Press key..." : virtualKeyToName(config_.pairs[i].second);

        if (ImGui::Button(firstLabel.c_str(), ImVec2(115.0f, 26.0f))) {
            beginCapture(CaptureMode::PairKey, i, 0);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("<->");
        ImGui::SameLine();
        if (ImGui::Button(secondLabel.c_str(), ImVec2(115.0f, 26.0f))) {
            beginCapture(CaptureMode::PairKey, i, 1);
        }
        ImGui::SameLine();
        if (ImGui::Button("Remove", ImVec2(66.0f, 26.0f))) {
            pairToRemove = i;
        }

        ImGui::PopID();
    }

    if (pairToRemove < config_.pairs.size()) {
        config_.pairs.erase(config_.pairs.begin() + static_cast<std::ptrdiff_t>(pairToRemove));
        hook_.setPairs(config_.pairs);
        persistConfig();
    }

    if (config_.pairs.size() < socd::SocdEngine::kMaxPairs) {
        if (ImGui::Button("+ Add Pair", ImVec2(100.0f, 24.0f))) {
            // Find two unused default candidate keys (Arrow keys, then Q/E, then Z/C).
            constexpr std::array<socd::KeyPair, 4> kCandidates = {{
                {VK_LEFT, VK_RIGHT},
                {VK_UP, VK_DOWN},
                {'Q', 'E'},
                {'Z', 'C'},
            }};
            for (const auto& candidate : kCandidates) {
                if (!isKeyUsedElsewhere(candidate.first, config_.pairs.size(), 0) &&
                    !isKeyUsedElsewhere(candidate.second, config_.pairs.size(), 1)) {
                    config_.pairs.push_back(candidate);
                    hook_.setPairs(config_.pairs);
                    persistConfig();
                    statusNotice_.clear();
                    break;
                }
            }
        }
    }

    if (!statusNotice_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.98f, 0.75f, 0.14f, 1.0f), "%s", statusNotice_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();

    // Master toggle hotkey picker + Start minimized checkbox.
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Toggle Hotkey:");
    ImGui::SameLine();
    const bool capturingToggle = (captureMode_ == CaptureMode::ToggleHotkey);
    const std::string hotkeyLabel = capturingToggle ? "Press key..." : virtualKeyToName(config_.toggleHotkey);
    if (ImGui::Button(hotkeyLabel.c_str(), ImVec2(100.0f, 26.0f))) {
        beginCapture(CaptureMode::ToggleHotkey);
    }

    ImGui::SameLine();
    if (ImGui::Checkbox("Start in tray", &config_.startMinimized)) {
        persistConfig();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted("Activation Delay (ms)");

    int minDelay = static_cast<int>(config_.activationDelayMinMs);
    int maxDelay = static_cast<int>(config_.activationDelayMaxMs);
    bool delayChanged = false;

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::DragInt("Min", &minDelay, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs), "%d ms")) {
        minDelay = std::clamp(minDelay, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs));
        if (minDelay > maxDelay) {
            maxDelay = minDelay;
        }
        delayChanged = true;
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::DragInt("Max", &maxDelay, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs), "%d ms")) {
        maxDelay = std::clamp(maxDelay, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs));
        if (maxDelay < minDelay) {
            minDelay = maxDelay;
        }
        delayChanged = true;
    }

    if (delayChanged) {
        config_.activationDelayMinMs = static_cast<std::uint32_t>(minDelay);
        config_.activationDelayMaxMs = static_cast<std::uint32_t>(maxDelay);
        hook_.setActivationDelayMs(config_.activationDelayMinMs, config_.activationDelayMaxMs);
        persistConfig();
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Release Delay (ms)");

    int minRel = static_cast<int>(config_.releaseDelayMinMs);
    int maxRel = static_cast<int>(config_.releaseDelayMaxMs);
    bool relChanged = false;

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::DragInt("Rel Min", &minRel, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs), "%d ms")) {
        minRel = std::clamp(minRel, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs));
        if (minRel > maxRel) {
            maxRel = minRel;
        }
        relChanged = true;
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::DragInt("Rel Max", &maxRel, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs), "%d ms")) {
        maxRel = std::clamp(maxRel, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs));
        if (maxRel < minRel) {
            minRel = maxRel;
        }
        relChanged = true;
    }

    if (relChanged) {
        config_.releaseDelayMinMs = static_cast<std::uint32_t>(minRel);
        config_.releaseDelayMaxMs = static_cast<std::uint32_t>(maxRel);
        hook_.setReleaseDelayMs(config_.releaseDelayMinMs, config_.releaseDelayMaxMs);
        persistConfig();
    }
}

void AppWindow::renderCounterStrafeTab() {
    ImGui::Spacing();
    socd::CounterStrafeConfig& cs = config_.counterStrafe;
    bool changed = false;

    changed |= ImGui::Checkbox("Enable Auto Counter-Strafe (independent of SOCD)", &cs.enabled);
    ImGui::TextDisabled("Synthesizes a scaled opposing tap on clean release.");
    ImGui::Separator();

    changed |= ImGui::Checkbox("Horizontal axis only (Pair 1 / A-D)", &cs.horizontalOnly);
    changed |= ImGui::Checkbox("Suppress while Shift / Ctrl held", &cs.suppressWhenModifierHeld);
    changed |= ImGui::Checkbox("Suppress after Jump (Space)", &cs.suppressAfterJump);

    if (cs.suppressAfterJump) {
        int jumpMs = static_cast<int>(cs.jumpSuppressMs);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(95.0f);
        if (ImGui::DragInt("##JumpMs", &jumpMs, 10.0f, 100, 1500, "%d ms")) {
            cs.jumpSuppressMs = static_cast<std::uint32_t>(std::clamp(jumpMs, 100, 1500));
            changed = true;
        }
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Hold Thresholds (ms)");
    int minHold = static_cast<int>(cs.minHoldMs);
    int fullHold = static_cast<int>(cs.fullSpeedHoldMs);

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::DragInt("Min Hold", &minHold, 5.0f, 20, 1000, "%d ms")) {
        minHold = std::clamp(minHold, 20, 1000);
        if (minHold > fullHold) {
            fullHold = minHold;
        }
        cs.minHoldMs = static_cast<std::uint32_t>(minHold);
        cs.fullSpeedHoldMs = static_cast<std::uint32_t>(fullHold);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::DragInt("Full Speed", &fullHold, 5.0f, 50, 1500, "%d ms")) {
        fullHold = std::clamp(fullHold, minHold, 1500);
        cs.fullSpeedHoldMs = static_cast<std::uint32_t>(fullHold);
        changed = true;
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Counter-Tap Duration & Jitter (ms)");
    int tapMin = static_cast<int>(cs.tapMinMs);
    int tapMax = static_cast<int>(cs.tapMaxMs);
    int jitter = static_cast<int>(cs.jitterMs);

    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::DragInt("Tap Min", &tapMin, 1.0f, 10, 300, "%d ms")) {
        tapMin = std::clamp(tapMin, 10, 300);
        if (tapMin > tapMax) {
            tapMax = tapMin;
        }
        cs.tapMinMs = static_cast<std::uint32_t>(tapMin);
        cs.tapMaxMs = static_cast<std::uint32_t>(tapMax);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::DragInt("Tap Max", &tapMax, 1.0f, 10, 300, "%d ms")) {
        tapMax = std::clamp(tapMax, tapMin, 300);
        cs.tapMaxMs = static_cast<std::uint32_t>(tapMax);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(75.0f);
    if (ImGui::DragInt("+/-", &jitter, 1.0f, 0, 50, "%d ms")) {
        cs.jitterMs = static_cast<std::uint32_t>(std::clamp(jitter, 0, 50));
        changed = true;
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Humanization (ms)");
    int transMin = static_cast<int>(cs.transitionDelayMinMs);
    int transMax = static_cast<int>(cs.transitionDelayMaxMs);
    int holdJitter = static_cast<int>(cs.minHoldJitterMs);

    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::DragInt("Gap Min", &transMin, 1.0f, 0, 100, "%d ms")) {
        transMin = std::clamp(transMin, 0, 100);
        if (transMin > transMax) {
            transMax = transMin;
        }
        cs.transitionDelayMinMs = static_cast<std::uint32_t>(transMin);
        cs.transitionDelayMaxMs = static_cast<std::uint32_t>(transMax);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::DragInt("Gap Max", &transMax, 1.0f, 0, 100, "%d ms")) {
        transMax = std::clamp(transMax, transMin, 100);
        cs.transitionDelayMaxMs = static_cast<std::uint32_t>(transMax);
        changed = true;
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(85.0f);
    if (ImGui::DragInt("Hold +/-", &holdJitter, 1.0f, 0, 50, "%d ms")) {
        cs.minHoldJitterMs = static_cast<std::uint32_t>(std::clamp(holdJitter, 0, 50));
        changed = true;
    }

    if (changed) {
        hook_.setCounterStrafeConfig(cs);
        persistConfig();
    }
}

void AppWindow::renderBhopTab(const socd::platform::HookStateSnapshot& snap) {
    ImGui::Spacing();
    socd::BhopConfig& bhop = config_.bhop;
    bool changed = false;

    changed |= ImGui::Checkbox("Enable Bhop Landing Burst", &bhop.enabled);
    changed |= ImGui::Checkbox("Emit mwheeldown (bind mwheeldown +jump in CS2)", &bhop.useMouseWheel);
    ImGui::Separator();

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Trigger Key:");
    ImGui::SameLine();
    const bool capturingBhop = (captureMode_ == CaptureMode::BhopTriggerKey);
    const std::string triggerLabel = capturingBhop ? "Press key..." : virtualKeyToName(bhop.triggerKey);
    if (ImGui::Button(triggerLabel.c_str(), ImVec2(100.0f, 26.0f))) {
        beginCapture(CaptureMode::BhopTriggerKey);
    }

    ImGui::SameLine();
    if (ImGui::Button("Reset Defaults", ImVec2(115.0f, 26.0f))) {
        bhop.airWaitMs = socd::BhopConfig::kDefaultAirWaitMs;
        bhop.burstCount = socd::BhopConfig::kDefaultBurstCount;
        bhop.burstStepMs = socd::BhopConfig::kDefaultBurstStepMs;
        bhop.jitterMs = socd::BhopConfig::kDefaultJitterMs;
        bhop.pulseHoldMs = socd::BhopConfig::kDefaultPulseHoldMs;
        changed = true;
    }

    ImGui::Spacing();

    int airWaitMs = static_cast<int>(bhop.airWaitMs);
    int burstCount = static_cast<int>(bhop.burstCount);
    int burstStepMs = static_cast<int>(bhop.burstStepMs);
    int jitterMs = static_cast<int>(bhop.jitterMs);
    int pulseHoldMs = static_cast<int>(bhop.pulseHoldMs);

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::InputInt("Air Wait (ms)", &airWaitMs, 5, 25)) {
        bhop.airWaitMs = static_cast<std::uint32_t>(
            std::clamp(airWaitMs, static_cast<int>(socd::BhopConfig::kMinAirWaitMs), static_cast<int>(socd::BhopConfig::kMaxAirWaitMs))
        );
        changed = true;
    }

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::InputInt("Burst Pulses", &burstCount, 1, 2)) {
        bhop.burstCount = static_cast<std::uint32_t>(
            std::clamp(burstCount, static_cast<int>(socd::BhopConfig::kMinBurstCount), static_cast<int>(socd::BhopConfig::kMaxBurstCount))
        );
        changed = true;
    }

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::InputInt("Burst Step (ms)", &burstStepMs, 1, 5)) {
        bhop.burstStepMs = static_cast<std::uint32_t>(
            std::clamp(burstStepMs, static_cast<int>(socd::BhopConfig::kMinBurstStepMs), static_cast<int>(socd::BhopConfig::kMaxBurstStepMs))
        );
        changed = true;
    }

    ImGui::SetNextItemWidth(130.0f);
    if (ImGui::InputInt("Jitter +/- (ms)", &jitterMs, 1, 2)) {
        bhop.jitterMs = static_cast<std::uint32_t>(
            std::clamp(jitterMs, 0, static_cast<int>(socd::BhopConfig::kMaxJitterMs))
        );
        changed = true;
    }

    if (!bhop.useMouseWheel) {
        ImGui::SetNextItemWidth(130.0f);
        if (ImGui::InputInt("Pulse Hold (ms)", &pulseHoldMs, 1, 2)) {
            bhop.pulseHoldMs = static_cast<std::uint32_t>(
                std::clamp(pulseHoldMs, static_cast<int>(socd::BhopConfig::kMinPulseHoldMs), static_cast<int>(socd::BhopConfig::kMaxPulseHoldMs))
            );
            changed = true;
        }
    }

    const std::uint32_t windowEndMs = bhop.airWaitMs + (bhop.burstCount > 0 ? (bhop.burstCount - 1u) * bhop.burstStepMs : 0u);
    ImGui::TextDisabled(
        "Window: %u-%u ms | Last dt: %u ms | Pulses: %u",
        bhop.airWaitMs,
        windowEndMs,
        snap.bhopLastDeltaMs,
        snap.bhopPulseCount
    );

    if (changed) {
        hook_.setBhopConfig(bhop);
        persistConfig();
    }
}

void AppWindow::renderVisualizer(const socd::platform::HookStateSnapshot& snap) {
    ImGui::BeginChild("InputVisualizer", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);

    ImGui::TextUnformatted("Live Input Visualizer");
    ImGui::SameLine();
    ImGui::TextDisabled("  (Outline = Physical, Filled = Logical)");
    ImGui::Separator();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float availWidth = ImGui::GetContentRegionAvail().x;

    constexpr float kKeyW = 58.0f;
    constexpr float kKeyH = 44.0f;
    constexpr float kGap = 8.0f;

    float yCursor = origin.y + 10.0f;

    // Render first two pairs as a classic WASD-style directional cluster.
    if (config_.pairs.size() >= 2) {
        const float clusterWidth = kKeyW * 3.0f + kGap * 2.0f;
        const float startX = origin.x + (availWidth - clusterWidth) * 0.5f;

        // Top row: Pair 1 First (default W)
        drawKeyCap(
            dl,
            ImVec2(startX + kKeyW + kGap, yCursor),
            ImVec2(kKeyW, kKeyH),
            virtualKeyToName(config_.pairs[1].first),
            snap.isPairKeyPhysicallyDown(1, 0),
            snap.isPairKeyLogicallyDown(1, 0)
        );

        const float row2Y = yCursor + kKeyH + kGap;

        // Bottom row: Pair 0 First (A), Pair 1 Second (S), Pair 0 Second (D)
        drawKeyCap(
            dl,
            ImVec2(startX, row2Y),
            ImVec2(kKeyW, kKeyH),
            virtualKeyToName(config_.pairs[0].first),
            snap.isPairKeyPhysicallyDown(0, 0),
            snap.isPairKeyLogicallyDown(0, 0)
        );
        drawKeyCap(
            dl,
            ImVec2(startX + kKeyW + kGap, row2Y),
            ImVec2(kKeyW, kKeyH),
            virtualKeyToName(config_.pairs[1].second),
            snap.isPairKeyPhysicallyDown(1, 1),
            snap.isPairKeyLogicallyDown(1, 1)
        );
        drawKeyCap(
            dl,
            ImVec2(startX + (kKeyW + kGap) * 2.0f, row2Y),
            ImVec2(kKeyW, kKeyH),
            virtualKeyToName(config_.pairs[0].second),
            snap.isPairKeyPhysicallyDown(0, 1),
            snap.isPairKeyLogicallyDown(0, 1)
        );

        yCursor = row2Y + kKeyH + 14.0f;
    }

    // Render any remaining pairs (or a single pair if fewer than 2).
    const std::size_t extraStart = (config_.pairs.size() >= 2) ? 2 : 0;
    for (std::size_t i = extraStart; i < config_.pairs.size(); ++i) {
        const float rowWidth = kKeyW * 2.0f + kGap * 3.0f;
        const float startX = origin.x + (availWidth - rowWidth) * 0.5f;

        drawKeyCap(
            dl,
            ImVec2(startX, yCursor),
            ImVec2(kKeyW, 34.0f),
            virtualKeyToName(config_.pairs[i].first),
            snap.isPairKeyPhysicallyDown(i, 0),
            snap.isPairKeyLogicallyDown(i, 0)
        );
        drawKeyCap(
            dl,
            ImVec2(startX + kKeyW + kGap * 3.0f, yCursor),
            ImVec2(kKeyW, 34.0f),
            virtualKeyToName(config_.pairs[i].second),
            snap.isPairKeyPhysicallyDown(i, 1),
            snap.isPairKeyLogicallyDown(i, 1)
        );
        yCursor += 42.0f;
    }

    if (config_.bhop.enabled) {
        const float spaceW = kKeyW * 3.0f + kGap * 2.0f;
        const float startX = origin.x + (availWidth - spaceW) * 0.5f;
        drawKeyCap(
            dl,
            ImVec2(startX, yCursor),
            ImVec2(spaceW, 30.0f),
            virtualKeyToName(config_.bhop.triggerKey) + " (Bhop)",
            snap.bhopTriggerHeld,
            snap.bhopPulseActive
        );
        yCursor += 38.0f;
    }

    ImGui::Dummy(ImVec2(availWidth, std::max(0.0f, yCursor - origin.y)));
    ImGui::EndChild();
}

void AppWindow::beginCapture(CaptureMode mode, std::size_t pairIndex, std::size_t slot) {
    if (captureMode_ == CaptureMode::None) {
        wasEnabledBeforeCapture_ = hook_.snapshot().enabled;
        if (wasEnabledBeforeCapture_) {
            hook_.setEnabled(false);
        }
    }
    captureMode_ = mode;
    capturePairIndex_ = pairIndex;
    captureSlot_ = slot;
    statusNotice_ = "Press a key (Esc to cancel)";
}

void AppWindow::finishCapture(bool apply, socd::VirtualKey capturedVk) {
    const CaptureMode mode = captureMode_;
    captureMode_ = CaptureMode::None;

    if (apply && capturedVk != 0 && capturedVk <= 0xFEu) {
        if (mode == CaptureMode::ToggleHotkey) {
            config_.toggleHotkey = capturedVk;
            hook_.setToggleHotkey(capturedVk);
            persistConfig();
            statusNotice_.clear();
        } else if (mode == CaptureMode::BhopTriggerKey) {
            config_.bhop.triggerKey = capturedVk;
            hook_.setBhopConfig(config_.bhop);
            persistConfig();
            statusNotice_.clear();
        } else if (mode == CaptureMode::PairKey && capturePairIndex_ < config_.pairs.size()) {
            if (isKeyUsedElsewhere(capturedVk, capturePairIndex_, captureSlot_)) {
                statusNotice_ = "Key already bound";
            } else {
                if (captureSlot_ == 0) {
                    config_.pairs[capturePairIndex_].first = capturedVk;
                } else {
                    config_.pairs[capturePairIndex_].second = capturedVk;
                }
                hook_.setPairs(config_.pairs);
                persistConfig();
                statusNotice_.clear();
            }
        }
    } else {
        statusNotice_.clear();
    }

    if (wasEnabledBeforeCapture_) {
        hook_.setEnabled(true);
        lastObservedEnabled_ = true;
    }
}

bool AppWindow::isKeyUsedElsewhere(socd::VirtualKey vk, std::size_t ignorePair, std::size_t ignoreSlot) const {
    for (std::size_t i = 0; i < config_.pairs.size(); ++i) {
        if (!(i == ignorePair && ignoreSlot == 0) && config_.pairs[i].first == vk) {
            return true;
        }
        if (!(i == ignorePair && ignoreSlot == 1) && config_.pairs[i].second == vk) {
            return true;
        }
    }
    return false;
}

void AppWindow::addTrayIcon() {
    if (trayIconAdded_ || hwnd_ == nullptr) {
        return;
    }

    trayData_ = {};
    trayData_.cbSize = sizeof(NOTIFYICONDATAW);
    trayData_.hWnd = hwnd_;
    trayData_.uID = kTrayIconId;
    trayData_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    trayData_.uCallbackMessage = kMsgTrayIcon;
    trayData_.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(trayData_.szTip, config_.enabled ? L"CS2 SOCD Utility - Active" : L"CS2 SOCD Utility - Paused");

    if (Shell_NotifyIconW(NIM_ADD, &trayData_)) {
        trayIconAdded_ = true;
    }
}

void AppWindow::removeTrayIcon() {
    if (trayIconAdded_) {
        Shell_NotifyIconW(NIM_DELETE, &trayData_);
        trayIconAdded_ = false;
    }
}

void AppWindow::updateTrayTooltip(bool enabled) {
    if (!trayIconAdded_) {
        return;
    }
    trayData_.uFlags = NIF_TIP;
    wcscpy_s(trayData_.szTip, enabled ? L"CS2 SOCD Utility - Active" : L"CS2 SOCD Utility - Paused");
    Shell_NotifyIconW(NIM_MODIFY, &trayData_);
}

void AppWindow::showTrayContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    const bool active = hook_.snapshot().enabled;
    AppendMenuW(menu, MF_STRING, kCmdTrayShow, L"Show Window");
    AppendMenuW(menu, MF_STRING, kCmdTrayToggle, active ? L"Disable SOCD" : L"Enable SOCD");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTrayExit, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);

    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void AppWindow::minimizeToTray() {
    if (captureMode_ != CaptureMode::None) {
        finishCapture(false);
    }
    minimizedToTray_ = true;
    ShowWindow(hwnd_, SW_HIDE);
}

void AppWindow::restoreFromTray() {
    minimizedToTray_ = false;
    ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void AppWindow::persistConfig() {
    socd::saveConfig(configPath_, config_);
}

} // namespace socd::ui

