#include <iostream>
#include <windows.h>
#include <imgui.h>
#include <nlohmann/json.hpp>

int main() {
    nlohmann::json status = {
        { "imgui_version", IMGUI_VERSION },
        { "ready", true }
    };

    std::cout << status.dump(2) << "\n";
    return 0;
}