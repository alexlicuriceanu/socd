#include "core/config.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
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

} // namespace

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

    if (root.contains("mode") && root["mode"].is_string()) {
        config.mode = modeFromJsonString(root["mode"].get<std::string>());
    }

    if (root.contains("inputMethod") && root["inputMethod"].is_string()) {
        config.inputMethod = inputMethodFromJsonString(root["inputMethod"].get<std::string>());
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

    if (root.contains("activationDelayMinMs") && root["activationDelayMinMs"].is_number_unsigned()) {
        config.activationDelayMinMs = std::min(
            root["activationDelayMinMs"].get<std::uint32_t>(),
            AppConfig::kMaxAllowedActivationDelayMs
        );
    }

    if (root.contains("activationDelayMaxMs") && root["activationDelayMaxMs"].is_number_unsigned()) {
        config.activationDelayMaxMs = std::min(
            root["activationDelayMaxMs"].get<std::uint32_t>(),
            AppConfig::kMaxAllowedActivationDelayMs
        );
    }

    if (config.activationDelayMinMs > config.activationDelayMaxMs) {
        std::swap(config.activationDelayMinMs, config.activationDelayMaxMs);
    }

    if (root.contains("releaseDelayMinMs") && root["releaseDelayMinMs"].is_number_unsigned()) {
        config.releaseDelayMinMs = std::min(
            root["releaseDelayMinMs"].get<std::uint32_t>(),
            AppConfig::kMaxAllowedReleaseDelayMs
        );
    }
    if (root.contains("releaseDelayMaxMs") && root["releaseDelayMaxMs"].is_number_unsigned()) {
        config.releaseDelayMaxMs = std::min(
            root["releaseDelayMaxMs"].get<std::uint32_t>(),
            AppConfig::kMaxAllowedReleaseDelayMs
        );
    }
    if (config.releaseDelayMinMs > config.releaseDelayMaxMs) {
        std::swap(config.releaseDelayMinMs, config.releaseDelayMaxMs);
    }

    if (root.contains("pairs") && root["pairs"].is_array()) {
        std::vector<KeyPair> parsedPairs;
        std::unordered_set<VirtualKey> usedKeys;

        for (const auto& item : root["pairs"]) {
            if (parsedPairs.size() >= SocdEngine::kMaxPairs) {
                break;
            }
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
            if (first == 0 || second == 0 || first == second || first > 0xFEu || second > 0xFEu) {
                continue;
            }
            if (usedKeys.contains(first) || usedKeys.contains(second)) {
                continue;
            }

            usedKeys.insert(first);
            usedKeys.insert(second);
            parsedPairs.push_back(KeyPair{first, second});
        }

        config.pairs = std::move(parsedPairs);
    }

    return config;
}

bool saveConfig(const std::filesystem::path& path, const AppConfig& config) {
    nlohmann::json pairsJson = nlohmann::json::array();
    const std::size_t count = std::min(config.pairs.size(), SocdEngine::kMaxPairs);
    for (std::size_t i = 0; i < count; ++i) {
        pairsJson.push_back({
            {"first", config.pairs[i].first},
            {"second", config.pairs[i].second},
        });
    }

    const std::uint32_t minDelay = std::min(config.activationDelayMinMs, AppConfig::kMaxAllowedActivationDelayMs);
    const std::uint32_t maxDelay = std::clamp(
        config.activationDelayMaxMs,
        minDelay,
        AppConfig::kMaxAllowedActivationDelayMs
    );
    const std::uint32_t minRelDelay = std::min(config.releaseDelayMinMs, AppConfig::kMaxAllowedReleaseDelayMs);
    const std::uint32_t maxRelDelay = std::clamp(
        config.releaseDelayMaxMs,
        minRelDelay,
        AppConfig::kMaxAllowedReleaseDelayMs
    );

    nlohmann::json root = {
        {"enabled", config.enabled},
        {"mode", modeToJsonString(config.mode)},
        {"inputMethod", inputMethodToJsonString(config.inputMethod)},
        {"pairs", pairsJson},
        {"toggleHotkey", config.toggleHotkey},
        {"startMinimized", config.startMinimized},
        {"activationDelayMinMs", minDelay},
        {"activationDelayMaxMs", maxDelay},
        {"releaseDelayMinMs", minRelDelay},
        {"releaseDelayMaxMs", maxRelDelay},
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

} // namespace socd

