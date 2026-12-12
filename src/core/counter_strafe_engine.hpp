#pragma once

#include "core/socd_engine.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace socd {

// Standard platform-independent virtual-key codes for modifier/jump awareness.
inline constexpr VirtualKey kVkShift = 0x10;
inline constexpr VirtualKey kVkControl = 0x11;
inline constexpr VirtualKey kVkSpace = 0x20;
inline constexpr VirtualKey kVkLShift = 0xA0;
inline constexpr VirtualKey kVkRShift = 0xA1;
inline constexpr VirtualKey kVkLControl = 0xA2;
inline constexpr VirtualKey kVkRControl = 0xA3;

struct CounterStrafeConfig {
    static constexpr std::uint32_t kMaxMs = 2000;

    bool enabled{false};
    bool horizontalOnly{true};
    bool suppressWhenModifierHeld{true};
    bool suppressAfterJump{true};

    std::uint32_t minHoldMs{100};
    std::uint32_t fullSpeedHoldMs{300};
    std::uint32_t tapMinMs{40};
    std::uint32_t tapMaxMs{110};
    std::uint32_t jitterMs{15};
    std::uint32_t transitionDelayMinMs{5};
    std::uint32_t transitionDelayMaxMs{25};
    std::uint32_t minHoldJitterMs{15};
    std::uint32_t jumpSuppressMs{700};

    constexpr bool operator==(const CounterStrafeConfig&) const = default;
};

struct CounterStrafeResult {
    static constexpr std::size_t kMaxEvents = 4;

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

class CounterStrafeEngine {
public:
    static constexpr std::size_t kMaxPairs = SocdEngine::kMaxPairs;

    CounterStrafeEngine() noexcept;

    [[nodiscard]] const CounterStrafeConfig& config() const noexcept { return config_; }
    void setConfig(CounterStrafeConfig cfg) noexcept;

    void setPairs(std::span<const KeyPair> pairs) noexcept;
    [[nodiscard]] std::size_t pairCount() const noexcept { return pairCount_; }

    // Processes a physical key event at monotonic timestamp nowUs.
    // jitterOffsetMs is an optional signed offset in [-jitterMs, +jitterMs] supplied by the caller.
    // transitionDelayMs is the optional release-to-press gap in [transitionDelayMinMs, transitionDelayMaxMs].
    // minHoldJitterMs is an optional signed offset in [-minHoldJitterMs, +minHoldJitterMs] on minHoldMs.
    [[nodiscard]] CounterStrafeResult processKeyEvent(
        VirtualKey vk,
        bool isDown,
        std::int64_t nowUs,
        std::int32_t jitterOffsetMs = 0,
        std::uint32_t transitionDelayMs = 0,
        std::int32_t minHoldJitterMs = 0
    ) noexcept;

    // Emits key-up events for any synthetic counter-strafe taps whose deadline has passed.
    [[nodiscard]] ResetResult pollExpiredTaps(std::int64_t nowUs) noexcept;

    // Returns the earliest active tap deadline in microseconds, or 0 if no tap is active.
    [[nodiscard]] std::int64_t nextTapDeadlineUs() const noexcept;

    // Cancels all active taps and emits key-up events for them; clears tracked state.
    [[nodiscard]] ResetResult reset() noexcept;

    [[nodiscard]] bool isTapActive(VirtualKey vk) const noexcept;

private:
    struct PairState {
        std::array<VirtualKey, 2> keys{0, 0};
        std::array<bool, 2> physical{false, false};
        std::array<std::int64_t, 2> holdStartUs{-1, -1};
        std::array<bool, 2> tapPending{false, false};
        std::array<std::int64_t, 2> tapStartUs{0, 0};
        std::array<bool, 2> tapActive{false, false};
        std::array<std::int64_t, 2> tapEndUs{0, 0};
    };

    struct KeyLocation {
        std::size_t pairIndex{0};
        std::size_t slot{0};
        bool found{false};
    };

    [[nodiscard]] KeyLocation findKey(VirtualKey vk) const noexcept;
    [[nodiscard]] std::uint32_t computeTapDurationMs(std::int64_t holdMs, std::int32_t jitterOffsetMs) const noexcept;

    CounterStrafeConfig config_{};
    std::array<PairState, kMaxPairs> pairs_{};
    std::size_t pairCount_{0};

    bool shiftDown_{false};
    bool ctrlDown_{false};
    std::int64_t lastJumpUs_{-1};
};

} // namespace socd

