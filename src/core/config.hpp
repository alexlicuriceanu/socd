#pragma once

#include "core/socd_engine.hpp"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace socd {

struct SocdProfile {
    static constexpr std::uint32_t kDefaultActivationDelayMinMs = 0;
    static constexpr std::uint32_t kDefaultActivationDelayMaxMs = 0;
    static constexpr std::uint32_t kMaxAllowedActivationDelayMs = 1000;
    static constexpr std::uint32_t kDefaultReleaseDelayMinMs = 0;
    static constexpr std::uint32_t kDefaultReleaseDelayMaxMs = 0;
    static constexpr std::uint32_t kMaxAllowedReleaseDelayMs = 100;

    std::string name{"Default"};
    std::string targetExe{}; // Lowercase exe filename (e.g. "cs2.exe"), or empty for Global
    bool enabled{true};
    SocdMode mode{SocdMode::LastInputPriority};
    InputMethod inputMethod{InputMethod::Release};
    std::vector<KeyPair> pairs{
        KeyPair{kVkA, kVkD},
        KeyPair{kVkW, kVkS},
    };
    std::uint32_t activationDelayMinMs{kDefaultActivationDelayMinMs};
    std::uint32_t activationDelayMaxMs{kDefaultActivationDelayMaxMs};
    std::uint32_t releaseDelayMinMs{kDefaultReleaseDelayMinMs};
    std::uint32_t releaseDelayMaxMs{kDefaultReleaseDelayMaxMs};

    [[nodiscard]] bool isGlobal() const noexcept { return targetExe.empty(); }
    bool operator==(const SocdProfile&) const = default;
};

struct AppConfig {
    static constexpr std::uint32_t kDefaultActivationDelayMinMs = SocdProfile::kDefaultActivationDelayMinMs;
    static constexpr std::uint32_t kDefaultActivationDelayMaxMs = SocdProfile::kDefaultActivationDelayMaxMs;
    static constexpr std::uint32_t kMaxAllowedActivationDelayMs = SocdProfile::kMaxAllowedActivationDelayMs;
    static constexpr std::uint32_t kDefaultReleaseDelayMinMs = SocdProfile::kDefaultReleaseDelayMinMs;
    static constexpr std::uint32_t kDefaultReleaseDelayMaxMs = SocdProfile::kDefaultReleaseDelayMaxMs;
    static constexpr std::uint32_t kMaxAllowedReleaseDelayMs = SocdProfile::kMaxAllowedReleaseDelayMs;

    bool enabled{true}; // Master SOCD enable toggle
    VirtualKey toggleHotkey{0}; // None by default
    bool startMinimized{false};
    bool startWithWindows{false};
    std::vector<SocdProfile> profiles{SocdProfile{}};
    std::size_t activeProfileIndex{0};

    [[nodiscard]] bool hasActiveProfile() const noexcept {
        return !profiles.empty() && activeProfileIndex < profiles.size();
    }

    [[nodiscard]] SocdProfile& activeProfile() noexcept {
        if (profiles.empty()) {
            profiles.emplace_back();
        }
        if (activeProfileIndex >= profiles.size()) {
            activeProfileIndex = 0;
        }
        return profiles[activeProfileIndex];
    }

    [[nodiscard]] const SocdProfile& activeProfile() const noexcept {
        static const SocdProfile kFallback{};
        if (profiles.empty()) {
            return kFallback;
        }
        const std::size_t idx = (activeProfileIndex < profiles.size()) ? activeProfileIndex : 0;
        return profiles[idx];
    }
};

// Normalizes a user-provided path or executable name to a lowercase filename (or empty for Global).
[[nodiscard]] std::string normalizeTargetExe(std::string_view raw);

// Returns the index of the profile matching exeName (case-insensitive), or the first Global profile,
// or profiles.size() if no profile applies.
[[nodiscard]] std::size_t matchProfileForExe(
    const std::vector<SocdProfile>& profiles,
    std::string_view exeName
) noexcept;

// Loads config from path; returns defaults if the file is missing or invalid.
[[nodiscard]] AppConfig loadConfig(const std::filesystem::path& path);

// Saves config as formatted JSON to path; returns true on success.
bool saveConfig(const std::filesystem::path& path, const AppConfig& config);

// Exports a single profile as formatted JSON to path; returns true on success.
bool exportProfile(const std::filesystem::path& path, const SocdProfile& profile);

// Imports a single profile from a JSON file; returns std::nullopt on error.
[[nodiscard]] std::optional<SocdProfile> importProfile(const std::filesystem::path& path);

} // namespace socd

