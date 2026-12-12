#include "core/socd_engine.hpp"

namespace socd {

SocdEngine::SocdEngine() noexcept
    : SocdEngine(SocdMode::LastInputPriority) {}

SocdEngine::SocdEngine(SocdMode mode) noexcept
    : mode_(mode) {
    addPair(KeyPair{kVkA, kVkD});
    addPair(KeyPair{kVkW, kVkS});
}

SocdEngine::SocdEngine(SocdMode mode, std::initializer_list<KeyPair> pairs) noexcept
    : mode_(mode) {
    for (const KeyPair& pair : pairs) {
        addPair(pair);
    }
}

bool SocdEngine::addPair(KeyPair pair) noexcept {
    if (pairCount_ >= kMaxPairs) {
        return false;
    }
    if (pair.first == 0 || pair.second == 0 || pair.first == pair.second) {
        return false;
    }
    if (findKey(pair.first).found || findKey(pair.second).found) {
        return false;
    }

    PairState& state = pairs_[pairCount_++];
    state.keys = {pair.first, pair.second};
    state.physical = {false, false};
    state.logical = {false, false};
    return true;
}

void SocdEngine::clearPairs() noexcept {
    pairs_ = {};
    pairCount_ = 0;
}

KeyPair SocdEngine::getPair(std::size_t index) const noexcept {
    if (index >= pairCount_) {
        return KeyPair{};
    }
    return KeyPair{pairs_[index].keys[0], pairs_[index].keys[1]};
}

SocdEngine::KeyLocation SocdEngine::findKey(VirtualKey vk) const noexcept {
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

ProcessResult SocdEngine::processKeyEvent(VirtualKey vk, bool isDown) noexcept {
    ProcessResult result{};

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
        // OS key auto-repeat: physical key is already down.
        if (pair.physical[self]) {
            if (!pair.logical[self]) {
                // Overridden or neutralized key must not leak auto-repeats.
                result.suppressOriginal = true;
            }
            return result;
        }

        pair.physical[self] = true;

        // No opposing key held: normal press passes through unmodified.
        if (!pair.physical[other]) {
            pair.logical[self] = true;
            return result;
        }

        // Both opposing keys are now physically held.
        switch (mode_) {
            case SocdMode::LastInputPriority:
                result.suppressOriginal = true;
                if (pair.logical[other]) {
                    pair.logical[other] = false;
                    result.push(otherVk, false);
                }
                pair.logical[self] = true;
                result.push(selfVk, true);
                break;

            case SocdMode::Neutral:
                result.suppressOriginal = true;
                if (pair.logical[other]) {
                    pair.logical[other] = false;
                    result.push(otherVk, false);
                }
                pair.logical[self] = false;
                break;

            case SocdMode::FirstInputPriority:
                // First held key stays active; suppress the opposing press.
                result.suppressOriginal = true;
                pair.logical[self] = false;
                break;
        }

        return result;
    }

    // Key-up event.
    if (!pair.physical[self]) {
        // Unmatched key-up (e.g., key pressed before engine attached or after reset).
        return result;
    }

    pair.physical[self] = false;

    if (!pair.physical[other]) {
        // Opposing key is not held.
        if (pair.logical[self]) {
            pair.logical[self] = false;
            return result;
        }
        // Key was already logically up; suppress redundant key-up.
        result.suppressOriginal = true;
        return result;
    }

    // Opposing key is still physically held.
    result.suppressOriginal = true;

    if (pair.logical[self]) {
        pair.logical[self] = false;
        result.push(selfVk, false);
    }

    // Only one key remains physically held, so ensure it is logically active.
    if (!pair.logical[other]) {
        pair.logical[other] = true;
        result.push(otherVk, true);
    }

    return result;
}

ResetResult SocdEngine::reset() noexcept {
    ResetResult result{};

    for (std::size_t i = 0; i < pairCount_; ++i) {
        PairState& pair = pairs_[i];
        for (std::size_t slot = 0; slot < 2; ++slot) {
            if (pair.logical[slot]) {
                result.push(pair.keys[slot], false);
            }
            pair.physical[slot] = false;
            pair.logical[slot] = false;
        }
    }

    return result;
}

bool SocdEngine::isPhysicallyDown(VirtualKey vk) const noexcept {
    const KeyLocation loc = findKey(vk);
    if (!loc.found) {
        return false;
    }
    return pairs_[loc.pairIndex].physical[loc.slot];
}

bool SocdEngine::isLogicallyDown(VirtualKey vk) const noexcept {
    const KeyLocation loc = findKey(vk);
    if (!loc.found) {
        return false;
    }
    return pairs_[loc.pairIndex].logical[loc.slot];
}

} // namespace socd

