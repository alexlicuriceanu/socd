#include "core/config.hpp"
#include "platform/keyboard_hook.hpp"
#include "ui/app_window.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>

namespace {

std::filesystem::path getConfigPath() {
    wchar_t exePath[MAX_PATH]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(exePath).parent_path() / L"config.json";
    }
    return std::filesystem::path(L"config.json");
}

} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    const std::filesystem::path configPath = getConfigPath();
    const socd::AppConfig config = socd::loadConfig(configPath);

    socd::platform::KeyboardHook hook(config.mode, config.toggleHotkey);
    hook.setPairs(config.pairs);
    hook.setActivationDelayMs(config.activationDelayMinMs, config.activationDelayMaxMs);
    hook.setReleaseDelayMs(config.releaseDelayMinMs, config.releaseDelayMaxMs);
    hook.setCounterStrafeConfig(config.counterStrafe);
    hook.setBhopConfig(config.bhop);
    hook.setEnabled(config.enabled);

    if (!hook.start()) {
        MessageBoxW(
            nullptr,
            L"Failed to install the low-level keyboard hook.",
            L"CS2 SOCD Utility",
            MB_OK | MB_ICONERROR
        );
        return 1;
    }

    socd::ui::AppWindow window(hook, config, configPath);
    if (!window.initialize(hInstance)) {
        hook.stop();
        MessageBoxW(
            nullptr,
            L"Failed to initialize the DirectX 11 application window.",
            L"CS2 SOCD Utility",
            MB_OK | MB_ICONERROR
        );
        return 1;
    }

    const int exitCode = window.run();
    hook.stop();
    return exitCode;
}