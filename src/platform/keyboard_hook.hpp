#pragma once

#include "core/bhop_engine.hpp"
#include "core/counter_strafe_engine.hpp"
#include "core/socd_engine.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <thread>

namespace socd::platform {

inline constexpr socd::VirtualKey kDefaultToggleHotkey = 0x77; // VK_F8
inline constexpr std::uint32_t kDefaultActivationDelayMinMs = 10;
inline constexpr std::uint32_t kDefaultActivationDelayMaxMs = 70;
inline constexpr std::uint32_t kDefaultReleaseDelayMinMs = 0;
inline constexpr std::uint32_t kDefaultReleaseDelayMaxMs = 15;

struct HookStateSnapshot {
    std::uint32_t physicalMask{0};
    std::uint32_t logicalMask{0};
    bool enabled{false};
    bool counterStrafeEnabled{false};
    bool bhopEnabled{false};
    bool bhopTriggerHeld{false};
    bool bhopPulseActive{false};
    std::uint32_t bhopLastDeltaMs{0};
    std::uint32_t bhopPulseCount{0};
    bool running{false};
    socd::SocdMode mode{socd::SocdMode::LastInputPriority};
    socd::VirtualKey toggleHotkey{kDefaultToggleHotkey};
    std::uint32_t activationDelayMinMs{kDefaultActivationDelayMinMs};
    std::uint32_t activationDelayMaxMs{kDefaultActivationDelayMaxMs};
    std::uint32_t releaseDelayMinMs{kDefaultReleaseDelayMinMs};
    std::uint32_t releaseDelayMaxMs{kDefaultReleaseDelayMaxMs};

    [[nodiscard]] constexpr bool isPairKeyPhysicallyDown(std::size_t pairIndex, std::size_t slot) const noexcept {
        const std::size_t bit = pairIndex * 2 + slot;
        return bit < 32 && ((physicalMask & (1u << bit)) != 0u);
    }

    [[nodiscard]] constexpr bool isPairKeyLogicallyDown(std::size_t pairIndex, std::size_t slot) const noexcept {
        const std::size_t bit = pairIndex * 2 + slot;
        return bit < 32 && ((logicalMask & (1u << bit)) != 0u);
    }
};

class KeyboardHook {
public:
    KeyboardHook() noexcept;
    explicit KeyboardHook(socd::SocdMode initialMode, socd::VirtualKey toggleHotkey = kDefaultToggleHotkey) noexcept;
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
    void setToggleHotkey(socd::VirtualKey vk) noexcept;
    void setActivationDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    void setReleaseDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    void setCounterStrafeConfig(const socd::CounterStrafeConfig& cfg);
    void setBhopConfig(const socd::BhopConfig& cfg);
    void setPairs(std::span<const socd::KeyPair> pairs);
    void requestReset() noexcept;

    // Lock-free atomic snapshot for UI polling without blocking the hook callback.
    [[nodiscard]] HookStateSnapshot snapshot() const noexcept;

private:
    struct PendingKeyActivation {
        socd::VirtualKey vk{0};
        std::int64_t dueUs{0};
        bool isDown{true};
        bool active{false};
    };

    static constexpr std::size_t kMaxPendingActivations = socd::SocdEngine::kMaxPairs * 2;

    static long long __stdcall lowLevelKeyboardProc(int nCode, unsigned long long wParam, long long lParam) noexcept;
    static int __stdcall consoleCtrlHandler(unsigned long ctrlType) noexcept;

    void workerMain(void* startupEvent, std::atomic<bool>* startupSucceeded) noexcept;
    long long handleKeyEvent(unsigned long long wParam, const void* kbdStruct) noexcept;
    void applyPendingConfigOnWorker() noexcept;
    void applyPendingPairsOnWorker() noexcept;
    void applyPendingCounterStrafeOnWorker() noexcept;
    void applyPendingBhopOnWorker() noexcept;
    void emitBhopResultOnWorker(const socd::BhopResult& res, std::int64_t nowUs) noexcept;
    void resetAndEmitOnWorker() noexcept;
    void publishKeyMasks() noexcept;

    [[nodiscard]] std::int64_t nowMicroseconds() const noexcept;
    [[nodiscard]] std::uint32_t nextRandomDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    [[nodiscard]] std::int32_t nextRandomJitterMs(std::uint32_t maxJitterMs) noexcept;
    [[nodiscard]] std::uint32_t nextBellDelayMs(std::uint32_t minMs, std::uint32_t maxMs) noexcept;
    [[nodiscard]] std::int32_t nextBellJitterMs(std::uint32_t maxJitterMs) noexcept;
    void scheduleDelayedKeyEvent(socd::VirtualKey vk, bool isDown, std::uint32_t delayMs) noexcept;
    bool cancelPendingKey(socd::VirtualKey vk, bool isDown) noexcept;
    [[nodiscard]] bool isKeyPending(socd::VirtualKey vk, bool isDown) const noexcept;
    void clearAllPendingKeys() noexcept;
    void flushDuePendingEvents() noexcept;
    void armTimerForNextPending(void* timerHandle) noexcept;

    // Owned exclusively by the hook worker thread while running.
    socd::SocdEngine engine_;
    socd::CounterStrafeEngine counterStrafeEngine_;
    socd::BhopEngine bhopEngine_;
    void* timerHandle_{nullptr};
    bool toggleKeyPhysDown_{false};
    std::int64_t qpcFrequency_{1};
    std::int64_t lastBhopJumpDownUs_{0};
    std::uint64_t rngState_{0};
    std::array<PendingKeyActivation, kMaxPendingActivations> pendingActivations_{};

    // Atomic state shared between UI thread and hook worker thread (lock-free).
    std::atomic<std::uint64_t> keyMasks_{0};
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
    std::atomic<bool> counterStrafeEnabled_{false};
    std::atomic<bool> bhopEnabled_{false};
    std::atomic<std::uint8_t> bhopStateBits_{0}; // bit 0 = triggerHeld, bit 1 = pulseActive
    std::atomic<std::uint32_t> bhopLastDeltaMs_{0};
    std::atomic<std::uint32_t> bhopPulseCount_{0};
    std::atomic<std::uint8_t> desiredMode_{static_cast<std::uint8_t>(socd::SocdMode::LastInputPriority)};
    std::atomic<std::uint8_t> activeMode_{static_cast<std::uint8_t>(socd::SocdMode::LastInputPriority)};
    std::atomic<socd::VirtualKey> toggleHotkey_{kDefaultToggleHotkey};

    // Pending pair updates (guarded by pairsMutex_; only consumed in the GetMessage loop, never in LowLevelKeyboardProc).
    std::mutex pairsMutex_;
    std::array<socd::KeyPair, socd::SocdEngine::kMaxPairs> pendingPairs_{};
    std::size_t pendingPairCount_{0};
    std::atomic<bool> pairsDirty_{false};

    // Pending counter-strafe config updates (only consumed in the message loop, never in LowLevelKeyboardProc).
    std::mutex counterStrafeMutex_;
    socd::CounterStrafeConfig pendingCounterStrafe_{};
    std::atomic<bool> counterStrafeDirty_{false};

    // Pending bhop config updates (only consumed in the message loop, never in LowLevelKeyboardProc).
    std::mutex bhopMutex_;
    socd::BhopConfig pendingBhop_{};
    std::atomic<bool> bhopDirty_{false};

    // Thread management.
    std::mutex lifecycleMutex_;
    std::thread workerThread_;
    std::atomic<unsigned long> workerThreadId_{0};
};

} // namespace socd::platform

