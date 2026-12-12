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

constexpr ULONG_PTR kInjectedTag = 0x534F4344ULL; // "SOCD"
constexpr DWORD kCreateWaitableTimerHighResolution = 0x00000002u;
constexpr std::uint32_t kMaxActivationDelayMs = 1000;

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
    HookStateSnapshot snap{};
    snap.physicalMask = static_cast<std::uint32_t>(packed & 0xFFFFFFFFULL);
    snap.logicalMask = static_cast<std::uint32_t>((packed >> 32) & 0xFFFFFFFFULL);
    snap.enabled = activeEnabled_.load(std::memory_order_acquire);
    snap.counterStrafeEnabled = counterStrafeEnabled_.load(std::memory_order_acquire);
    snap.running = running_.load(std::memory_order_acquire);
    snap.mode = static_cast<socd::SocdMode>(activeMode_.load(std::memory_order_acquire));
    snap.toggleHotkey = toggleHotkey_.load(std::memory_order_acquire);
    snap.activationDelayMinMs = static_cast<std::uint32_t>(delayPacked & 0xFFFFFFFFULL);
    snap.activationDelayMaxMs = static_cast<std::uint32_t>((delayPacked >> 32) & 0xFFFFFFFFULL);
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
            ? MsgWaitForMultipleObjects(1, &timerHandle, FALSE, INFINITE, QS_ALLINPUT)
            : MsgWaitForMultipleObjects(0, nullptr, FALSE, INFINITE, QS_ALLINPUT);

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

    const bool socdActive = activeEnabled_.load(std::memory_order_relaxed);
    const std::int64_t nowUs = nowMicroseconds();

    // Separate auto counter-strafe engine processes events independently of SOCD.
    const std::int32_t jitterOffset = nextRandomJitterMs(counterStrafeEngine_.config().jitterMs);
    const socd::CounterStrafeResult csRes = counterStrafeEngine_.processKeyEvent(vk, isDown, nowUs, jitterOffset);

    bool cancelledPendingOnRelease = false;
    socd::ProcessResult socdRes{};

    if (socdActive) {
        if (!isDown) {
            cancelledPendingOnRelease = cancelPendingKey(vk);
        }
        socdRes = engine_.processKeyEvent(vk, isDown);
    }

    if (!csRes.empty()) {
        emitKeyBatch(csRes.events, csRes.count);
    }

    if (socdActive && !socdRes.empty()) {
        const std::uint64_t delayPacked = activationDelayRange_.load(std::memory_order_acquire);
        const auto minDelayMs = static_cast<std::uint32_t>(delayPacked & 0xFFFFFFFFULL);
        const auto maxDelayMs = static_cast<std::uint32_t>((delayPacked >> 32) & 0xFFFFFFFFULL);

        if (maxDelayMs == 0) {
            for (std::size_t i = 0; i < socdRes.count; ++i) {
                cancelPendingKey(socdRes.events[i].vk);
            }
            emitKeyBatch(socdRes.events, socdRes.count);
        } else {
            std::array<socd::KeyEvent, socd::ProcessResult::kMaxEvents> immediateEvents{};
            std::size_t immediateCount = 0;

            for (std::size_t i = 0; i < socdRes.count; ++i) {
                const socd::KeyEvent& ev = socdRes.events[i];
                if (!ev.isDown) {
                    const bool wasPending = cancelPendingKey(ev.vk);
                    if (!wasPending) {
                        immediateEvents[immediateCount++] = ev;
                    }
                } else {
                    const std::uint32_t delayMs = nextRandomDelayMs(minDelayMs, maxDelayMs);
                    if (delayMs == 0) {
                        cancelPendingKey(ev.vk);
                        immediateEvents[immediateCount++] = ev;
                    } else {
                        scheduleDelayedKeyDown(ev.vk, delayMs);
                    }
                }
            }

            if (immediateCount > 0) {
                emitKeyBatch(immediateEvents, immediateCount);
            }
        }
    }

    publishKeyMasks();

    if (socdRes.suppressOriginal || csRes.suppressOriginal || (cancelledPendingOnRelease && socdRes.empty())) {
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

void KeyboardHook::resetAndEmitOnWorker() noexcept {
    clearAllPendingKeys();
    const socd::ResetResult socdReset = engine_.reset();
    const socd::ResetResult csReset = counterStrafeEngine_.reset();
    publishKeyMasks();

    if (!socdReset.empty()) {
        emitKeyBatch(socdReset.events, socdReset.count);
    }
    if (!csReset.empty()) {
        emitKeyBatch(csReset.events, csReset.count);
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
        if ((engine_.isLogicallyDown(pair.first) && !isKeyPending(pair.first)) ||
            counterStrafeEngine_.isTapActive(pair.first)) {
            logiMask |= (1u << baseBit);
        }
        if ((engine_.isLogicallyDown(pair.second) && !isKeyPending(pair.second)) ||
            counterStrafeEngine_.isTapActive(pair.second)) {
            logiMask |= (1u << (baseBit + 1));
        }
    }

    const std::uint64_t packed =
        static_cast<std::uint64_t>(physMask) |
        (static_cast<std::uint64_t>(logiMask) << 32);
    keyMasks_.store(packed, std::memory_order_release);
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

void KeyboardHook::scheduleDelayedKeyDown(socd::VirtualKey vk, std::uint32_t delayMs) noexcept {
    const std::int64_t dueUs = nowMicroseconds() + static_cast<std::int64_t>(delayMs) * 1000LL;

    // Update existing pending entry for this key if present.
    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.vk == vk) {
            entry.dueUs = dueUs;
            return;
        }
    }

    // Otherwise claim the first free slot.
    for (PendingKeyActivation& entry : pendingActivations_) {
        if (!entry.active) {
            entry.vk = vk;
            entry.dueUs = dueUs;
            entry.active = true;
            return;
        }
    }
}

bool KeyboardHook::cancelPendingKey(socd::VirtualKey vk) noexcept {
    bool cancelled = false;
    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.vk == vk) {
            entry.active = false;
            entry.vk = 0;
            entry.dueUs = 0;
            cancelled = true;
        }
    }
    return cancelled;
}

bool KeyboardHook::isKeyPending(socd::VirtualKey vk) const noexcept {
    for (const PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.vk == vk) {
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
    }
}

void KeyboardHook::flushDuePendingEvents() noexcept {
    const std::int64_t nowUs = nowMicroseconds();
    std::array<socd::KeyEvent, kMaxPendingActivations> dueEvents{};
    std::size_t dueCount = 0;

    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.dueUs <= nowUs) {
            dueEvents[dueCount++] = socd::KeyEvent{entry.vk, true};
            entry.active = false;
            entry.vk = 0;
            entry.dueUs = 0;
        }
    }

    const socd::ResetResult expiredTaps = counterStrafeEngine_.pollExpiredTaps(nowUs);
    bool emitted = false;

    if (dueCount > 0) {
        emitKeyBatch(dueEvents, dueCount);
        emitted = true;
    }
    if (!expiredTaps.empty()) {
        emitKeyBatch(expiredTaps.events, expiredTaps.count);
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

