#pragma once

#include "core/socd_engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace socd {

struct BhopConfig {
    static constexpr std::uint32_t kMinAirWaitMs = 0;
    static constexpr std::uint32_t kMaxAirWaitMs = 2000;
    static constexpr std::uint32_t kDefaultAirWaitMs = 620;

    static constexpr std::uint32_t kMinBurstCount = 1;
    static constexpr std::uint32_t kMaxBurstCount = 30;
    static constexpr std::uint32_t kDefaultBurstCount = 10;

    static constexpr std::uint32_t kMinBurstStepMs = 16; // >= 1 CS2 tick (15.625 ms) to avoid jump cooldown lockout
    static constexpr std::uint32_t kMaxBurstStepMs = 200;
    static constexpr std::uint32_t kDefaultBurstStepMs = 18;

    static constexpr std::uint32_t kMaxJitterMs = 20;
    static constexpr std::uint32_t kDefaultJitterMs = 2;

    static constexpr std::uint32_t kMinPulseHoldMs = 4;
    static constexpr std::uint32_t kMaxPulseHoldMs = 50;
    static constexpr std::uint32_t kDefaultPulseHoldMs = 10;

    bool enabled{false};
    bool useMouseWheel{true}; // Emit mwheeldown notches (bind mwheeldown +jump) instead of Space key pulses
    VirtualKey triggerKey{0x20}; // VK_SPACE
    std::uint32_t airWaitMs{kDefaultAirWaitMs};
    std::uint32_t burstCount{kDefaultBurstCount};
    std::uint32_t burstStepMs{kDefaultBurstStepMs};
    std::uint32_t jitterMs{kDefaultJitterMs};
    std::uint32_t pulseHoldMs{kDefaultPulseHoldMs};

    constexpr bool operator==(const BhopConfig&) const = default;
};

struct BhopResult {
    static constexpr std::size_t kMaxEvents = 2;

    std::array<KeyEvent, kMaxEvents> events{};
    std::size_t count{0};
    bool suppressOriginal{false};

    constexpr void push(VirtualKey vk, bool isDown) noexcept {
        if (count < kMaxEvents) {
            events[count++] = KeyEvent{vk, isDown};
        }
    }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return count == 0;
    }
};

class BhopEngine {
public:
    BhopEngine() noexcept = default;

    [[nodiscard]] const BhopConfig& config() const noexcept { return config_; }
    void setConfig(BhopConfig cfg) noexcept;

    [[nodiscard]] BhopResult processKeyEvent(
        VirtualKey vk,
        bool isDown,
        std::int64_t nowUs,
        std::int32_t jitterOffsetMs = 0
    ) noexcept;

    [[nodiscard]] BhopResult poll(
        std::int64_t nowUs,
        std::int32_t jitterOffsetMs = 0
    ) noexcept;

    [[nodiscard]] std::int64_t nextDeadlineUs() const noexcept;
    [[nodiscard]] ResetResult reset() noexcept;

    [[nodiscard]] bool isTriggerHeld() const noexcept { return triggerPhysDown_; }
    [[nodiscard]] bool isPulseActive() const noexcept { return pulseKeyDown_; }

private:
    [[nodiscard]] std::int64_t computeBurstStepUs(std::int32_t jitterOffsetMs) const noexcept;

    BhopConfig config_{};
    bool triggerPhysDown_{false};
    bool pulseKeyDown_{false};
    std::uint32_t remainingBurstPulses_{0};
    std::int64_t burstStartUs_{0};
    std::int64_t pulseReleaseUs_{0};
    std::int64_t nextPulseDownUs_{0};
};

} // namespace socd
