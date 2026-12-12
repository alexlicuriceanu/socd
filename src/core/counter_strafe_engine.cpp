#include "core/counter_strafe_engine.hpp"

#include <algorithm>

namespace socd {

namespace {

[[nodiscard]] constexpr bool isShiftKey(VirtualKey vk) noexcept {
    return vk == kVkShift || vk == kVkLShift || vk == kVkRShift;
}

[[nodiscard]] constexpr bool isControlKey(VirtualKey vk) noexcept {
    return vk == kVkControl || vk == kVkLControl || vk == kVkRControl;
}

} // namespace

CounterStrafeEngine::CounterStrafeEngine() noexcept {
    constexpr std::array<KeyPair, 2> kDefaultPairs = {{
        KeyPair{kVkA, kVkD},
        KeyPair{kVkW, kVkS},
    }};
    setPairs(kDefaultPairs);
}

void CounterStrafeEngine::setConfig(CounterStrafeConfig cfg) noexcept {
    cfg.minHoldMs = std::min(cfg.minHoldMs, CounterStrafeConfig::kMaxMs);
    cfg.fullSpeedHoldMs = std::clamp(cfg.fullSpeedHoldMs, cfg.minHoldMs, CounterStrafeConfig::kMaxMs);
    cfg.tapMinMs = std::clamp(cfg.tapMinMs, 10u, 500u);
    cfg.tapMaxMs = std::clamp(cfg.tapMaxMs, cfg.tapMinMs, 500u);
    cfg.jitterMs = std::min(cfg.jitterMs, 100u);
    cfg.transitionDelayMinMs = std::min(cfg.transitionDelayMinMs, 200u);
    cfg.transitionDelayMaxMs = std::clamp(cfg.transitionDelayMaxMs, cfg.transitionDelayMinMs, 200u);
    cfg.minHoldJitterMs = std::min(cfg.minHoldJitterMs, 100u);
    cfg.jumpSuppressMs = std::min(cfg.jumpSuppressMs, CounterStrafeConfig::kMaxMs);
    config_ = cfg;
}

void CounterStrafeEngine::setPairs(std::span<const KeyPair> pairs) noexcept {
    pairs_ = {};
    pairCount_ = 0;

    for (const KeyPair& pair : pairs) {
        if (pairCount_ >= kMaxPairs) {
            break;
        }
        if (pair.first == 0 || pair.second == 0 || pair.first == pair.second) {
            continue;
        }
        if (findKey(pair.first).found || findKey(pair.second).found) {
            continue;
        }
        PairState& state = pairs_[pairCount_++];
        state.keys = {pair.first, pair.second};
    }
}

CounterStrafeEngine::KeyLocation CounterStrafeEngine::findKey(VirtualKey vk) const noexcept {
    for (std::size_t i = 0; i < pairCount_; ++i) {
        if (pairs_[i].keys[0] == vk) {
            return KeyLocation{i, 0, true};
        }
        if (pairs_[i].keys[1] == vk) {
            return KeyLocation{i, 1, true};
        }
    }
    return KeyLocation{};
}

std::uint32_t CounterStrafeEngine::computeTapDurationMs(
    std::int64_t holdMs,
    std::int32_t jitterOffsetMs
) const noexcept {
    std::int64_t baseTapMs = static_cast<std::int64_t>(config_.tapMaxMs);
    if (config_.fullSpeedHoldMs > config_.minHoldMs && holdMs < static_cast<std::int64_t>(config_.fullSpeedHoldMs)) {
        const std::int64_t numer = (holdMs - static_cast<std::int64_t>(config_.minHoldMs)) *
                                   static_cast<std::int64_t>(config_.tapMaxMs - config_.tapMinMs);
        const std::int64_t denom = static_cast<std::int64_t>(config_.fullSpeedHoldMs - config_.minHoldMs);
        baseTapMs = static_cast<std::int64_t>(config_.tapMinMs) + (numer / denom);
    }

    const std::int32_t clampedJitter = std::clamp(
        jitterOffsetMs,
        -static_cast<std::int32_t>(config_.jitterMs),
        static_cast<std::int32_t>(config_.jitterMs)
    );
    const std::int64_t adjusted = std::clamp<std::int64_t>(baseTapMs + clampedJitter, 10LL, 500LL);
    return static_cast<std::uint32_t>(adjusted);
}

CounterStrafeResult CounterStrafeEngine::processKeyEvent(
    VirtualKey vk,
    bool isDown,
    std::int64_t nowUs,
    std::int32_t jitterOffsetMs,
    std::uint32_t transitionDelayMs,
    std::int32_t minHoldJitterMs
) noexcept {
    CounterStrafeResult result{};

    if (isShiftKey(vk)) {
        shiftDown_ = isDown;
        return result;
    }
    if (isControlKey(vk)) {
        ctrlDown_ = isDown;
        return result;
    }
    if (vk == kVkSpace) {
        if (isDown) {
            lastJumpUs_ = nowUs;
        }
        return result;
    }

    const KeyLocation loc = findKey(vk);
    if (!loc.found) {
        return result;
    }

    PairState& pair = pairs_[loc.pairIndex];
    const std::size_t self = loc.slot;
    const std::size_t other = 1 - loc.slot;
    const VirtualKey selfVk = pair.keys[self];
    const VirtualKey otherVk = pair.keys[other];

    if (isDown) {
        if (pair.physical[self]) {
            return result; // Ignore OS auto-repeat.
        }

        pair.physical[self] = true;

        // If a synthetic tap is pending or holding the opposing key, cancel it immediately.
        if (pair.tapPending[other]) {
            pair.tapPending[other] = false;
            pair.tapStartUs[other] = 0;
            pair.tapEndUs[other] = 0;
        }
        if (pair.tapActive[other]) {
            pair.tapActive[other] = false;
            pair.tapEndUs[other] = 0;
            result.push(otherVk, false);
        }

        // Cancel any pending synthetic tap on self (not yet pressed), or hand over active tap.
        if (pair.tapPending[self]) {
            pair.tapPending[self] = false;
            pair.tapStartUs[self] = 0;
            pair.tapEndUs[self] = 0;
        }
        if (pair.tapActive[self]) {
            pair.tapActive[self] = false;
            pair.tapEndUs[self] = 0;
            result.suppressOriginal = true;
        }

        if (!pair.physical[other]) {
            pair.holdStartUs[self] = nowUs;
        } else {
            // Opposing keys overlapped: clear single-direction momentum tracking.
            pair.holdStartUs[self] = -1;
            pair.holdStartUs[other] = -1;
        }

        return result;
    }

    // Physical key-up event.
    if (!pair.physical[self]) {
        return result;
    }

    pair.physical[self] = false;
    const std::int64_t holdStart = pair.holdStartUs[self];
    pair.holdStartUs[self] = -1;

    if (pair.physical[other]) {
        // Opposing key is already physically held; begin tracking its solo hold duration.
        pair.holdStartUs[other] = nowUs;
        return result;
    }

    if (!config_.enabled) {
        return result;
    }
    if (config_.horizontalOnly && loc.pairIndex != 0) {
        return result;
    }
    if (holdStart < 0 || nowUs <= holdStart) {
        return result;
    }
    if (config_.suppressWhenModifierHeld && (shiftDown_ || ctrlDown_)) {
        return result;
    }
    if (config_.suppressAfterJump && lastJumpUs_ >= 0) {
        const std::int64_t sinceJumpUs = nowUs - lastJumpUs_;
        if (sinceJumpUs >= 0 && sinceJumpUs < static_cast<std::int64_t>(config_.jumpSuppressMs) * 1000LL) {
            return result;
        }
    }

    const std::int64_t holdMs = (nowUs - holdStart) / 1000LL;
    const std::int32_t clampedMinHoldJitter = std::clamp(
        minHoldJitterMs,
        -static_cast<std::int32_t>(config_.minHoldJitterMs),
        static_cast<std::int32_t>(config_.minHoldJitterMs)
    );
    const std::int64_t effectiveMinHoldMs = std::max<std::int64_t>(
        10LL,
        static_cast<std::int64_t>(config_.minHoldMs) + clampedMinHoldJitter
    );
    if (holdMs < effectiveMinHoldMs) {
        return result;
    }

    const std::uint32_t tapMs = computeTapDurationMs(holdMs, jitterOffsetMs);
    const std::uint32_t clampedTransitionMs = std::clamp(
        transitionDelayMs,
        config_.transitionDelayMinMs,
        config_.transitionDelayMaxMs
    );

    result.suppressOriginal = true;
    result.push(selfVk, false);

    if (clampedTransitionMs == 0) {
        pair.tapPending[other] = false;
        pair.tapStartUs[other] = 0;
        pair.tapActive[other] = true;
        pair.tapEndUs[other] = nowUs + static_cast<std::int64_t>(tapMs) * 1000LL;
        result.push(otherVk, true);
    } else {
        const std::int64_t startUs = nowUs + static_cast<std::int64_t>(clampedTransitionMs) * 1000LL;
        pair.tapPending[other] = true;
        pair.tapStartUs[other] = startUs;
        pair.tapActive[other] = false;
        pair.tapEndUs[other] = startUs + static_cast<std::int64_t>(tapMs) * 1000LL;
    }
    return result;
}

ResetResult CounterStrafeEngine::pollExpiredTaps(std::int64_t nowUs) noexcept {
    ResetResult result{};

    for (std::size_t i = 0; i < pairCount_; ++i) {
        PairState& pair = pairs_[i];
        for (std::size_t slot = 0; slot < 2; ++slot) {
            if (pair.tapPending[slot] && pair.tapStartUs[slot] <= nowUs) {
                pair.tapPending[slot] = false;
                pair.tapStartUs[slot] = 0;
                if (pair.tapEndUs[slot] <= nowUs) {
                    pair.tapEndUs[slot] = 0;
                    continue;
                }
                pair.tapActive[slot] = true;
                result.push(pair.keys[slot], true);
            }
            if (pair.tapActive[slot] && pair.tapEndUs[slot] <= nowUs) {
                pair.tapActive[slot] = false;
                pair.tapEndUs[slot] = 0;
                result.push(pair.keys[slot], false);
            }
        }
    }

    return result;
}

std::int64_t CounterStrafeEngine::nextTapDeadlineUs() const noexcept {
    std::int64_t earliest = 0;
    for (std::size_t i = 0; i < pairCount_; ++i) {
        for (std::size_t slot = 0; slot < 2; ++slot) {
            if (pairs_[i].tapPending[slot]) {
                const std::int64_t startUs = pairs_[i].tapStartUs[slot];
                if (earliest == 0 || startUs < earliest) {
                    earliest = startUs;
                }
            }
            if (pairs_[i].tapActive[slot]) {
                const std::int64_t endUs = pairs_[i].tapEndUs[slot];
                if (earliest == 0 || endUs < earliest) {
                    earliest = endUs;
                }
            }
        }
    }
    return earliest;
}

ResetResult CounterStrafeEngine::reset() noexcept {
    ResetResult result{};

    for (std::size_t i = 0; i < pairCount_; ++i) {
        PairState& pair = pairs_[i];
        for (std::size_t slot = 0; slot < 2; ++slot) {
            if (pair.tapActive[slot]) {
                result.push(pair.keys[slot], false);
            }
            pair.physical[slot] = false;
            pair.holdStartUs[slot] = -1;
            pair.tapPending[slot] = false;
            pair.tapStartUs[slot] = 0;
            pair.tapActive[slot] = false;
            pair.tapEndUs[slot] = 0;
        }
    }

    shiftDown_ = false;
    ctrlDown_ = false;
    lastJumpUs_ = -1;
    return result;
}

bool CounterStrafeEngine::isTapActive(VirtualKey vk) const noexcept {
    const KeyLocation loc = findKey(vk);
    if (!loc.found) {
        return false;
    }
    return pairs_[loc.pairIndex].tapActive[loc.slot];
}

} // namespace socd

