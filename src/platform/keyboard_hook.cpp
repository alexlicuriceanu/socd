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
constexpr UINT kMsgUpdateCounterStrafe = WM_APP + 4;
constexpr UINT kMsgUpdateBhop = WM_APP + 5;

constexpr DWORD kCreateWaitableTimerHighResolution = 0x00000002u;
constexpr std::uint32_t kMaxActivationDelayMs = 1000;
constexpr std::uint32_t kMaxReleaseDelayMs = 100;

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

[[nodiscard]] HWND resolveForegroundTargetWindow() noexcept {
    const HWND fg = GetForegroundWindow();
    if (fg == nullptr) {
        return nullptr;
    }

    const DWORD fgThreadId = GetWindowThreadProcessId(fg, nullptr);
    if (fgThreadId != 0) {
        GUITHREADINFO gti{};
        gti.cbSize = sizeof(GUITHREADINFO);
        if (GetGUIThreadInfo(fgThreadId, &gti) != FALSE && gti.hwndFocus != nullptr) {
            return gti.hwndFocus;
        }
    }

    return fg;
}

[[nodiscard]] LPARAM buildKeyMessageLParam(socd::VirtualKey vk, bool isDown) noexcept {
    const UINT scanCode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) & 0xFFu;
    LPARAM lParam = 1; // Repeat count = 1 (bits 0..15).
    lParam |= static_cast<LPARAM>(scanCode) << 16; // Scan code (bits 16..23).
    if (isExtendedVirtualKey(vk)) {
        lParam |= (static_cast<LPARAM>(1) << 24); // Extended key flag (bit 24).
    }
    if (!isDown) {
        lParam |= (static_cast<LPARAM>(1) << 30); // Previous key state = 1 (bit 30).
        lParam |= (static_cast<LPARAM>(1) << 31); // Transition state = 1 (bit 31).
    }
    return lParam;
}

template <std::size_t N>
void emitKeyBatch(const std::array<socd::KeyEvent, N>& events, std::size_t count) noexcept {
    if (count == 0) {
        return;
    }

    const HWND target = resolveForegroundTargetWindow();
    if (target == nullptr) {
        return;
    }

    const std::size_t clamped = std::min(count, N);
    for (std::size_t i = 0; i < clamped; ++i) {
        const socd::KeyEvent& ev = events[i];
        const UINT msg = ev.isDown ? WM_KEYDOWN : WM_KEYUP;
        const WPARAM wParam = static_cast<WPARAM>(ev.vk);
        const LPARAM lParam = buildKeyMessageLParam(ev.vk, ev.isDown);
        PostMessageW(target, msg, wParam, lParam);
    }
}

void emitMouseWheelDown() noexcept {
    // Games using Raw Input (e.g. CS2 / SDL3) ignore posted WM_MOUSEWHEEL messages during gameplay,
    // so mouse wheel notches must be injected via SendInput to generate WM_INPUT mouse wheel events.
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.mouseData = static_cast<DWORD>(-WHEEL_DELTA);
    in.mi.dwFlags = MOUSEEVENTF_WHEEL;
    in.mi.time = 0;
    in.mi.dwExtraInfo = 0;
    SendInput(1, &in, sizeof(INPUT));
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

void KeyboardHook::setActivationDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept {
    minMs = std::min(minMs, kMaxActivationDelayMs);
    maxMs = std::min(maxMs, kMaxActivationDelayMs);
    if (minMs > maxMs) {
        std::swap(minMs, maxMs);
    }
    const std::uint64_t packed =
        static_cast<std::uint64_t>(minMs) |
        (static_cast<std::uint64_t>(maxMs) << 32);
    activationDelayRange_.store(packed, std::memory_order_release);
}

void KeyboardHook::setReleaseDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept {
    minMs = std::min(minMs, kMaxReleaseDelayMs);
    maxMs = std::min(maxMs, kMaxReleaseDelayMs);
    if (minMs > maxMs) {
        std::swap(minMs, maxMs);
    }
    const std::uint64_t packed =
        static_cast<std::uint64_t>(minMs) |
        (static_cast<std::uint64_t>(maxMs) << 32);
    releaseDelayRange_.store(packed, std::memory_order_release);
}

void KeyboardHook::setCounterStrafeConfig(const socd::CounterStrafeConfig& cfg) {
    {
        std::lock_guard<std::mutex> lock(counterStrafeMutex_);
        pendingCounterStrafe_ = cfg;
        counterStrafeDirty_.store(true, std::memory_order_release);
    }
    counterStrafeEnabled_.store(cfg.enabled, std::memory_order_release);

    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgUpdateCounterStrafe, 0, 0);
    } else {
        applyPendingCounterStrafeOnWorker();
    }
}

void KeyboardHook::setBhopConfig(const socd::BhopConfig& cfg) {
    {
        std::lock_guard<std::mutex> lock(bhopMutex_);
        pendingBhop_ = cfg;
        bhopDirty_.store(true, std::memory_order_release);
    }
    bhopEnabled_.store(cfg.enabled, std::memory_order_release);

    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgUpdateBhop, 0, 0);
    } else {
        applyPendingBhopOnWorker();
    }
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
    const std::uint64_t delayPacked = activationDelayRange_.load(std::memory_order_acquire);
    const std::uint64_t releasePacked = releaseDelayRange_.load(std::memory_order_acquire);
    HookStateSnapshot snap{};
    snap.physicalMask = static_cast<std::uint32_t>(packed & 0xFFFFFFFFULL);
    snap.logicalMask = static_cast<std::uint32_t>((packed >> 32) & 0xFFFFFFFFULL);
    snap.enabled = activeEnabled_.load(std::memory_order_acquire);
    snap.counterStrafeEnabled = counterStrafeEnabled_.load(std::memory_order_acquire);
    snap.bhopEnabled = bhopEnabled_.load(std::memory_order_acquire);
    const std::uint8_t bhopBits = bhopStateBits_.load(std::memory_order_acquire);
    snap.bhopTriggerHeld = (bhopBits & 0x01u) != 0u;
    snap.bhopPulseActive = (bhopBits & 0x02u) != 0u;
    snap.bhopLastDeltaMs = bhopLastDeltaMs_.load(std::memory_order_acquire);
    snap.bhopPulseCount = bhopPulseCount_.load(std::memory_order_acquire);
    snap.running = running_.load(std::memory_order_acquire);
    snap.mode = static_cast<socd::SocdMode>(activeMode_.load(std::memory_order_acquire));
    snap.toggleHotkey = toggleHotkey_.load(std::memory_order_acquire);
    snap.activationDelayMinMs = static_cast<std::uint32_t>(delayPacked & 0xFFFFFFFFULL);
    snap.activationDelayMaxMs = static_cast<std::uint32_t>((delayPacked >> 32) & 0xFFFFFFFFULL);
    snap.releaseDelayMinMs = static_cast<std::uint32_t>(releasePacked & 0xFFFFFFFFULL);
    snap.releaseDelayMaxMs = static_cast<std::uint32_t>((releasePacked >> 32) & 0xFFFFFFFFULL);
    return snap;
}

void KeyboardHook::workerMain(void* startupEvent, std::atomic<bool>* startupSucceeded) noexcept {
    // Elevate thread priority so UI stalls never trigger Windows' LowLevelHooksTimeout.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpcFrequency_ = (freq.QuadPart > 0) ? freq.QuadPart : 1;

    LARGE_INTEGER seedCounter{};
    QueryPerformanceCounter(&seedCounter);
    rngState_ = static_cast<std::uint64_t>(seedCounter.QuadPart) ^
                (static_cast<std::uint64_t>(GetCurrentThreadId()) << 32) ^
                GetTickCount64();
    if (rngState_ == 0) {
        rngState_ = 0x9E3779B97F4A7C15ULL;
    }

    HANDLE timerHandle = CreateWaitableTimerExW(
        nullptr,
        nullptr,
        kCreateWaitableTimerHighResolution,
        TIMER_ALL_ACCESS
    );
    if (timerHandle == nullptr) {
        timerHandle = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    timerHandle_ = static_cast<void*>(timerHandle);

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
        timerHandle_ = nullptr;
        if (timerHandle != nullptr) {
            CloseHandle(timerHandle);
        }
        startupSucceeded->store(false, std::memory_order_release);
        SetEvent(static_cast<HANDLE>(startupEvent));
        return;
    }

    workerThreadId_.store(GetCurrentThreadId(), std::memory_order_release);
    activeEnabled_.store(desiredEnabled_.load(std::memory_order_acquire), std::memory_order_release);
    activeMode_.store(desiredMode_.load(std::memory_order_acquire), std::memory_order_release);
    engine_.setMode(static_cast<socd::SocdMode>(activeMode_.load(std::memory_order_relaxed)));
    toggleKeyPhysDown_ = false;
    clearAllPendingKeys();
    running_.store(true, std::memory_order_release);
    publishKeyMasks();

    startupSucceeded->store(true, std::memory_order_release);
    SetEvent(static_cast<HANDLE>(startupEvent));

    bool keepRunning = true;
    while (keepRunning) {
        const DWORD waitResult = (timerHandle != nullptr)
            ? MsgWaitForMultipleObjectsEx(1, &timerHandle, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE)
            : MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);

        if (waitResult == WAIT_FAILED) {
            break;
        }

        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT || msg.message == WM_CLOSE) {
                keepRunning = false;
                break;
            }
            if (msg.message == kMsgSyncConfig) {
                applyPendingConfigOnWorker();
            } else if (msg.message == kMsgReset) {
                resetAndEmitOnWorker();
            } else if (msg.message == kMsgUpdatePairs) {
                applyPendingPairsOnWorker();
            } else if (msg.message == kMsgUpdateCounterStrafe) {
                applyPendingCounterStrafeOnWorker();
            } else if (msg.message == kMsgUpdateBhop) {
                applyPendingBhopOnWorker();
            }
        }

        if (!keepRunning) {
            break;
        }

        flushDuePendingEvents();
        if (timerHandle != nullptr) {
            armTimerForNextPending(static_cast<void*>(timerHandle));
        }
    }

    // Unhook first so no further callbacks can interleave with final key cleanup.
    UnhookWindowsHookEx(hookHandle);
    resetAndEmitOnWorker();
    toggleKeyPhysDown_ = false;
    workerThreadId_.store(0, std::memory_order_release);
    running_.store(false, std::memory_order_release);

    timerHandle_ = nullptr;
    if (timerHandle != nullptr) {
        CloseHandle(timerHandle);
    }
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

    // Ignore externally injected low-level keyboard events.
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

    const bool socdActive = activeEnabled_.load(std::memory_order_relaxed);
    const std::int64_t nowUs = nowMicroseconds();

    // Separate auto counter-strafe engine processes events independently of SOCD.
    const socd::CounterStrafeConfig& csCfg = counterStrafeEngine_.config();
    const std::int32_t jitterOffset = nextBellJitterMs(csCfg.jitterMs);
    const std::uint32_t transitionDelay = nextBellDelayMs(csCfg.transitionDelayMinMs, csCfg.transitionDelayMaxMs);
    const std::int32_t minHoldJitter = nextBellJitterMs(csCfg.minHoldJitterMs);
    const socd::CounterStrafeResult csRes = counterStrafeEngine_.processKeyEvent(
        vk, isDown, nowUs, jitterOffset, transitionDelay, minHoldJitter
    );

    // Separate bhop engine processes its trigger key independently.
    const bool wasBhopHeld = bhopEngine_.isTriggerHeld();
    const std::int32_t bhopJitter = nextRandomJitterMs(bhopEngine_.config().jitterMs);
    const socd::BhopResult bhopRes = bhopEngine_.processKeyEvent(vk, isDown, nowUs, bhopJitter);
    if (wasBhopHeld && !bhopEngine_.isTriggerHeld()) {
        lastBhopJumpDownUs_ = 0;
    } else if (!wasBhopHeld && bhopEngine_.isTriggerHeld()) {
        lastBhopJumpDownUs_ = 0;
        bhopLastDeltaMs_.store(0, std::memory_order_release);
        bhopPulseCount_.store(0, std::memory_order_release);
    }

    bool cancelledPendingOnRelease = false;
    bool flushedPendingUpOnRelease = false;
    socd::ProcessResult socdRes{};

    if (socdActive) {
        if (!isDown) {
            cancelledPendingOnRelease = cancelPendingKey(vk, true);
            flushedPendingUpOnRelease = cancelPendingKey(vk, false);
        }
        socdRes = engine_.processKeyEvent(vk, isDown);
    }

    if (flushedPendingUpOnRelease) {
        const std::array<socd::KeyEvent, 1> upEv = {{socd::KeyEvent{vk, false}}};
        emitKeyBatch(upEv, 1);
    }

    if (!csRes.empty()) {
        emitKeyBatch(csRes.events, csRes.count);
    }
    if (!bhopRes.empty()) {
        emitBhopResultOnWorker(bhopRes, nowUs);
    }

    if (socdActive && !socdRes.empty()) {
        const std::uint64_t delayPacked = activationDelayRange_.load(std::memory_order_acquire);
        const auto minDelayMs = static_cast<std::uint32_t>(delayPacked & 0xFFFFFFFFULL);
        const auto maxDelayMs = static_cast<std::uint32_t>((delayPacked >> 32) & 0xFFFFFFFFULL);

        const std::uint64_t releasePacked = releaseDelayRange_.load(std::memory_order_acquire);
        const auto minReleaseMs = static_cast<std::uint32_t>(releasePacked & 0xFFFFFFFFULL);
        const auto maxReleaseMs = static_cast<std::uint32_t>((releasePacked >> 32) & 0xFFFFFFFFULL);

        if (maxDelayMs == 0 && maxReleaseMs == 0) {
            for (std::size_t i = 0; i < socdRes.count; ++i) {
                cancelPendingKey(socdRes.events[i].vk, true);
                cancelPendingKey(socdRes.events[i].vk, false);
            }
            emitKeyBatch(socdRes.events, socdRes.count);
        } else {
            std::array<socd::KeyEvent, socd::ProcessResult::kMaxEvents> immediateEvents{};
            std::size_t immediateCount = 0;

            for (std::size_t i = 0; i < socdRes.count; ++i) {
                const socd::KeyEvent& ev = socdRes.events[i];
                if (!ev.isDown) {
                    const bool wasPendingDown = cancelPendingKey(ev.vk, true);
                    if (!wasPendingDown) {
                        const std::uint32_t releaseMs = nextBellDelayMs(minReleaseMs, maxReleaseMs);
                        if (releaseMs == 0) {
                            cancelPendingKey(ev.vk, false);
                            immediateEvents[immediateCount++] = ev;
                        } else {
                            scheduleDelayedKeyEvent(ev.vk, false, releaseMs);
                        }
                    }
                } else {
                    const bool wasPendingUp = cancelPendingKey(ev.vk, false);
                    if (!wasPendingUp) {
                        const std::uint32_t delayMs = nextBellDelayMs(minDelayMs, maxDelayMs);
                        if (delayMs == 0) {
                            cancelPendingKey(ev.vk, true);
                            immediateEvents[immediateCount++] = ev;
                        } else {
                            scheduleDelayedKeyEvent(ev.vk, true, delayMs);
                        }
                    }
                }
            }

            if (immediateCount > 0) {
                emitKeyBatch(immediateEvents, immediateCount);
            }
        }
    }

    publishKeyMasks();

    // Immediately arm the waitable timer so deadlines fire even if MsgWaitForMultipleObjectsEx
    // dispatched this hook callback internally without returning to the message loop.
    if (timerHandle_ != nullptr) {
        armTimerForNextPending(timerHandle_);
    }

    if (socdRes.suppressOriginal ||
        csRes.suppressOriginal ||
        bhopRes.suppressOriginal ||
        (cancelledPendingOnRelease && socdRes.empty())) {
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

    std::array<socd::KeyPair, socd::SocdEngine::kMaxPairs> localPairs{};
    std::size_t localCount = 0;
    {
        std::lock_guard<std::mutex> lock(pairsMutex_);
        localCount = pendingPairCount_;
        for (std::size_t i = 0; i < localCount; ++i) {
            localPairs[i] = pendingPairs_[i];
        }
    }

    for (std::size_t i = 0; i < localCount; ++i) {
        engine_.addPair(localPairs[i]);
    }
    counterStrafeEngine_.setPairs(std::span<const socd::KeyPair>(localPairs.data(), localCount));
    publishKeyMasks();
}

void KeyboardHook::applyPendingCounterStrafeOnWorker() noexcept {
    if (!counterStrafeDirty_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    socd::CounterStrafeConfig cfg{};
    {
        std::lock_guard<std::mutex> lock(counterStrafeMutex_);
        cfg = pendingCounterStrafe_;
    }

    if (!cfg.enabled) {
        const socd::ResetResult csReset = counterStrafeEngine_.reset();
        if (!csReset.empty()) {
            emitKeyBatch(csReset.events, csReset.count);
        }
    }
    counterStrafeEngine_.setConfig(cfg);
    counterStrafeEnabled_.store(counterStrafeEngine_.config().enabled, std::memory_order_release);
    publishKeyMasks();
}

void KeyboardHook::applyPendingBhopOnWorker() noexcept {
    if (!bhopDirty_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    socd::BhopConfig cfg{};
    {
        std::lock_guard<std::mutex> lock(bhopMutex_);
        cfg = pendingBhop_;
    }

    if (!cfg.enabled ||
        cfg.triggerKey != bhopEngine_.config().triggerKey ||
        cfg.useMouseWheel != bhopEngine_.config().useMouseWheel) {
        const bool wasWheel = bhopEngine_.config().useMouseWheel;
        const socd::ResetResult bhopReset = bhopEngine_.reset();
        lastBhopJumpDownUs_ = 0;
        if (!wasWheel && !bhopReset.empty()) {
            emitKeyBatch(bhopReset.events, bhopReset.count);
        }
    }
    bhopEngine_.setConfig(cfg);
    bhopEnabled_.store(bhopEngine_.config().enabled, std::memory_order_release);
    publishKeyMasks();
}

void KeyboardHook::emitBhopResultOnWorker(const socd::BhopResult& res, std::int64_t nowUs) noexcept {
    const bool useWheel = bhopEngine_.config().useMouseWheel;

    for (std::size_t i = 0; i < res.count; ++i) {
        if (res.events[i].isDown) {
            if (lastBhopJumpDownUs_ > 0 && nowUs >= lastBhopJumpDownUs_) {
                const auto dtMs = static_cast<std::uint32_t>((nowUs - lastBhopJumpDownUs_) / 1000LL);
                bhopLastDeltaMs_.store(dtMs, std::memory_order_release);
            }
            lastBhopJumpDownUs_ = nowUs;
            bhopPulseCount_.fetch_add(1u, std::memory_order_release);
        }
    }

    if (useWheel) {
        for (std::size_t i = 0; i < res.count; ++i) {
            if (res.events[i].isDown) {
                emitMouseWheelDown();
            }
        }
    } else {
        emitKeyBatch(res.events, res.count);
    }
}

void KeyboardHook::resetAndEmitOnWorker() noexcept {
    std::array<socd::KeyEvent, kMaxPendingActivations> pendingUps{};
    std::size_t pendingUpCount = 0;
    for (const PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && !entry.isDown) {
            pendingUps[pendingUpCount++] = socd::KeyEvent{entry.vk, false};
        }
    }
    clearAllPendingKeys();
    const bool wasWheel = bhopEngine_.config().useMouseWheel;
    const socd::ResetResult socdReset = engine_.reset();
    const socd::ResetResult csReset = counterStrafeEngine_.reset();
    const socd::ResetResult bhopReset = bhopEngine_.reset();
    lastBhopJumpDownUs_ = 0;
    publishKeyMasks();

    if (pendingUpCount > 0) {
        emitKeyBatch(pendingUps, pendingUpCount);
    }
    if (!socdReset.empty()) {
        emitKeyBatch(socdReset.events, socdReset.count);
    }
    if (!csReset.empty()) {
        emitKeyBatch(csReset.events, csReset.count);
    }
    if (!wasWheel && !bhopReset.empty()) {
        emitKeyBatch(bhopReset.events, bhopReset.count);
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
        if ((engine_.isLogicallyDown(pair.first) && !isKeyPending(pair.first, true)) ||
            isKeyPending(pair.first, false) ||
            counterStrafeEngine_.isTapActive(pair.first)) {
            logiMask |= (1u << baseBit);
        }
        if ((engine_.isLogicallyDown(pair.second) && !isKeyPending(pair.second, true)) ||
            isKeyPending(pair.second, false) ||
            counterStrafeEngine_.isTapActive(pair.second)) {
            logiMask |= (1u << (baseBit + 1));
        }
    }

    const std::uint64_t packed =
        static_cast<std::uint64_t>(physMask) |
        (static_cast<std::uint64_t>(logiMask) << 32);
    keyMasks_.store(packed, std::memory_order_release);

    const std::uint8_t bhopBits =
        (bhopEngine_.isTriggerHeld() ? 0x01u : 0x00u) |
        (bhopEngine_.isPulseActive() ? 0x02u : 0x00u);
    bhopStateBits_.store(bhopBits, std::memory_order_release);
}

std::int64_t KeyboardHook::nowMicroseconds() const noexcept {
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    const std::int64_t qpc = counter.QuadPart;
    const std::int64_t wholeSeconds = qpc / qpcFrequency_;
    const std::int64_t remTicks = qpc % qpcFrequency_;
    return wholeSeconds * 1000000LL + (remTicks * 1000000LL) / qpcFrequency_;
}

std::uint32_t KeyboardHook::nextRandomDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept {
    if (maxMs <= minMs) {
        return minMs;
    }

    // XorShift64* (lock-free, allocation-free).
    std::uint64_t x = rngState_;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rngState_ = x;
    const std::uint64_t rnd = x * 2685821657736338717ULL;

    const std::uint64_t span = static_cast<std::uint64_t>(maxMs - minMs) + 1ULL;
    return minMs + static_cast<std::uint32_t>(rnd % span);
}

std::int32_t KeyboardHook::nextRandomJitterMs(std::uint32_t maxJitterMs) noexcept {
    if (maxJitterMs == 0) {
        return 0;
    }
    const std::uint32_t range = maxJitterMs * 2u;
    const std::uint32_t offset = nextRandomDelayMs(0u, range);
    return static_cast<std::int32_t>(offset) - static_cast<std::int32_t>(maxJitterMs);
}

std::uint32_t KeyboardHook::nextBellDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept {
    if (maxMs <= minMs) {
        return minMs;
    }
    // Average 3 uniform samples (Irwin-Hall approximation) so values cluster near the midpoint.
    const std::uint32_t a = nextRandomDelayMs(minMs, maxMs);
    const std::uint32_t b = nextRandomDelayMs(minMs, maxMs);
    const std::uint32_t c = nextRandomDelayMs(minMs, maxMs);
    return (a + b + c + 1u) / 3u;
}

std::int32_t KeyboardHook::nextBellJitterMs(std::uint32_t maxJitterMs) noexcept {
    if (maxJitterMs == 0) {
        return 0;
    }
    const std::uint32_t offset = nextBellDelayMs(0u, maxJitterMs * 2u);
    return static_cast<std::int32_t>(offset) - static_cast<std::int32_t>(maxJitterMs);
}

void KeyboardHook::scheduleDelayedKeyEvent(socd::VirtualKey vk, bool isDown, std::uint32_t delayMs) noexcept {
    const std::int64_t dueUs = nowMicroseconds() + static_cast<std::int64_t>(delayMs) * 1000LL;

    // Update existing pending entry for this key if present.
    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.vk == vk) {
            entry.dueUs = dueUs;
            entry.isDown = isDown;
            return;
        }
    }

    // Otherwise claim the first free slot.
    for (PendingKeyActivation& entry : pendingActivations_) {
        if (!entry.active) {
            entry.vk = vk;
            entry.dueUs = dueUs;
            entry.isDown = isDown;
            entry.active = true;
            return;
        }
    }
}

bool KeyboardHook::cancelPendingKey(socd::VirtualKey vk, bool isDown) noexcept {
    bool cancelled = false;
    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.vk == vk && entry.isDown == isDown) {
            entry.active = false;
            entry.vk = 0;
            entry.dueUs = 0;
            entry.isDown = true;
            cancelled = true;
        }
    }
    return cancelled;
}

bool KeyboardHook::isKeyPending(socd::VirtualKey vk, bool isDown) const noexcept {
    for (const PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.vk == vk && entry.isDown == isDown) {
            return true;
        }
    }
    return false;
}

void KeyboardHook::clearAllPendingKeys() noexcept {
    for (PendingKeyActivation& entry : pendingActivations_) {
        entry.active = false;
        entry.vk = 0;
        entry.dueUs = 0;
        entry.isDown = true;
    }
}

void KeyboardHook::flushDuePendingEvents() noexcept {
    const std::int64_t nowUs = nowMicroseconds();
    std::array<socd::KeyEvent, kMaxPendingActivations> dueEvents{};
    std::size_t dueCount = 0;

    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.dueUs <= nowUs) {
            dueEvents[dueCount++] = socd::KeyEvent{entry.vk, entry.isDown};
            entry.active = false;
            entry.vk = 0;
            entry.dueUs = 0;
            entry.isDown = true;
        }
    }

    const socd::ResetResult expiredTaps = counterStrafeEngine_.pollExpiredTaps(nowUs);
    const std::int32_t bhopJitter = nextRandomJitterMs(bhopEngine_.config().jitterMs);
    const socd::BhopResult bhopPoll = bhopEngine_.poll(nowUs, bhopJitter);
    bool emitted = false;

    if (dueCount > 0) {
        emitKeyBatch(dueEvents, dueCount);
        emitted = true;
    }
    if (!expiredTaps.empty()) {
        emitKeyBatch(expiredTaps.events, expiredTaps.count);
        emitted = true;
    }
    if (!bhopPoll.empty()) {
        emitBhopResultOnWorker(bhopPoll, nowUs);
        emitted = true;
    }
    if (emitted) {
        publishKeyMasks();
    }
}

void KeyboardHook::armTimerForNextPending(void* timerHandle) noexcept {
    auto handle = static_cast<HANDLE>(timerHandle);
    bool hasPending = false;
    std::int64_t earliestDueUs = 0;

    for (const PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active) {
            if (!hasPending || entry.dueUs < earliestDueUs) {
                earliestDueUs = entry.dueUs;
                hasPending = true;
            }
        }
    }

    const std::int64_t nextTapUs = counterStrafeEngine_.nextTapDeadlineUs();
    if (nextTapUs > 0 && (!hasPending || nextTapUs < earliestDueUs)) {
        earliestDueUs = nextTapUs;
        hasPending = true;
    }

    const std::int64_t nextBhopUs = bhopEngine_.nextDeadlineUs();
    if (nextBhopUs > 0 && (!hasPending || nextBhopUs < earliestDueUs)) {
        earliestDueUs = nextBhopUs;
        hasPending = true;
    }

    if (!hasPending) {
        CancelWaitableTimer(handle);
        return;
    }

    const std::int64_t nowUs = nowMicroseconds();
    const std::int64_t remainingUs = std::max<std::int64_t>(100, earliestDueUs - nowUs);
    LARGE_INTEGER dueTime{};
    dueTime.QuadPart = -(remainingUs * 10LL); // Negative = relative 100-nanosecond intervals.
    SetWaitableTimer(handle, &dueTime, 0, nullptr, nullptr, FALSE);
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

