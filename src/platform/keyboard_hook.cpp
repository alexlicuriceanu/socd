#include "platform/keyboard_hook.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>

namespace socd::platform {

namespace {

constexpr UINT kMsgSyncConfig = WM_APP + 1;
constexpr UINT kMsgReset = WM_APP + 2;
constexpr UINT kMsgUpdatePairs = WM_APP + 3;

constexpr ULONG_PTR kInjectedTag = 0x534F4344ULL; // "SOCD"

std::atomic<KeyboardHook*> g_activeHook{nullptr};

[[nodiscard]] constexpr bool isExtendedVirtualKey(socd::VirtualKey vk) noexcept {
    switch (vk) {
        case VK_RCONTROL:
        case VK_RMENU:
        case VK_INSERT:
        case VK_DELETE:
        case VK_HOME:
        case VK_END:
        case VK_PRIOR:
        case VK_NEXT:
        case VK_LEFT:
        case VK_UP:
        case VK_RIGHT:
        case VK_DOWN:
        case VK_DIVIDE:
        case VK_NUMLOCK:
        case VK_SNAPSHOT:
            return true;
        default:
            return false;
    }
}

template <std::size_t N>
void emitKeyBatch(const std::array<socd::KeyEvent, N>& events, std::size_t count) noexcept {
    if (count == 0) {
        return;
    }

    const std::size_t clamped = std::min(count, N);
    std::array<INPUT, N> inputs{};

    for (std::size_t i = 0; i < clamped; ++i) {
        const socd::KeyEvent& ev = events[i];
        INPUT& in = inputs[i];
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = static_cast<WORD>(ev.vk);
        in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(ev.vk, MAPVK_VK_TO_VSC));
        DWORD flags = ev.isDown ? 0u : KEYEVENTF_KEYUP;
        if (isExtendedVirtualKey(ev.vk)) {
            flags |= KEYEVENTF_EXTENDEDKEY;
        }
        in.ki.dwFlags = flags;
        in.ki.time = 0;
        in.ki.dwExtraInfo = kInjectedTag;
    }

    SendInput(static_cast<UINT>(clamped), inputs.data(), sizeof(INPUT));
}

} // namespace

static_assert(sizeof(LRESULT) == sizeof(long long), "Expected 64-bit LRESULT on x64 Windows");
static_assert(sizeof(WPARAM) == sizeof(unsigned long long), "Expected 64-bit WPARAM on x64 Windows");
static_assert(sizeof(LPARAM) == sizeof(long long), "Expected 64-bit LPARAM on x64 Windows");
static_assert(sizeof(DWORD) == sizeof(unsigned long), "Expected 32-bit DWORD on Windows");
static_assert(sizeof(BOOL) == sizeof(int), "Expected int BOOL on Windows");

KeyboardHook::KeyboardHook() noexcept
    : KeyboardHook(socd::SocdMode::LastInputPriority, kDefaultToggleHotkey) {}

KeyboardHook::KeyboardHook(socd::SocdMode initialMode, socd::VirtualKey toggleHotkey) noexcept
    : engine_(initialMode),
      desiredMode_(static_cast<std::uint8_t>(initialMode)),
      activeMode_(static_cast<std::uint8_t>(initialMode)),
      toggleHotkey_(toggleHotkey) {}

KeyboardHook::~KeyboardHook() {
    stop();
}

bool KeyboardHook::start() {
    std::lock_guard<std::mutex> lock(lifecycleMutex_);
    if (running_.load(std::memory_order_acquire)) {
        return true;
    }

    KeyboardHook* expected = nullptr;
    if (!g_activeHook.compare_exchange_strong(expected, this, std::memory_order_acq_rel)) {
        return false;
    }

    HANDLE startupEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (startupEvent == nullptr) {
        g_activeHook.store(nullptr, std::memory_order_release);
        return false;
    }

    std::atomic<bool> startupSucceeded{false};
    workerThread_ = std::thread(&KeyboardHook::workerMain, this, static_cast<void*>(startupEvent), &startupSucceeded);

    WaitForSingleObject(startupEvent, INFINITE);
    CloseHandle(startupEvent);

    if (!startupSucceeded.load(std::memory_order_acquire)) {
        if (workerThread_.joinable()) {
            workerThread_.join();
        }
        g_activeHook.store(nullptr, std::memory_order_release);
        return false;
    }

    SetConsoleCtrlHandler(&KeyboardHook::consoleCtrlHandler, TRUE);
    return true;
}

void KeyboardHook::stop() noexcept {
    std::lock_guard<std::mutex> lock(lifecycleMutex_);

    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, WM_QUIT, 0, 0);
    }

    if (workerThread_.joinable()) {
        if (std::this_thread::get_id() != workerThread_.get_id()) {
            workerThread_.join();
        } else {
            workerThread_.detach();
        }
    }

    SetConsoleCtrlHandler(&KeyboardHook::consoleCtrlHandler, FALSE);

    KeyboardHook* expected = this;
    g_activeHook.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
}

void KeyboardHook::setEnabled(bool enabled) noexcept {
    desiredEnabled_.store(enabled, std::memory_order_release);
    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgSyncConfig, 0, 0);
    } else {
        activeEnabled_.store(enabled, std::memory_order_release);
    }
}

void KeyboardHook::setMode(socd::SocdMode mode) noexcept {
    const auto raw = static_cast<std::uint8_t>(mode);
    desiredMode_.store(raw, std::memory_order_release);
    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgSyncConfig, 0, 0);
    } else {
        engine_.setMode(mode);
        activeMode_.store(raw, std::memory_order_release);
    }
}

void KeyboardHook::setToggleHotkey(socd::VirtualKey vk) noexcept {
    toggleHotkey_.store(vk, std::memory_order_release);
}

void KeyboardHook::setPairs(std::span<const socd::KeyPair> pairs) {
    const std::size_t count = std::min(pairs.size(), socd::SocdEngine::kMaxPairs);
    {
        std::lock_guard<std::mutex> lock(pairsMutex_);
        pendingPairCount_ = count;
        for (std::size_t i = 0; i < count; ++i) {
            pendingPairs_[i] = pairs[i];
        }
        pairsDirty_.store(true, std::memory_order_release);
    }

    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgUpdatePairs, 0, 0);
    } else {
        applyPendingPairsOnWorker();
    }
}

void KeyboardHook::requestReset() noexcept {
    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgReset, 0, 0);
    }
}

HookStateSnapshot KeyboardHook::snapshot() const noexcept {
    const std::uint64_t packed = keyMasks_.load(std::memory_order_acquire);
    HookStateSnapshot snap{};
    snap.physicalMask = static_cast<std::uint32_t>(packed & 0xFFFFFFFFULL);
    snap.logicalMask = static_cast<std::uint32_t>((packed >> 32) & 0xFFFFFFFFULL);
    snap.enabled = activeEnabled_.load(std::memory_order_acquire);
    snap.running = running_.load(std::memory_order_acquire);
    snap.mode = static_cast<socd::SocdMode>(activeMode_.load(std::memory_order_acquire));
    snap.toggleHotkey = toggleHotkey_.load(std::memory_order_acquire);
    return snap;
}

void KeyboardHook::workerMain(void* startupEvent, std::atomic<bool>* startupSucceeded) noexcept {
    // Elevate thread priority so UI stalls never trigger Windows' LowLevelHooksTimeout.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    // Ensure the thread message queue exists before signaling startup.
    MSG msg{};
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

    HHOOK hookHandle = SetWindowsHookExW(
        WH_KEYBOARD_LL,
        reinterpret_cast<HOOKPROC>(&KeyboardHook::lowLevelKeyboardProc),
        GetModuleHandleW(nullptr),
        0
    );

    if (hookHandle == nullptr) {
        startupSucceeded->store(false, std::memory_order_release);
        SetEvent(static_cast<HANDLE>(startupEvent));
        return;
    }

    workerThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
    activeEnabled_.store(desiredEnabled_.load(std::memory_order_acquire), std::memory_order_release);
    activeMode_.store(desiredMode_.load(std::memory_order_acquire), std::memory_order_release);
    engine_.setMode(static_cast<socd::SocdMode>(activeMode_.load(std::memory_order_relaxed)));
    toggleKeyPhysDown_ = false;
    running_.store(true, std::memory_order_release);
    publishKeyMasks();

    startupSucceeded->store(true, std::memory_order_release);
    SetEvent(static_cast<HANDLE>(startupEvent));

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_CLOSE) {
            break;
        }
        if (msg.message == kMsgSyncConfig) {
            applyPendingConfigOnWorker();
        } else if (msg.message == kMsgReset) {
            resetAndEmitOnWorker();
        } else if (msg.message == kMsgUpdatePairs) {
            applyPendingPairsOnWorker();
        }
    }

    // Unhook first so no further callbacks can interleave with final key cleanup.
    UnhookWindowsHookEx(hookHandle);
    resetAndEmitOnWorker();
    toggleKeyPhysDown_ = false;
    workerThreadId_.store(0, std::memory_order_release);
    running_.store(false, std::memory_order_release);
}

long long __stdcall KeyboardHook::lowLevelKeyboardProc(
    int nCode,
    unsigned long long wParam,
    long long lParam
) noexcept {
    if (nCode != HC_ACTION || lParam == 0) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    KeyboardHook* self = g_activeHook.load(std::memory_order_acquire);
    if (self == nullptr) {
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    }

    return self->handleKeyEvent(wParam, reinterpret_cast<const void*>(lParam));
}

long long KeyboardHook::handleKeyEvent(unsigned long long wParam, const void* kbdStruct) noexcept {
    const auto* kb = static_cast<const KBDLLHOOKSTRUCT*>(kbdStruct);

    // Ignore all injected events (including our own SendInput batches).
    if ((kb->flags & LLKHF_INJECTED) != 0) {
        return CallNextHookEx(nullptr, HC_ACTION, wParam, reinterpret_cast<LPARAM>(kb));
    }

    const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
    if (!isDown && !isUp) {
        return CallNextHookEx(nullptr, HC_ACTION, wParam, reinterpret_cast<LPARAM>(kb));
    }

    const socd::VirtualKey vk = static_cast<socd::VirtualKey>(kb->vkCode);

    // Master toggle hotkey (default F8): immediately releases all logical keys when toggled off.
    const socd::VirtualKey toggleVk = toggleHotkey_.load(std::memory_order_relaxed);
    if (toggleVk != 0 && vk == toggleVk) {
        if (isDown) {
            if (!toggleKeyPhysDown_) {
                toggleKeyPhysDown_ = true;
                const bool nextEnabled = !activeEnabled_.load(std::memory_order_relaxed);
                desiredEnabled_.store(nextEnabled, std::memory_order_release);
                activeEnabled_.store(nextEnabled, std::memory_order_release);
                if (!nextEnabled) {
                    resetAndEmitOnWorker();
                }
            }
            return 1;
        }

        if (toggleKeyPhysDown_) {
            toggleKeyPhysDown_ = false;
            return 1;
        }
        return CallNextHookEx(nullptr, HC_ACTION, wParam, reinterpret_cast<LPARAM>(kb));
    }

    // Lock-free synchronization of mode and enabled state before processing the key.
    applyPendingConfigOnWorker();

    if (!activeEnabled_.load(std::memory_order_relaxed)) {
        return CallNextHookEx(nullptr, HC_ACTION, wParam, reinterpret_cast<LPARAM>(kb));
    }

    const socd::ProcessResult res = engine_.processKeyEvent(vk, isDown);
    publishKeyMasks();

    if (!res.empty()) {
        emitKeyBatch(res.events, res.count);
    }

    if (res.suppressOriginal) {
        return 1;
    }

    return CallNextHookEx(nullptr, HC_ACTION, wParam, reinterpret_cast<LPARAM>(kb));
}

void KeyboardHook::applyPendingConfigOnWorker() noexcept {
    const auto desiredModeRaw = desiredMode_.load(std::memory_order_acquire);
    const auto currentModeRaw = activeMode_.load(std::memory_order_relaxed);
    if (desiredModeRaw != currentModeRaw) {
        resetAndEmitOnWorker();
        engine_.setMode(static_cast<socd::SocdMode>(desiredModeRaw));
        activeMode_.store(desiredModeRaw, std::memory_order_release);
    }

    const bool desiredEn = desiredEnabled_.load(std::memory_order_acquire);
    const bool currentEn = activeEnabled_.load(std::memory_order_relaxed);
    if (desiredEn != currentEn) {
        activeEnabled_.store(desiredEn, std::memory_order_release);
        if (!desiredEn) {
            resetAndEmitOnWorker();
        }
    }
}

void KeyboardHook::applyPendingPairsOnWorker() noexcept {
    if (!pairsDirty_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    resetAndEmitOnWorker();
    engine_.clearPairs();

    std::lock_guard<std::mutex> lock(pairsMutex_);
    for (std::size_t i = 0; i < pendingPairCount_; ++i) {
        engine_.addPair(pendingPairs_[i]);
    }
    publishKeyMasks();
}

void KeyboardHook::resetAndEmitOnWorker() noexcept {
    const socd::ResetResult res = engine_.reset();
    publishKeyMasks();
    if (!res.empty()) {
        emitKeyBatch(res.events, res.count);
    }
}

void KeyboardHook::publishKeyMasks() noexcept {
    std::uint32_t physMask = 0;
    std::uint32_t logiMask = 0;

    const std::size_t count = engine_.pairCount();
    for (std::size_t i = 0; i < count && i < 16; ++i) {
        const socd::KeyPair pair = engine_.getPair(i);
        const std::size_t baseBit = i * 2;
        if (engine_.isPhysicallyDown(pair.first)) {
            physMask |= (1u << baseBit);
        }
        if (engine_.isPhysicallyDown(pair.second)) {
            physMask |= (1u << (baseBit + 1));
        }
        if (engine_.isLogicallyDown(pair.first)) {
            logiMask |= (1u << baseBit);
        }
        if (engine_.isLogicallyDown(pair.second)) {
            logiMask |= (1u << (baseBit + 1));
        }
    }

    const std::uint64_t packed =
        static_cast<std::uint64_t>(physMask) |
        (static_cast<std::uint64_t>(logiMask) << 32);
    keyMasks_.store(packed, std::memory_order_release);
}

int __stdcall KeyboardHook::consoleCtrlHandler(unsigned long ctrlType) noexcept {
    switch (ctrlType) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_LOGOFF_EVENT:
        case CTRL_SHUTDOWN_EVENT: {
            KeyboardHook* active = g_activeHook.load(std::memory_order_acquire);
            if (active != nullptr) {
                active->stop();
            }
            return FALSE; // Allow default termination after clean hook shutdown and key release.
        }
        default:
            return FALSE;
    }
}

} // namespace socd::platform

