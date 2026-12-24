#pragma once

#include "core/config.hpp"
#include "core/socd_engine.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace socd::platform {

inline constexpr socd::VirtualKey kDefaultToggleHotkey = 0; // None by default
inline constexpr std::uint32_t kDefaultActivationDelayMinMs = 10;
inline constexpr std::uint32_t kDefaultActivationDelayMaxMs = 70;
inline constexpr std::uint32_t kDefaultReleaseDelayMinMs = 0;
inline constexpr std::uint32_t kDefaultReleaseDelayMaxMs = 15;

struct HookStateSnapshot {
    std::array<std::uint64_t, 4> physicalVkMask{};
    std::array<std::uint64_t, 4> logicalVkMask{};
    bool enabled{false};
    bool running{false};
    socd::SocdMode mode{socd::SocdMode::LastInputPriority};
    socd::InputMethod inputMethod{socd::InputMethod::WindowMessage};
    socd::VirtualKey toggleHotkey{kDefaultToggleHotkey};
    std::uint32_t activationDelayMinMs{kDefaultActivationDelayMinMs};
    std::uint32_t activationDelayMaxMs{kDefaultActivationDelayMaxMs};
    std::uint32_t releaseDelayMinMs{kDefaultReleaseDelayMinMs};
    std::uint32_t releaseDelayMaxMs{kDefaultReleaseDelayMaxMs};
    std::size_t activeProfileIndex{static_cast<std::size_t>(-1)};
    socd::VirtualKey lastTransitionFromVk{0};
    socd::VirtualKey lastTransitionToVk{0};
    std::int64_t lastTransitionDeltaUs{0};
    bool hasLastTransition{false};

    [[nodiscard]] constexpr bool isVkPhysicallyDown(socd::VirtualKey vk) const noexcept {
        if (vk == 0 || vk >= 256u) {
            return false;
        }
        return (physicalVkMask[vk >> 6] & (1ULL << (vk & 63u))) != 0ULL;
    }

    [[nodiscard]] constexpr bool isVkLogicallyDown(socd::VirtualKey vk) const noexcept {
        if (vk == 0 || vk >= 256u) {
            return false;
        }
        return (logicalVkMask[vk >> 6] & (1ULL << (vk & 63u))) != 0ULL;
    }

    bool operator==(const HookStateSnapshot&) const = default;
};

class KeyboardHook {
public:
    KeyboardHook();
    explicit KeyboardHook(socd::SocdMode initialMode, socd::VirtualKey toggleHotkey = kDefaultToggleHotkey);
    ~KeyboardHook();

    KeyboardHook(const KeyboardHook&) = delete;
    KeyboardHook& operator=(const KeyboardHook&) = delete;
    KeyboardHook(KeyboardHook&&) = delete;
    KeyboardHook& operator=(KeyboardHook&&) = delete;

    // Starts the dedicated high-priority worker thread and installs WH_KEYBOARD_LL.
    [[nodiscard]] bool start();

    // Cleanly stops the hook thread, unhooks WH_KEYBOARD_LL, and releases all active logical keys.
    void stop() noexcept;

    // Convenience entry point for UI window WM_CLOSE handlers.
    void onWindowClose() noexcept { stop(); }

    [[nodiscard]] bool isRunning() const noexcept {
        return running_.load(std::memory_order_acquire);
    }

    // Thread-safe configuration methods callable from the UI thread.
    void setEnabled(bool enabled) noexcept;
    void setMode(socd::SocdMode mode) noexcept;
    void setInputMethod(socd::InputMethod method) noexcept;
    void setToggleHotkey(socd::VirtualKey vk) noexcept;
    void setActivationDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    void setReleaseDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    void setPairs(std::span<const socd::KeyPair> pairs);
    void setProfiles(const std::vector<socd::SocdProfile>& profiles, std::size_t previewProfileIndex = 0);
    void requestReset() noexcept;

    // Lock-free atomic snapshot for UI polling without blocking the hook callback.
    [[nodiscard]] HookStateSnapshot snapshot() const noexcept;
    [[nodiscard]] std::string foregroundExe() const;

private:
    struct PendingKeyActivation {
        socd::VirtualKey vk{0};
        std::int64_t dueUs{0};
        bool isDown{true};
        bool active{false};
    };

    static long long __stdcall lowLevelKeyboardProc(int nCode, unsigned long long wParam, long long lParam) noexcept;
    static void __stdcall winEventProc(
        void* hWinEventHook,
        unsigned long event,
        void* hwnd,
        long idObject,
        long idChild,
        unsigned long idEventThread,
        unsigned long dwmsEventTime
    ) noexcept;
    static int __stdcall consoleCtrlHandler(unsigned long ctrlType) noexcept;

    void workerMain(void* startupEvent, std::atomic<bool>* startupSucceeded) noexcept;
    long long handleKeyEvent(unsigned long long wParam, const void* kbdStruct) noexcept;
    void applyPendingConfigOnWorker() noexcept;
    void applyPendingPairsOnWorker() noexcept;
    void applyPendingProfilesOnWorker() noexcept;
    void updateActiveProfileForForegroundOnWorker(bool forceApply) noexcept;
    void resetAndEmitOnWorker() noexcept;
    void publishKeyMasks() noexcept;

    [[nodiscard]] std::int64_t nowMicroseconds() const noexcept;
    [[nodiscard]] std::uint32_t nextRandomDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    [[nodiscard]] std::uint32_t nextBellDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    void scheduleDelayedKeyEvent(socd::VirtualKey vk, bool isDown, std::uint32_t delayMs) noexcept;
    bool cancelPendingKey(socd::VirtualKey vk, bool isDown) noexcept;
    [[nodiscard]] bool isKeyPending(socd::VirtualKey vk, bool isDown) const noexcept;
    void clearAllPendingKeys() noexcept;
    void flushDuePendingEvents() noexcept;
    void armTimerForNextPending(void* timerHandle) noexcept;
    void resolveDelaysForKey(
        socd::VirtualKey vk,
        std::uint32_t& actMin,
        std::uint32_t& actMax,
        std::uint32_t& relMin,
        std::uint32_t& relMax
    ) const noexcept;

    // Owned exclusively by the hook worker thread while running.
    socd::SocdEngine engine_;
    socd::SocdEngine previewEngine_;
    void* timerHandle_{nullptr};
    bool toggleKeyPhysDown_{false};
    std::int64_t qpcFrequency_{1};
    std::uint64_t rngState_{0};
    std::vector<PendingKeyActivation> pendingActivations_;
    std::vector<socd::KeyPair> activePairs_;
    std::vector<socd::SocdProfile> profiles_;
    std::size_t previewProfileIndex_{0};
    std::size_t currentMatchedProfileIndex_{static_cast<std::size_t>(-1)};
    bool profileMatched_{false};
    std::array<std::uint64_t, 4> prevPublishedLogicalMasks_{};
    std::array<std::int64_t, 256> lastLogicalDownUs_{};
    std::array<std::int64_t, 256> lastLogicalUpUs_{};

    // Atomic state shared between UI thread and hook worker thread (lock-free).
    std::array<std::atomic<std::uint64_t>, 4> physicalVkMasks_{};
    std::array<std::atomic<std::uint64_t>, 4> logicalVkMasks_{};
    std::atomic<std::size_t> activeProfileIndexAtomic_{static_cast<std::size_t>(-1)};
    std::atomic<std::uint64_t> lastTransitionKeys_{0}; // low 32 = fromVk, high 32 = toVk
    std::atomic<std::int64_t> lastTransitionDeltaUs_{0};
    std::atomic<bool> hasLastTransition_{false};
    std::atomic<std::uint64_t> activationDelayRange_{
        static_cast<std::uint64_t>(kDefaultActivationDelayMinMs) |
        (static_cast<std::uint64_t>(kDefaultActivationDelayMaxMs) << 32)
    };
    std::atomic<std::uint64_t> releaseDelayRange_{
        static_cast<std::uint64_t>(kDefaultReleaseDelayMinMs) |
        (static_cast<std::uint64_t>(kDefaultReleaseDelayMaxMs) << 32)
    };
    std::atomic<bool> running_{false};
    std::atomic<bool> desiredEnabled_{true};
    std::atomic<bool> activeEnabled_{true};
    std::atomic<std::uint8_t> desiredMode_{static_cast<std::uint8_t>(socd::SocdMode::LastInputPriority)};
    std::atomic<std::uint8_t> activeMode_{static_cast<std::uint8_t>(socd::SocdMode::LastInputPriority)};
    std::atomic<std::uint8_t> inputMethod_{static_cast<std::uint8_t>(socd::InputMethod::WindowMessage)};
    std::atomic<socd::VirtualKey> toggleHotkey_{kDefaultToggleHotkey};

    // Pending pair updates (guarded by pairsMutex_; only consumed in the GetMessage loop, never in LowLevelKeyboardProc).
    std::mutex pairsMutex_;
    std::vector<socd::KeyPair> pendingPairs_;
    std::atomic<bool> pairsDirty_{false};

    // Pending profile updates (guarded by profilesMutex_; only consumed on worker thread).
    std::mutex profilesMutex_;
    std::vector<socd::SocdProfile> pendingProfiles_;
    std::size_t pendingPreviewProfileIndex_{0};
    std::atomic<bool> profilesDirty_{false};

    // Last observed foreground executable name (guarded by fgExeMutex_).
    mutable std::mutex fgExeMutex_;
    std::string foregroundExe_;

    // Thread management.
    std::mutex lifecycleMutex_;
    std::thread workerThread_;
    std::atomic<unsigned long> workerThreadId_{0};
};

} // namespace socd::platform

