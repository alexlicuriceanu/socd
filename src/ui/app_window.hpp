#pragma once

#include "core/config.hpp"
#include "platform/keyboard_hook.hpp"

#include <cstddef>
#include <cstdint>
#include <array>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <shellapi.h>
#include <windows.h>

namespace socd::ui {

class AppWindow {
public:
    AppWindow(
        socd::platform::KeyboardHook& hook,
        socd::AppConfig config,
        std::filesystem::path configPath
    );
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    [[nodiscard]] bool initialize(HINSTANCE instance);
    int run();

private:
    enum class CaptureMode : std::uint8_t {
        None,
        PairKey,
        ToggleHotkey,
    };

    enum class ProfileTemplate : std::uint8_t {
        None,
        Default,
        Cs2,
    };

    enum class ActivePage : std::uint8_t {
        Main,
        ProfileEditor,
        Settings,
    };

    struct RunningProcessInfo {
        std::string exeName;
        std::wstring fullPath;
    };

    static LRESULT WINAPI wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool createDeviceD3D(HWND hWnd);
    void cleanupDeviceD3D();
    void createRenderTarget();
    void cleanupRenderTarget();

    void applyDarkTheme();
    void rebuildFontsForDpi();
    void renderFrame();
    void renderProfilePanel(const socd::platform::HookStateSnapshot& snap);
    void renderProfileEditorPanel();
    void renderAppSettingsPanel();
    void renderMasterTogglePanel(const socd::platform::HookStateSnapshot& snap);
    void renderSettingsPanel(const socd::platform::HookStateSnapshot& snap);
    void renderVisualizer(const socd::platform::HookStateSnapshot& snap);

    void beginCapture(CaptureMode mode, std::size_t pairIndex = 0, std::size_t slot = 0);
    void finishCapture(bool apply, socd::VirtualKey capturedVk = 0);
    bool isKeyUsedElsewhere(socd::VirtualKey vk, std::size_t ignorePair, std::size_t ignoreSlot) const;

    void addTrayIcon();
    void removeTrayIcon();
    void updateTrayTooltip(bool enabled);
    void showTrayContextMenu();
    void minimizeToTray();
    void restoreFromTray();

    void persistConfig();
    [[nodiscard]] bool hasSingleSelectedProfile() const noexcept;
    [[nodiscard]] float sc(float px) const noexcept;
    [[nodiscard]] ID3D11ShaderResourceView* getOrLoadProcessIcon(const RunningProcessInfo& proc);
    [[nodiscard]] ID3D11ShaderResourceView* getOrLoadAssetIcon(const std::string& iconRelPath);
    void clearProcessIcons();
    void clearAssetIcons();

    socd::platform::KeyboardHook& hook_;
    socd::AppConfig config_;
    std::filesystem::path configPath_;

    HINSTANCE instance_{nullptr};
    HWND hwnd_{nullptr};
    ID3D11Device* device_{nullptr};
    ID3D11DeviceContext* deviceContext_{nullptr};
    IDXGISwapChain* swapChain_{nullptr};
    ID3D11RenderTargetView* mainRenderTargetView_{nullptr};

    NOTIFYICONDATAW trayData_{};
    bool trayIconAdded_{false};
    bool minimizedToTray_{false};
    bool imguiInitialized_{false};
    UINT pendingResizeWidth_{0};
    UINT pendingResizeHeight_{0};
    float dpiScale_{1.0f};
    bool pendingDpiRebuild_{false};

    // Interactive key-capture state.
    CaptureMode captureMode_{CaptureMode::None};
    std::size_t capturePairIndex_{0};
    std::size_t captureSlot_{0};
    bool wasEnabledBeforeCapture_{false};
    std::string statusNotice_;

    // Track last observed hook enabled state to keep config and tray tooltip in sync.
    bool lastObservedEnabled_{true};

    // Active full-window page & inline Profile Editor state.
    ActivePage activePage_{ActivePage::Main};
    bool profileEditorIsEdit_{false};
    bool newProfileGlobal_{false};
    ProfileTemplate selectedTemplate_{ProfileTemplate::None};
    std::size_t editingProfileIndex_{0};
    std::array<char, 64> newProfileName_{};
    std::array<char, 128> newProfileExe_{};
    std::array<char, 64> processFilter_{};
    std::vector<RunningProcessInfo> runningProcesses_;
    std::unordered_map<std::string, ID3D11ShaderResourceView*> processIcons_;
    std::unordered_map<std::string, ID3D11ShaderResourceView*> templateIcons_;
    std::unordered_set<std::size_t> selectedProfiles_;
};

} // namespace socd::ui

