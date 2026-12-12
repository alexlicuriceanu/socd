#pragma once

#include "core/socd_engine.hpp"

#include <filesystem>
#include <vector>

namespace socd {

struct AppConfig {
    bool enabled{true};
    SocdMode mode{SocdMode::LastInputPriority};
    std::vector<KeyPair> pairs{
        KeyPair{kVkA, kVkD},
        KeyPair{kVkW, kVkS},
    };
    VirtualKey toggleHotkey{0x77}; // VK_F8
    bool startMinimized{false};
};

// Loads config from path; returns defaults if the file is missing or invalid.
[[nodiscard]] AppConfig loadConfig(const std::filesystem::path& path);

// Saves config as formatted JSON to path; returns true on success.
bool saveConfig(const std::filesystem::path& path, const AppConfig& config);

} // namespace socd

