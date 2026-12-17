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
constexpr UINT kMsgUpdateProfiles = WM_APP + 4;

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

[[nodiscard]] std::string queryForegroundProcessExe() noexcept {
    const HWND fg = GetForegroundWindow();
    if (fg == nullptr) {
        return {};
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == 0) {
        return {};
    }

    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (proc == nullptr) {
        return {};
    }

    std::array<wchar_t, 512> pathBuf{};
    DWORD size = static_cast<DWORD>(pathBuf.size());
    const BOOL ok = QueryFullProcessImageNameW(proc, 0, pathBuf.data(), &size);
    CloseHandle(proc);
    if (ok == FALSE || size == 0) {
        return {};
    }

    const int utf8Len = WideCharToMultiByte(
        CP_UTF8, 0, pathBuf.data(), static_cast<int>(size), nullptr, 0, nullptr, nullptr
    );
    if (utf8Len <= 0) {
        return {};
    }

    std::string utf8Path(static_cast<std::size_t>(utf8Len), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, pathBuf.data(), static_cast<int>(size), utf8Path.data(), utf8Len, nullptr, nullptr
    );
    return socd::normalizeTargetExe(utf8Path);
}

template <std::size_t N>
void emitKeyBatch(
    const std::array<socd::KeyEvent, N>& events,
    std::size_t count,
    socd::InputMethod method
) noexcept {
    if (count == 0) {
        return;
    }

    const std::size_t clamped = std::min(count, N);

    if (method == socd::InputMethod::WindowMessage) {
        const HWND target = resolveForegroundTargetWindow();
        if (target == nullptr) {
            return;
        }
        for (std::size_t i = 0; i < clamped; ++i) {
            const socd::KeyEvent& ev = events[i];
            const UINT msg = ev.isDown ? WM_KEYDOWN : WM_KEYUP;
            const WPARAM wParam = static_cast<WPARAM>(ev.vk);
            const LPARAM lParam = buildKeyMessageLParam(ev.vk, ev.isDown);
            PostMessageW(target, msg, wParam, lParam);
        }
        return;
    }

    // InputMethod::SendInput and InputMethod::Release inject via SendInput so Raw Input apps see them.
    std::array<INPUT, N> inputs{};
    std::size_t outCount = 0;
    for (std::size_t i = 0; i < clamped; ++i) {
        const socd::KeyEvent& ev = events[i];
        if (method == socd::InputMethod::Release && ev.isDown) {
            continue;
        }
        INPUT& in = inputs[outCount++];
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = static_cast<WORD>(ev.vk);
        in.ki.wScan = static_cast<WORD>(MapVirtualKeyW(ev.vk, MAPVK_VK_TO_VSC) & 0xFFu);
        in.ki.dwFlags = (isExtendedVirtualKey(ev.vk) ? KEYEVENTF_EXTENDEDKEY : 0u) |
                        (ev.isDown ? 0u : KEYEVENTF_KEYUP);
        in.ki.time = 0;
        in.ki.dwExtraInfo = 0;
    }
    if (outCount > 0) {
        SendInput(static_cast<UINT>(outCount), inputs.data(), sizeof(INPUT));
    }
}

} // namespace

static_assert(sizeof(LRESULT) == sizeof(long long), "Expected 64-bit LRESULT on x64 Windows");
static_assert(sizeof(WPARAM) == sizeof(unsigned long long), "Expected 64-bit WPARAM on x64 Windows");
static_assert(sizeof(LPARAM) == sizeof(long long), "Expected 64-bit LPARAM on x64 Windows");
static_assert(sizeof(DWORD) == sizeof(unsigned long), "Expected 32-bit DWORD on Windows");
static_assert(sizeof(BOOL) == sizeof(int), "Expected int BOOL on Windows");

KeyboardHook::KeyboardHook()
    : KeyboardHook(socd::SocdMode::LastInputPriority, kDefaultToggleHotkey) {}

KeyboardHook::KeyboardHook(socd::SocdMode initialMode, socd::VirtualKey toggleHotkey)
    : engine_(initialMode),
      pendingActivations_(4),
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

void KeyboardHook::setInputMethod(socd::InputMethod method) noexcept {
    inputMethod_.store(static_cast<std::uint8_t>(method), std::memory_order_release);
    requestReset();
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

void KeyboardHook::setPairs(std::span<const socd::KeyPair> pairs) {
    {
        std::lock_guard<std::mutex> lock(pairsMutex_);
        pendingPairs_.assign(pairs.begin(), pairs.end());
        pairsDirty_.store(true, std::memory_order_release);
    }

    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgUpdatePairs, 0, 0);
    } else {
        applyPendingPairsOnWorker();
    }
}

void KeyboardHook::setProfiles(const std::vector<socd::SocdProfile>& profiles, std::size_t previewProfileIndex) {
    {
        std::lock_guard<std::mutex> lock(profilesMutex_);
        pendingProfiles_ = profiles;
        pendingPreviewProfileIndex_ = previewProfileIndex;
        profilesDirty_.store(true, std::memory_order_release);
    }

    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgUpdateProfiles, 0, 0);
    } else {
        applyPendingProfilesOnWorker();
    }
}

void KeyboardHook::requestReset() noexcept {
    const unsigned long tid = workerThreadId_.load(std::memory_order_acquire);
    if (tid != 0) {
        PostThreadMessageW(tid, kMsgReset, 0, 0);
    }
}

HookStateSnapshot KeyboardHook::snapshot() const noexcept {
    const std::uint64_t delayPacked = activationDelayRange_.load(std::memory_order_acquire);
    const std::uint64_t releasePacked = releaseDelayRange_.load(std::memory_order_acquire);
    HookStateSnapshot snap{};
    for (std::size_t w = 0; w < 4; ++w) {
        snap.physicalVkMask[w] = physicalVkMasks_[w].load(std::memory_order_acquire);
        snap.logicalVkMask[w] = logicalVkMasks_[w].load(std::memory_order_acquire);
    }
    snap.enabled = activeEnabled_.load(std::memory_order_acquire);
    snap.running = running_.load(std::memory_order_acquire);
    snap.mode = static_cast<socd::SocdMode>(activeMode_.load(std::memory_order_acquire));
    snap.inputMethod = static_cast<socd::InputMethod>(inputMethod_.load(std::memory_order_acquire));
    snap.toggleHotkey = toggleHotkey_.load(std::memory_order_acquire);
    snap.activationDelayMinMs = static_cast<std::uint32_t>(delayPacked & 0xFFFFFFFFULL);
    snap.activationDelayMaxMs = static_cast<std::uint32_t>((delayPacked >> 32) & 0xFFFFFFFFULL);
    snap.releaseDelayMinMs = static_cast<std::uint32_t>(releasePacked & 0xFFFFFFFFULL);
    snap.releaseDelayMaxMs = static_cast<std::uint32_t>((releasePacked >> 32) & 0xFFFFFFFFULL);
    snap.activeProfileIndex = activeProfileIndexAtomic_.load(std::memory_order_acquire);
    const std::uint64_t transKeys = lastTransitionKeys_.load(std::memory_order_acquire);
    snap.lastTransitionFromVk = static_cast<socd::VirtualKey>(transKeys & 0xFFFFFFFFULL);
    snap.lastTransitionToVk = static_cast<socd::VirtualKey>((transKeys >> 32) & 0xFFFFFFFFULL);
    snap.lastTransitionDeltaUs = lastTransitionDeltaUs_.load(std::memory_order_acquire);
    snap.hasLastTransition = hasLastTransition_.load(std::memory_order_acquire);
    return snap;
}

std::string KeyboardHook::foregroundExe() const {
    std::lock_guard<std::mutex> lock(fgExeMutex_);
    return foregroundExe_;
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

    HWINEVENTHOOK fgEventHook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        reinterpret_cast<WINEVENTPROC>(&KeyboardHook::winEventProc),
        0,
        0,
        WINEVENT_OUTOFCONTEXT
    );
    applyPendingProfilesOnWorker();
    updateActiveProfileForForegroundOnWorker(true);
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
            } else if (msg.message == kMsgUpdateProfiles) {
                applyPendingProfilesOnWorker();
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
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
    if (fgEventHook != nullptr) {
        UnhookWinEvent(fgEventHook);
    }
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

void __stdcall KeyboardHook::winEventProc(
    void* /*hWinEventHook*/,
    unsigned long event,
    void* /*hwnd*/,
    long /*idObject*/,
    long /*idChild*/,
    unsigned long /*idEventThread*/,
    unsigned long /*dwmsEventTime*/
) noexcept {
    if (event != EVENT_SYSTEM_FOREGROUND) {
        return;
    }
    KeyboardHook* self = g_activeHook.load(std::memory_order_acquire);
    if (self != nullptr) {
        self->updateActiveProfileForForegroundOnWorker(false);
    }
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

    const bool socdActive = activeEnabled_.load(std::memory_order_relaxed) && profileMatched_;
    const auto method = static_cast<socd::InputMethod>(inputMethod_.load(std::memory_order_relaxed));

    // Always update the read-only preview engine so Live View works even when the target app is not focused.
    (void)previewEngine_.processKeyEvent(vk, isDown);

    bool cancelledPendingOnRelease = false;
    bool flushedPendingUpOnRelease = false;
    bool letPhysicalPassThrough = false;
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
        emitKeyBatch(upEv, 1, method);
    }

    if (socdActive && !socdRes.empty()) {
        if (method == socd::InputMethod::Release) {
            socd::ProcessResult filtered{};
            filtered.suppressOriginal = socdRes.suppressOriginal;
            for (std::size_t i = 0; i < socdRes.count; ++i) {
                const socd::KeyEvent& ev = socdRes.events[i];
                if (ev.isDown) {
                    if (isDown && ev.vk == vk) {
                        // Let the newly pressed physical key pass through instead of injecting a synthetic down.
                        letPhysicalPassThrough = true;
                    }
                    continue;
                }
                if (!isDown && ev.vk == vk) {
                    // Let the physical release pass through naturally.
                    letPhysicalPassThrough = true;
                    continue;
                }
                filtered.push(ev.vk, false);
            }
            socdRes = filtered;
        }

        const std::uint64_t delayPacked = activationDelayRange_.load(std::memory_order_acquire);
        const auto defaultMinDelayMs = static_cast<std::uint32_t>(delayPacked & 0xFFFFFFFFULL);
        const auto defaultMaxDelayMs = static_cast<std::uint32_t>((delayPacked >> 32) & 0xFFFFFFFFULL);

        const std::uint64_t releasePacked = releaseDelayRange_.load(std::memory_order_acquire);
        const auto defaultMinReleaseMs = static_cast<std::uint32_t>(releasePacked & 0xFFFFFFFFULL);
        const auto defaultMaxReleaseMs = static_cast<std::uint32_t>((releasePacked >> 32) & 0xFFFFFFFFULL);

        std::array<socd::KeyEvent, socd::ProcessResult::kMaxEvents> immediateEvents{};
        std::size_t immediateCount = 0;

        for (std::size_t i = 0; i < socdRes.count; ++i) {
            const socd::KeyEvent& ev = socdRes.events[i];
            std::uint32_t minDelayMs = defaultMinDelayMs;
            std::uint32_t maxDelayMs = defaultMaxDelayMs;
            std::uint32_t minReleaseMs = defaultMinReleaseMs;
            std::uint32_t maxReleaseMs = defaultMaxReleaseMs;
            resolveDelaysForKey(ev.vk, minDelayMs, maxDelayMs, minReleaseMs, maxReleaseMs);

            if (!ev.isDown) {
                const bool wasPendingDown = cancelPendingKey(ev.vk, true);
                if (!wasPendingDown) {
                    const std::uint32_t releaseMs = (maxReleaseMs == 0) ? 0u : nextBellDelayMs(minReleaseMs, maxReleaseMs);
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
                    const std::uint32_t delayMs = (maxDelayMs == 0) ? 0u : nextBellDelayMs(minDelayMs, maxDelayMs);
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
            emitKeyBatch(immediateEvents, immediateCount, method);
        }
    }

    publishKeyMasks();

    // Immediately arm the waitable timer so deadlines fire even if MsgWaitForMultipleObjectsEx
    // dispatched this hook callback internally without returning to the message loop.
    if (timerHandle_ != nullptr) {
        armTimerForNextPending(timerHandle_);
    }

    if (!letPhysicalPassThrough &&
        (socdRes.suppressOriginal || (cancelledPendingOnRelease && socdRes.empty()))) {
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

    std::vector<socd::KeyPair> localPairs;
    {
        std::lock_guard<std::mutex> lock(pairsMutex_);
        localPairs = pendingPairs_;
    }

    activePairs_ = localPairs;
    for (const socd::KeyPair& pair : localPairs) {
        engine_.addPair(pair);
    }
    const std::size_t neededPending = std::max<std::size_t>(engine_.pairCount() * 2, 4);
    if (pendingActivations_.size() < neededPending) {
        pendingActivations_.resize(neededPending);
    }
    publishKeyMasks();
}

void KeyboardHook::applyPendingProfilesOnWorker() noexcept {
    if (!profilesDirty_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(profilesMutex_);
        profiles_ = pendingProfiles_;
        previewProfileIndex_ = pendingPreviewProfileIndex_;
    }

    previewEngine_.clearPairs();
    if (!profiles_.empty()) {
        const std::size_t pIdx = (previewProfileIndex_ < profiles_.size()) ? previewProfileIndex_ : 0;
        const socd::SocdProfile& previewProf = profiles_[pIdx];
        previewEngine_.setMode(previewProf.mode);
        for (const socd::KeyPair& pair : previewProf.pairs) {
            previewEngine_.addPair(pair);
        }
    }

    updateActiveProfileForForegroundOnWorker(true);
}

void KeyboardHook::updateActiveProfileForForegroundOnWorker(bool forceApply) noexcept {
    const std::string fgExe = queryForegroundProcessExe();
    {
        std::lock_guard<std::mutex> lock(fgExeMutex_);
        foregroundExe_ = fgExe;
    }

    const std::size_t matched = profiles_.empty()
        ? static_cast<std::size_t>(-1)
        : socd::matchProfileForExe(profiles_, fgExe);
    const bool hasMatch = (matched < profiles_.size());
    const std::size_t effectiveIdx = hasMatch ? matched : static_cast<std::size_t>(-1);

    if (!forceApply && effectiveIdx == currentMatchedProfileIndex_) {
        return;
    }

    currentMatchedProfileIndex_ = effectiveIdx;
    profileMatched_ = hasMatch;
    activeProfileIndexAtomic_.store(effectiveIdx, std::memory_order_release);
    resetAndEmitOnWorker();

    if (!hasMatch) {
        activePairs_.clear();
        engine_.clearPairs();
        publishKeyMasks();
        return;
    }

    const socd::SocdProfile& p = profiles_[matched];
    const auto modeRaw = static_cast<std::uint8_t>(p.mode);
    desiredMode_.store(modeRaw, std::memory_order_release);
    activeMode_.store(modeRaw, std::memory_order_release);
    engine_.setMode(p.mode);

    inputMethod_.store(static_cast<std::uint8_t>(p.inputMethod), std::memory_order_release);
    setActivationDelayMs(p.activationDelayMinMs, p.activationDelayMaxMs);
    setReleaseDelayMs(p.releaseDelayMinMs, p.releaseDelayMaxMs);

    activePairs_ = p.pairs;
    engine_.clearPairs();
    for (const socd::KeyPair& pair : p.pairs) {
        engine_.addPair(pair);
    }
    const std::size_t neededPending = std::max<std::size_t>(engine_.pairCount() * 2, 4);
    if (pendingActivations_.size() < neededPending) {
        pendingActivations_.resize(neededPending);
    }

    publishKeyMasks();
}

void KeyboardHook::resetAndEmitOnWorker() noexcept {
    const auto method = static_cast<socd::InputMethod>(inputMethod_.load(std::memory_order_relaxed));
    std::array<socd::KeyEvent, 32> pendingUps{};
    std::size_t pendingUpCount = 0;
    for (const PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && !entry.isDown) {
            pendingUps[pendingUpCount++] = socd::KeyEvent{entry.vk, false};
            if (pendingUpCount == pendingUps.size()) {
                emitKeyBatch(pendingUps, pendingUpCount, method);
                pendingUpCount = 0;
            }
        }
    }
    clearAllPendingKeys();
    const socd::ResetResult socdReset = engine_.reset();
    publishKeyMasks();

    if (pendingUpCount > 0) {
        emitKeyBatch(pendingUps, pendingUpCount, method);
    }
    if (!socdReset.empty()) {
        emitKeyBatch(socdReset.events, socdReset.count, method);
    }
}

void KeyboardHook::publishKeyMasks() noexcept {
    std::array<std::uint64_t, 4> physWords{};
    std::array<std::uint64_t, 4> logiWords{};

    const bool masterEnabled = activeEnabled_.load(std::memory_order_relaxed);
    const bool useLiveEngine = masterEnabled && profileMatched_;
    const socd::SocdEngine& src = useLiveEngine ? engine_ : previewEngine_;

    const std::size_t count = src.pairCount();
    for (std::size_t i = 0; i < count; ++i) {
        const socd::KeyPair pair = src.getPair(i);
        const std::array<socd::VirtualKey, 2> keys = {pair.first, pair.second};
        for (const socd::VirtualKey vk : keys) {
            if (vk == 0 || vk >= 256u) {
                continue;
            }
            const std::size_t word = vk >> 6;
            const std::uint64_t bit = 1ULL << (vk & 63u);
            const bool physDown = src.isPhysicallyDown(vk);
            if (physDown) {
                physWords[word] |= bit;
            }
            const bool logiDown = useLiveEngine
                ? ((src.isLogicallyDown(vk) && !isKeyPending(vk, true)) || isKeyPending(vk, false))
                : (masterEnabled ? src.isLogicallyDown(vk) : physDown);
            if (logiDown) {
                logiWords[word] |= bit;
            }
        }
    }

    const std::int64_t nowUs = nowMicroseconds();
    constexpr std::int64_t kMaxTransitionWindowUs = 500'000; // 500 ms

    auto wasLogiDown = [&](socd::VirtualKey vk) noexcept -> bool {
        return vk > 0 && vk < 256u && ((prevPublishedLogicalMasks_[vk >> 6] & (1ULL << (vk & 63u))) != 0ULL);
    };
    auto isLogiDownNow = [&](socd::VirtualKey vk) noexcept -> bool {
        return vk > 0 && vk < 256u && ((logiWords[vk >> 6] & (1ULL << (vk & 63u))) != 0ULL);
    };

    for (std::size_t i = 0; i < count; ++i) {
        const socd::KeyPair pair = src.getPair(i);
        const socd::VirtualKey k0 = pair.first;
        const socd::VirtualKey k1 = pair.second;
        if (k0 == 0 || k1 == 0 || k0 >= 256u || k1 >= 256u) {
            continue;
        }

        const bool prev0 = wasLogiDown(k0);
        const bool prev1 = wasLogiDown(k1);
        const bool now0 = isLogiDownNow(k0);
        const bool now1 = isLogiDownNow(k1);

        if (prev0 && !now0 && !prev1 && now1) {
            // Instantaneous 0 ms switch: k0 up, k1 down.
            lastLogicalUpUs_[k0] = nowUs;
            lastLogicalDownUs_[k1] = nowUs;
            lastTransitionKeys_.store(
                static_cast<std::uint64_t>(k0) | (static_cast<std::uint64_t>(k1) << 32),
                std::memory_order_release
            );
            lastTransitionDeltaUs_.store(0, std::memory_order_release);
            hasLastTransition_.store(true, std::memory_order_release);
        } else if (prev1 && !now1 && !prev0 && now0) {
            // Instantaneous 0 ms switch: k1 up, k0 down.
            lastLogicalUpUs_[k1] = nowUs;
            lastLogicalDownUs_[k0] = nowUs;
            lastTransitionKeys_.store(
                static_cast<std::uint64_t>(k1) | (static_cast<std::uint64_t>(k0) << 32),
                std::memory_order_release
            );
            lastTransitionDeltaUs_.store(0, std::memory_order_release);
            hasLastTransition_.store(true, std::memory_order_release);
        } else {
            auto handleEdge = [&](socd::VirtualKey self, socd::VirtualKey other, bool prevSelf, bool nowSelf, bool nowOther) {
                if (!prevSelf && nowSelf) {
                    lastLogicalDownUs_[self] = nowUs;
                    if (!nowOther && lastLogicalUpUs_[other] > 0) {
                        const std::int64_t gapUs = nowUs - lastLogicalUpUs_[other];
                        if (gapUs >= 0 && gapUs <= kMaxTransitionWindowUs) {
                            lastTransitionKeys_.store(
                                static_cast<std::uint64_t>(other) | (static_cast<std::uint64_t>(self) << 32),
                                std::memory_order_release
                            );
                            lastTransitionDeltaUs_.store(gapUs, std::memory_order_release);
                            hasLastTransition_.store(true, std::memory_order_release);
                        }
                    }
                } else if (prevSelf && !nowSelf) {
                    lastLogicalUpUs_[self] = nowUs;
                    if (nowOther && lastLogicalDownUs_[other] > 0) {
                        const std::int64_t overlapUs = nowUs - lastLogicalDownUs_[other];
                        if (overlapUs >= 0 && overlapUs <= kMaxTransitionWindowUs) {
                            lastTransitionKeys_.store(
                                static_cast<std::uint64_t>(self) | (static_cast<std::uint64_t>(other) << 32),
                                std::memory_order_release
                            );
                            lastTransitionDeltaUs_.store(-overlapUs, std::memory_order_release);
                            hasLastTransition_.store(true, std::memory_order_release);
                        }
                    }
                }
            };
            handleEdge(k0, k1, prev0, now0, now1);
            handleEdge(k1, k0, prev1, now1, now0);
        }
    }
    prevPublishedLogicalMasks_ = logiWords;

    for (std::size_t w = 0; w < 4; ++w) {
        physicalVkMasks_[w].store(physWords[w], std::memory_order_release);
        logicalVkMasks_[w].store(logiWords[w], std::memory_order_release);
    }
}

void KeyboardHook::resolveDelaysForKey(
    socd::VirtualKey vk,
    std::uint32_t& actMin,
    std::uint32_t& actMax,
    std::uint32_t& relMin,
    std::uint32_t& relMax
) const noexcept {
    for (const socd::KeyPair& pair : activePairs_) {
        if (pair.first == vk || pair.second == vk) {
            if (pair.useCustomDelays) {
                actMin = std::min(pair.activationDelayMinMs, kMaxActivationDelayMs);
                actMax = std::clamp(pair.activationDelayMaxMs, actMin, kMaxActivationDelayMs);
                relMin = std::min(pair.releaseDelayMinMs, kMaxReleaseDelayMs);
                relMax = std::clamp(pair.releaseDelayMaxMs, relMin, kMaxReleaseDelayMs);
            }
            return;
        }
    }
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
    const auto method = static_cast<socd::InputMethod>(inputMethod_.load(std::memory_order_relaxed));
    std::array<socd::KeyEvent, 32> dueEvents{};
    std::size_t dueCount = 0;
    bool emittedAny = false;

    for (PendingKeyActivation& entry : pendingActivations_) {
        if (entry.active && entry.dueUs <= nowUs) {
            dueEvents[dueCount++] = socd::KeyEvent{entry.vk, entry.isDown};
            entry.active = false;
            entry.vk = 0;
            entry.dueUs = 0;
            entry.isDown = true;
            if (dueCount == dueEvents.size()) {
                emitKeyBatch(dueEvents, dueCount, method);
                dueCount = 0;
                emittedAny = true;
            }
        }
    }

    if (dueCount > 0) {
        emitKeyBatch(dueEvents, dueCount, method);
        emittedAny = true;
    }
    if (emittedAny) {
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

