#pragma once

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

struct HookStateSnapshot {
    std::uint32_t physicalMask{0};
    std::uint32_t logicalMask{0};
    bool enabled{false};
    bool running{false};
    socd::SocdMode mode{socd::SocdMode::LastInputPriority};
    socd::VirtualKey toggleHotkey{kDefaultToggleHotkey};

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
    void setPairs(std::span<const socd::KeyPair> pairs);
    void requestReset() noexcept;

    // Lock-free atomic snapshot for UI polling without blocking the hook callback.
    [[nodiscard]] HookStateSnapshot snapshot() const noexcept;

private:
    static long long __stdcall lowLevelKeyboardProc(int nCode, unsigned long long wParam, long long lParam) noexcept;
    static int __stdcall consoleCtrlHandler(unsigned long ctrlType) noexcept;

    void workerMain(void* startupEvent, std::atomic<bool>* startupSucceeded) noexcept;
    long long handleKeyEvent(unsigned long long wParam, const void* kbdStruct) noexcept;
    void applyPendingConfigOnWorker() noexcept;
    void applyPendingPairsOnWorker() noexcept;
    void resetAndEmitOnWorker() noexcept;
    void publishKeyMasks() noexcept;

    // Owned exclusively by the hook worker thread while running.
    socd::SocdEngine engine_;
    bool toggleKeyPhysDown_{false};

    // Atomic state shared between UI thread and hook worker thread (lock-free).
    std::atomic<std::uint64_t> keyMasks_{0};
    std::atomic<bool> running_{false};
    std::atomic<bool> desiredEnabled_{true};
    std::atomic<bool> activeEnabled_{true};
    std::atomic<std::uint8_t> desiredMode_{static_cast<std::uint8_t>(socd::SocdMode::LastInputPriority)};
    std::atomic<std::uint8_t> activeMode_{static_cast<std::uint8_t>(socd::SocdMode::LastInputPriority)};
    std::atomic<socd::VirtualKey> toggleHotkey_{kDefaultToggleHotkey};

    // Pending pair updates (guarded by pairsMutex_; only consumed in the GetMessage loop, never in LowLevelKeyboardProc).
    std::mutex pairsMutex_;
    std::array<socd::KeyPair, socd::SocdEngine::kMaxPairs> pendingPairs_{};
    std::size_t pendingPairCount_{0};
    std::atomic<bool> pairsDirty_{false};

    // Thread management.
    std::mutex lifecycleMutex_;
    std::thread workerThread_;
    std::atomic<unsigned long> workerThreadId_{0};
};

} // namespace socd::platform

