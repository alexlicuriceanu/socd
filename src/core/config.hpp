#pragma once

#include "core/socd_engine.hpp"

#include <filesystem>
#include <vector>

namespace socd {

struct AppConfig {
    static constexpr std::uint32_t kDefaultActivationDelayMinMs = 10;
    static constexpr std::uint32_t kDefaultActivationDelayMaxMs = 70;
    static constexpr std::uint32_t kMaxAllowedActivationDelayMs = 1000;
    static constexpr std::uint32_t kDefaultReleaseDelayMinMs = 0;
    static constexpr std::uint32_t kDefaultReleaseDelayMaxMs = 15;
    static constexpr std::uint32_t kMaxAllowedReleaseDelayMs = 100;

    bool enabled{true};
    SocdMode mode{SocdMode::LastInputPriority};
    InputMethod inputMethod{InputMethod::WindowMessage};
    std::vector<KeyPair> pairs{
        KeyPair{kVkA, kVkD},
        KeyPair{kVkW, kVkS},
    };
    VirtualKey toggleHotkey{0}; // None by default
    bool startMinimized{false};
    std::uint32_t activationDelayMinMs{kDefaultActivationDelayMinMs};
    std::uint32_t activationDelayMaxMs{kDefaultActivationDelayMaxMs};
    std::uint32_t releaseDelayMinMs{kDefaultReleaseDelayMinMs};
    std::uint32_t releaseDelayMaxMs{kDefaultReleaseDelayMaxMs};
};

// Loads config from path; returns defaults if the file is missing or invalid.
[[nodiscard]] AppConfig loadConfig(const std::filesystem::path& path);

// Saves config as formatted JSON to path; returns true on success.
bool saveConfig(const std::filesystem::path& path, const AppConfig& config);

} // namespace socd

