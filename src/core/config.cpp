#include "core/config.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <string>
#include <unordered_set>

namespace socd {

namespace {

std::string modeToJsonString(SocdMode mode) {
    switch (mode) {
        case SocdMode::LastInputPriority:
            return "LastInputPriority";
        case SocdMode::Neutral:
            return "Neutral";
        case SocdMode::FirstInputPriority:
            return "FirstInputPriority";
    }
    return "LastInputPriority";
}

SocdMode modeFromJsonString(const std::string& value) {
    if (value == "Neutral") {
        return SocdMode::Neutral;
    }
    if (value == "FirstInputPriority") {
        return SocdMode::FirstInputPriority;
    }
    return SocdMode::LastInputPriority;
}

std::string_view inputMethodToJsonString(InputMethod method) noexcept {
    switch (method) {
        case InputMethod::Release:
            return "release";
        case InputMethod::WindowMessage:
            return "window_message";
        case InputMethod::SendInput:
            return "send_input";
    }
    return "window_message";
}

InputMethod inputMethodFromJsonString(std::string_view str) noexcept {
    if (str == "release") {
        return InputMethod::Release;
    }
    if (str == "window_message") {
        return InputMethod::WindowMessage;
    }
    if (str == "send_input" || str == "raw_input") {
        return InputMethod::SendInput;
    }
    return InputMethod::WindowMessage;
}

std::string asciiLower(std::string_view str) {
    std::string out;
    out.reserve(str.size());
    for (unsigned char ch : str) {
        out.push_back(static_cast<char>(std::tolower(ch)));
    }
    return out;
}

SocdProfile parseProfileJson(const nlohmann::json& obj) {
    SocdProfile profile{};

    if (obj.contains("name") && obj["name"].is_string()) {
        std::string name = obj["name"].get<std::string>();
        if (!name.empty()) {
            profile.name = std::move(name);
        }
    }

    if (obj.contains("targetExe") && obj["targetExe"].is_string()) {
        profile.targetExe = normalizeTargetExe(obj["targetExe"].get<std::string>());
    }

    if (obj.contains("enabled") && obj["enabled"].is_boolean()) {
        profile.enabled = obj["enabled"].get<bool>();
    }

    if (obj.contains("mode") && obj["mode"].is_string()) {
        profile.mode = modeFromJsonString(obj["mode"].get<std::string>());
    }

    if (obj.contains("inputMethod") && obj["inputMethod"].is_string()) {
        profile.inputMethod = inputMethodFromJsonString(obj["inputMethod"].get<std::string>());
    }

    if (obj.contains("activationDelayMinMs") && obj["activationDelayMinMs"].is_number_unsigned()) {
        profile.activationDelayMinMs = std::min(
            obj["activationDelayMinMs"].get<std::uint32_t>(),
            SocdProfile::kMaxAllowedActivationDelayMs
        );
    }

    if (obj.contains("activationDelayMaxMs") && obj["activationDelayMaxMs"].is_number_unsigned()) {
        profile.activationDelayMaxMs = std::min(
            obj["activationDelayMaxMs"].get<std::uint32_t>(),
            SocdProfile::kMaxAllowedActivationDelayMs
        );
    }

    if (profile.activationDelayMinMs > profile.activationDelayMaxMs) {
        std::swap(profile.activationDelayMinMs, profile.activationDelayMaxMs);
    }

    if (obj.contains("releaseDelayMinMs") && obj["releaseDelayMinMs"].is_number_unsigned()) {
        profile.releaseDelayMinMs = std::min(
            obj["releaseDelayMinMs"].get<std::uint32_t>(),
            SocdProfile::kMaxAllowedReleaseDelayMs
        );
    }

    if (obj.contains("releaseDelayMaxMs") && obj["releaseDelayMaxMs"].is_number_unsigned()) {
        profile.releaseDelayMaxMs = std::min(
            obj["releaseDelayMaxMs"].get<std::uint32_t>(),
            SocdProfile::kMaxAllowedReleaseDelayMs
        );
    }

    if (profile.releaseDelayMinMs > profile.releaseDelayMaxMs) {
        std::swap(profile.releaseDelayMinMs, profile.releaseDelayMaxMs);
    }

    if (obj.contains("pairs") && obj["pairs"].is_array()) {
        std::vector<KeyPair> parsedPairs;
        std::unordered_set<VirtualKey> usedKeys;

        for (const auto& item : obj["pairs"]) {
            if (!item.is_object()) {
                continue;
            }
            if (!item.contains("first") || !item.contains("second")) {
                continue;
            }
            if (!item["first"].is_number_unsigned() || !item["second"].is_number_unsigned()) {
                continue;
            }

            const VirtualKey first = item["first"].get<VirtualKey>();
            const VirtualKey second = item["second"].get<VirtualKey>();
            if (first > 0xFEu || second > 0xFEu) {
                continue;
            }
            if (first != 0 && second != 0 && first == second) {
                continue;
            }
            if ((first != 0 && usedKeys.contains(first)) || (second != 0 && usedKeys.contains(second))) {
                continue;
            }

            if (first != 0) {
                usedKeys.insert(first);
            }
            if (second != 0) {
                usedKeys.insert(second);
            }
            KeyPair kp{first, second};
            kp.activationDelayMinMs = profile.activationDelayMinMs;
            kp.activationDelayMaxMs = profile.activationDelayMaxMs;
            kp.releaseDelayMinMs = profile.releaseDelayMinMs;
            kp.releaseDelayMaxMs = profile.releaseDelayMaxMs;
            if (item.contains("useCustomDelays") && item["useCustomDelays"].is_boolean()) {
                kp.useCustomDelays = item["useCustomDelays"].get<bool>();
            }
            if (item.contains("activationDelayMinMs") && item["activationDelayMinMs"].is_number_unsigned()) {
                kp.activationDelayMinMs = std::min(
                    item["activationDelayMinMs"].get<std::uint32_t>(),
                    SocdProfile::kMaxAllowedActivationDelayMs
                );
            }
            if (item.contains("activationDelayMaxMs") && item["activationDelayMaxMs"].is_number_unsigned()) {
                kp.activationDelayMaxMs = std::min(
                    item["activationDelayMaxMs"].get<std::uint32_t>(),
                    SocdProfile::kMaxAllowedActivationDelayMs
                );
            }
            if (kp.activationDelayMinMs > kp.activationDelayMaxMs) {
                std::swap(kp.activationDelayMinMs, kp.activationDelayMaxMs);
            }
            if (item.contains("releaseDelayMinMs") && item["releaseDelayMinMs"].is_number_unsigned()) {
                kp.releaseDelayMinMs = std::min(
                    item["releaseDelayMinMs"].get<std::uint32_t>(),
                    SocdProfile::kMaxAllowedReleaseDelayMs
                );
            }
            if (item.contains("releaseDelayMaxMs") && item["releaseDelayMaxMs"].is_number_unsigned()) {
                kp.releaseDelayMaxMs = std::min(
                    item["releaseDelayMaxMs"].get<std::uint32_t>(),
                    SocdProfile::kMaxAllowedReleaseDelayMs
                );
            }
            if (kp.releaseDelayMinMs > kp.releaseDelayMaxMs) {
                std::swap(kp.releaseDelayMinMs, kp.releaseDelayMaxMs);
            }
            parsedPairs.push_back(kp);
        }

        profile.pairs = std::move(parsedPairs);
    }

    return profile;
}

nlohmann::json serializeProfileJson(const SocdProfile& profile) {
    nlohmann::json pairsJson = nlohmann::json::array();
    for (const KeyPair& pair : profile.pairs) {
        nlohmann::json pj = {
            {"first", pair.first},
            {"second", pair.second},
        };
        if (pair.useCustomDelays) {
            const std::uint32_t pActMin = std::min(pair.activationDelayMinMs, SocdProfile::kMaxAllowedActivationDelayMs);
            const std::uint32_t pActMax = std::clamp(pair.activationDelayMaxMs, pActMin, SocdProfile::kMaxAllowedActivationDelayMs);
            const std::uint32_t pRelMin = std::min(pair.releaseDelayMinMs, SocdProfile::kMaxAllowedReleaseDelayMs);
            const std::uint32_t pRelMax = std::clamp(pair.releaseDelayMaxMs, pRelMin, SocdProfile::kMaxAllowedReleaseDelayMs);
            pj["useCustomDelays"] = true;
            pj["activationDelayMinMs"] = pActMin;
            pj["activationDelayMaxMs"] = pActMax;
            pj["releaseDelayMinMs"] = pRelMin;
            pj["releaseDelayMaxMs"] = pRelMax;
        }
        pairsJson.push_back(std::move(pj));
    }

    const std::uint32_t minDelay = std::min(profile.activationDelayMinMs, SocdProfile::kMaxAllowedActivationDelayMs);
    const std::uint32_t maxDelay = std::clamp(
        profile.activationDelayMaxMs,
        minDelay,
        SocdProfile::kMaxAllowedActivationDelayMs
    );
    const std::uint32_t minRelDelay = std::min(profile.releaseDelayMinMs, SocdProfile::kMaxAllowedReleaseDelayMs);
    const std::uint32_t maxRelDelay = std::clamp(
        profile.releaseDelayMaxMs,
        minRelDelay,
        SocdProfile::kMaxAllowedReleaseDelayMs
    );

    return nlohmann::json{
        {"name", profile.name.empty() ? "Default" : profile.name},
        {"targetExe", normalizeTargetExe(profile.targetExe)},
        {"enabled", profile.enabled},
        {"mode", modeToJsonString(profile.mode)},
        {"inputMethod", inputMethodToJsonString(profile.inputMethod)},
        {"pairs", pairsJson},
        {"activationDelayMinMs", minDelay},
        {"activationDelayMaxMs", maxDelay},
        {"releaseDelayMinMs", minRelDelay},
        {"releaseDelayMaxMs", maxRelDelay},
    };
}

} // namespace

std::string normalizeTargetExe(std::string_view raw) {
    // Trim leading/trailing whitespace.
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
        raw.remove_suffix(1);
    }
    if (raw.empty()) {
        return {};
    }

    // Extract filename if a path was provided.
    const std::size_t slash = raw.find_last_of("\\/");
    if (slash != std::string_view::npos) {
        raw.remove_prefix(slash + 1);
    }
    return asciiLower(raw);
}

std::size_t matchProfileForExe(
    const std::vector<SocdProfile>& profiles,
    std::string_view exeName
) noexcept {
    const std::string normalized = normalizeTargetExe(exeName);
    if (!normalized.empty()) {
        for (std::size_t i = 0; i < profiles.size(); ++i) {
            if (!profiles[i].targetExe.empty() && profiles[i].targetExe == normalized) {
                return i;
            }
        }
    }
    for (std::size_t i = 0; i < profiles.size(); ++i) {
        if (profiles[i].targetExe.empty()) {
            return i;
        }
    }
    return profiles.size();
}

AppConfig loadConfig(const std::filesystem::path& path) {
    AppConfig config{};

    std::ifstream in(path);
    if (!in.is_open()) {
        return config;
    }

    nlohmann::json root;
    try {
        in >> root;
    } catch (const std::exception&) {
        return config;
    }

    if (!root.is_object()) {
        return config;
    }

    if (root.contains("enabled") && root["enabled"].is_boolean()) {
        config.enabled = root["enabled"].get<bool>();
    }

    if (root.contains("toggleHotkey") && root["toggleHotkey"].is_number_unsigned()) {
        const auto vk = root["toggleHotkey"].get<VirtualKey>();
        if (vk <= 0xFEu) {
            config.toggleHotkey = vk;
        }
    }

    if (root.contains("startMinimized") && root["startMinimized"].is_boolean()) {
        config.startMinimized = root["startMinimized"].get<bool>();
    }

    if (root.contains("startWithWindows") && root["startWithWindows"].is_boolean()) {
        config.startWithWindows = root["startWithWindows"].get<bool>();
    }

    if (root.contains("profiles") && root["profiles"].is_array()) {
        std::vector<SocdProfile> parsedProfiles;
        for (const auto& item : root["profiles"]) {
            if (item.is_object()) {
                parsedProfiles.push_back(parseProfileJson(item));
            }
        }
        config.profiles = std::move(parsedProfiles);
        if (root.contains("activeProfileIndex") && root["activeProfileIndex"].is_number_unsigned()) {
            const auto idx = root["activeProfileIndex"].get<std::size_t>();
            config.activeProfileIndex = (!config.profiles.empty() && idx < config.profiles.size()) ? idx : 0;
        } else {
            config.activeProfileIndex = 0;
        }
    } else {
        // Migrate legacy single-profile config.json into profiles[0].
        config.profiles = {parseProfileJson(root)};
        config.activeProfileIndex = 0;
    }

    return config;
}

bool saveConfig(const std::filesystem::path& path, const AppConfig& config) {
    nlohmann::json profilesJson = nlohmann::json::array();
    for (const SocdProfile& profile : config.profiles) {
        profilesJson.push_back(serializeProfileJson(profile));
    }

    const std::size_t activeIdx =
        (!config.profiles.empty() && config.activeProfileIndex < config.profiles.size())
            ? config.activeProfileIndex
            : 0;

    nlohmann::json root = {
        {"enabled", config.enabled},
        {"toggleHotkey", config.toggleHotkey},
        {"startMinimized", config.startMinimized},
        {"startWithWindows", config.startWithWindows},
        {"activeProfileIndex", activeIdx},
        {"profiles", profilesJson},
    };

    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }

    try {
        out << root.dump(2) << "\n";
    } catch (const std::exception&) {
        return false;
    }

    return out.good();
}

bool exportProfile(const std::filesystem::path& path, const SocdProfile& profile) {
    const nlohmann::json root = serializeProfileJson(profile);
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    try {
        out << root.dump(2) << "\n";
    } catch (const std::exception&) {
        return false;
    }
    return out.good();
}

std::optional<SocdProfile> importProfile(const std::filesystem::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) {
        return std::nullopt;
    }

    nlohmann::json root;
    try {
        in >> root;
    } catch (const std::exception&) {
        return std::nullopt;
    }

    if (!root.is_object()) {
        return std::nullopt;
    }
    if (!root.contains("name") && !root.contains("pairs") && !root.contains("mode") && !root.contains("targetExe")) {
        return std::nullopt;
    }

    return parseProfileJson(root);
}

} // namespace socd

