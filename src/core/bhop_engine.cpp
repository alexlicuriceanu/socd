#include "core/bhop_engine.hpp"

#include <algorithm>

namespace socd {

void BhopEngine::setConfig(BhopConfig cfg) noexcept {
    if (cfg.triggerKey == 0 || cfg.triggerKey > 0xFEu) {
        cfg.triggerKey = 0x20; // VK_SPACE
    }
    cfg.airWaitMs = std::clamp(cfg.airWaitMs, BhopConfig::kMinAirWaitMs, BhopConfig::kMaxAirWaitMs);
    cfg.burstCount = std::clamp(cfg.burstCount, BhopConfig::kMinBurstCount, BhopConfig::kMaxBurstCount);
    cfg.burstStepMs = std::clamp(cfg.burstStepMs, BhopConfig::kMinBurstStepMs, BhopConfig::kMaxBurstStepMs);
    cfg.jitterMs = std::min(cfg.jitterMs, BhopConfig::kMaxJitterMs);
    cfg.pulseHoldMs = std::clamp(cfg.pulseHoldMs, BhopConfig::kMinPulseHoldMs, BhopConfig::kMaxPulseHoldMs);
    if (cfg.pulseHoldMs >= cfg.burstStepMs) {
        cfg.pulseHoldMs = std::max(BhopConfig::kMinPulseHoldMs, cfg.burstStepMs - 4u);
    }
    config_ = cfg;
}

std::int64_t BhopEngine::computeBurstStepUs(std::int32_t jitterOffsetMs) const noexcept {
    const std::int32_t clampedJitter = std::clamp(
        jitterOffsetMs,
        -static_cast<std::int32_t>(config_.jitterMs),
        static_cast<std::int32_t>(config_.jitterMs)
    );
    const std::int64_t minStep = static_cast<std::int64_t>(config_.pulseHoldMs) + 4LL;
    const std::int64_t stepMs = std::max<std::int64_t>(
        minStep,
        static_cast<std::int64_t>(config_.burstStepMs) + clampedJitter
    );
    return stepMs * 1000LL;
}

BhopResult BhopEngine::processKeyEvent(
    VirtualKey vk,
    bool isDown,
    std::int64_t nowUs,
    std::int32_t /*jitterOffsetMs*/
) noexcept {
    BhopResult result{};

    if (!config_.enabled || vk != config_.triggerKey) {
        return result;
    }

    if (isDown) {
        if (triggerPhysDown_) {
            // Suppress OS key auto-repeat while trigger key is physically held.
            result.suppressOriginal = true;
            return result;
        }

        triggerPhysDown_ = true;
        pulseKeyDown_ = true;
        pulseReleaseUs_ = nowUs + static_cast<std::int64_t>(config_.pulseHoldMs) * 1000LL;

        // Stay silent during airWaitMs, then fire burstCount pulses across the landing window.
        remainingBurstPulses_ = config_.burstCount;
        burstStartUs_ = 0;
        const std::int64_t waitUs = std::max<std::int64_t>(
            static_cast<std::int64_t>(config_.pulseHoldMs + 4u) * 1000LL,
            static_cast<std::int64_t>(config_.airWaitMs) * 1000LL
        );
        nextPulseDownUs_ = nowUs + waitUs;

        result.suppressOriginal = true;
        result.push(config_.triggerKey, true);
        return result;
    }

    // Physical key-up.
    if (!triggerPhysDown_) {
        return result;
    }

    triggerPhysDown_ = false;
    remainingBurstPulses_ = 0;
    burstStartUs_ = 0;
    pulseReleaseUs_ = 0;
    nextPulseDownUs_ = 0;
    result.suppressOriginal = true;

    if (pulseKeyDown_) {
        pulseKeyDown_ = false;
        result.push(config_.triggerKey, false);
    }

    return result;
}

BhopResult BhopEngine::poll(
    std::int64_t nowUs,
    std::int32_t jitterOffsetMs
) noexcept {
    BhopResult result{};

    if (!config_.enabled || !triggerPhysDown_) {
        return result;
    }

    if (pulseKeyDown_ && pulseReleaseUs_ > 0 && nowUs >= pulseReleaseUs_) {
        pulseKeyDown_ = false;
        pulseReleaseUs_ = 0;
        result.push(config_.triggerKey, false);
        return result;
    }

    if (!pulseKeyDown_ && nextPulseDownUs_ > 0 && nowUs >= nextPulseDownUs_) {
        pulseKeyDown_ = true;
        pulseReleaseUs_ = nowUs + static_cast<std::int64_t>(config_.pulseHoldMs) * 1000LL;

        if (remainingBurstPulses_ == config_.burstCount) {
            burstStartUs_ = nowUs;
        }

        if (remainingBurstPulses_ > 1) {
            --remainingBurstPulses_;
            nextPulseDownUs_ = nowUs + computeBurstStepUs(jitterOffsetMs);
        } else {
            // Burst complete: anchor next airWaitMs to the burst midpoint so the window
            // does not creep forward across consecutive hops.
            const std::int64_t burstMidUs = (burstStartUs_ > 0) ? (burstStartUs_ + (nowUs - burstStartUs_) / 2LL) : nowUs;
            const std::int64_t minNextUs = nowUs + static_cast<std::int64_t>(config_.pulseHoldMs + 4u) * 1000LL;
            const std::int64_t anchoredNextUs = burstMidUs + static_cast<std::int64_t>(config_.airWaitMs) * 1000LL;

            remainingBurstPulses_ = config_.burstCount;
            burstStartUs_ = 0;
            nextPulseDownUs_ = std::max(minNextUs, anchoredNextUs);
        }

        result.push(config_.triggerKey, true);
        return result;
    }

    return result;
}

std::int64_t BhopEngine::nextDeadlineUs() const noexcept {
    if (!config_.enabled || !triggerPhysDown_) {
        return 0;
    }
    if (pulseKeyDown_) {
        return pulseReleaseUs_;
    }
    return nextPulseDownUs_;
}

ResetResult BhopEngine::reset() noexcept {
    ResetResult result{};
    if (pulseKeyDown_) {
        result.push(config_.triggerKey, false);
    }
    triggerPhysDown_ = false;
    pulseKeyDown_ = false;
    remainingBurstPulses_ = 0;
    burstStartUs_ = 0;
    pulseReleaseUs_ = 0;
    nextPulseDownUs_ = 0;
    return result;
}

} // namespace socd
