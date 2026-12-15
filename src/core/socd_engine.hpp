#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

namespace socd {

using VirtualKey = std::uint32_t;

// Standard virtual-key codes for default movement pairs (platform-independent values).
inline constexpr VirtualKey kVkA = 0x41;
inline constexpr VirtualKey kVkD = 0x44;
inline constexpr VirtualKey kVkS = 0x53;
inline constexpr VirtualKey kVkSpace = 0x20;
inline constexpr VirtualKey kVkW = 0x57;

enum class SocdMode : std::uint8_t {
    LastInputPriority,
    Neutral,
    FirstInputPriority,
};

enum class InputMethod : std::uint8_t {
    Release,
    WindowMessage,
    SendInput,
};

struct KeyPair {
    VirtualKey first{0};
    VirtualKey second{0};

    constexpr bool operator==(const KeyPair&) const = default;
};

struct KeyEvent {
    VirtualKey vk{0};
    bool isDown{false};

    constexpr bool operator==(const KeyEvent&) const = default;
};

struct ProcessResult {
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

struct ResetResult {
    static constexpr std::size_t kMaxEvents = 32;

    std::array<KeyEvent, kMaxEvents> events{};
    std::size_t count{0};

    constexpr void push(VirtualKey vk, bool isDown) noexcept {
        if (count < kMaxEvents) {
            events[count++] = KeyEvent{vk, isDown};
        }
    }

    [[nodiscard]] constexpr bool empty() const noexcept {
        return count == 0;
    }
};

class SocdEngine {
public:
    static constexpr std::size_t kMaxPairs = 16;

    // Default constructor registers A/D and W/S pairs in LastInputPriority mode.
    SocdEngine() noexcept;
    explicit SocdEngine(SocdMode mode) noexcept;
    SocdEngine(SocdMode mode, std::initializer_list<KeyPair> pairs) noexcept;

    [[nodiscard]] SocdMode mode() const noexcept { return mode_; }
    void setMode(SocdMode mode) noexcept { mode_ = mode; }

    bool addPair(KeyPair pair) noexcept;
    void clearPairs() noexcept;
    [[nodiscard]] std::size_t pairCount() const noexcept { return pairCount_; }
    [[nodiscard]] KeyPair getPair(std::size_t index) const noexcept;

    [[nodiscard]] ProcessResult processKeyEvent(VirtualKey vk, bool isDown) noexcept;
    [[nodiscard]] ResetResult reset() noexcept;

    [[nodiscard]] bool isPhysicallyDown(VirtualKey vk) const noexcept;
    [[nodiscard]] bool isLogicallyDown(VirtualKey vk) const noexcept;

private:
    struct PairState {
        std::array<VirtualKey, 2> keys{0, 0};
        std::array<bool, 2> physical{false, false};
        std::array<bool, 2> logical{false, false};
    };

    struct KeyLocation {
        std::size_t pairIndex{0};
        std::size_t slot{0};
        bool found{false};
    };

    [[nodiscard]] KeyLocation findKey(VirtualKey vk) const noexcept;

    SocdMode mode_{SocdMode::LastInputPriority};
    std::array<PairState, kMaxPairs> pairs_{};
    std::size_t pairCount_{0};
};

} // namespace socd

