#include "ui/app_window.hpp"

#include <commdlg.h>
#include <dwmapi.h>
#include <tlhelp32.h>
#include <imgui.h>
#include <imgui_freetype.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_set>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace socd::ui {

namespace {

constexpr wchar_t kWindowClassName[] = L"Cs2SocdUtilityWindowClass";
constexpr wchar_t kWindowTitle[] = L"SOCD";
constexpr UINT kMsgTrayIcon = WM_APP + 100;
constexpr UINT kTrayIconId = 1;

constexpr UINT_PTR kCmdTrayShow = 1001;
constexpr UINT_PTR kCmdTrayToggle = 1002;
constexpr UINT_PTR kCmdTrayExit = 1003;
constexpr WORD kResIdAppIcon = 101;
constexpr WORD kResIdGithubIcon = 102;
constexpr WORD kResIdPaypalIcon = 103;
constexpr WORD kResIdTemplateCs2Icon = 104;

constexpr int kInitialWindowWidth = 840;
constexpr int kInitialWindowHeight = 575;
constexpr int kMinWindowWidth = 680;
constexpr int kMinWindowHeight = 440;

bool applyStartWithWindowsRegistry(bool enable) noexcept {
    HKEY runKey = nullptr;
    const LONG openRes = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
        0,
        KEY_SET_VALUE,
        &runKey
    );
    if (openRes != ERROR_SUCCESS || runKey == nullptr) {
        return false;
    }

    constexpr wchar_t kValueName[] = L"SOCD";
    bool ok = false;
    if (enable) {
        std::array<wchar_t, 512> exePath{};
        const DWORD len = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
        if (len > 0 && len < exePath.size() - 2) {
            std::wstring quoted = L"\"";
            quoted.append(exePath.data(), len);
            quoted.push_back(L'"');
            const DWORD byteSize = static_cast<DWORD>((quoted.size() + 1) * sizeof(wchar_t));
            ok = (RegSetValueExW(
                      runKey,
                      kValueName,
                      0,
                      REG_SZ,
                      reinterpret_cast<const BYTE*>(quoted.c_str()),
                      byteSize
                  ) == ERROR_SUCCESS);
        }
    } else {
        const LONG delRes = RegDeleteValueW(runKey, kValueName);
        ok = (delRes == ERROR_SUCCESS || delRes == ERROR_FILE_NOT_FOUND);
    }

    RegCloseKey(runKey);
    return ok;
}

[[nodiscard]] std::string browseForExecutableName(HWND owner) {
    std::array<wchar_t, 512> fileBuf{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(OPENFILENAMEW);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Executable Files (*.exe)\0*.exe\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn) == FALSE) {
        return {};
    }

    const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, fileBuf.data(), -1, nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 1) {
        return {};
    }
    std::string utf8Path(static_cast<std::size_t>(utf8Len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, fileBuf.data(), -1, utf8Path.data(), utf8Len, nullptr, nullptr);
    return socd::normalizeTargetExe(utf8Path);
}

[[nodiscard]] std::filesystem::path browseForImportJson(HWND owner) {
    std::array<wchar_t, 512> fileBuf{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(OPENFILENAMEW);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Profile JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn) == FALSE) {
        return {};
    }
    return std::filesystem::path(fileBuf.data());
}

[[nodiscard]] std::filesystem::path browseForExportJson(HWND owner, const std::string& defaultStem) {
    std::array<wchar_t, 512> fileBuf{};
    std::string safeName = defaultStem.empty() ? "profile" : defaultStem;
    for (char& ch : safeName) {
        if (ch == '\\' || ch == '/' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            ch = '_';
        }
    }
    safeName += ".json";
    const int wLen = MultiByteToWideChar(CP_UTF8, 0, safeName.c_str(), -1, fileBuf.data(), static_cast<int>(fileBuf.size()));
    if (wLen <= 0) {
        fileBuf[0] = L'\0';
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(OPENFILENAMEW);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Profile JSON (*.json)\0*.json\0All Files (*.*)\0*.*\0";
    ofn.lpstrDefExt = L"json";
    ofn.lpstrFile = fileBuf.data();
    ofn.nMaxFile = static_cast<DWORD>(fileBuf.size());
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetSaveFileNameW(&ofn) == FALSE) {
        return {};
    }
    return std::filesystem::path(fileBuf.data());
}

[[nodiscard]] std::string truncateTextToWidth(std::string_view text, float maxWidth) {
    if (maxWidth <= 0.0f) {
        return {};
    }
    const std::string full(text);
    if (ImGui::CalcTextSize(full.c_str()).x <= maxWidth) {
        return full;
    }

    constexpr const char* kEllipsis = "...";
    const float ellipsisW = ImGui::CalcTextSize(kEllipsis).x;
    if (ellipsisW >= maxWidth) {
        return kEllipsis;
    }

    std::size_t len = full.size();
    while (len > 0) {
        --len;
        // Avoid splitting multi-byte UTF-8 continuation bytes.
        while (len > 0 && (static_cast<unsigned char>(full[len]) & 0xC0u) == 0x80u) {
            --len;
        }
        std::string candidate = full.substr(0, len) + kEllipsis;
        if (ImGui::CalcTextSize(candidate.c_str()).x <= maxWidth) {
            return candidate;
        }
    }
    return kEllipsis;
}

[[nodiscard]] ID3D11ShaderResourceView* createIconTextureFromHIcon(ID3D11Device* device, HICON hIcon, int size = 16) {
    if (device == nullptr || hIcon == nullptr || size <= 0) {
        return nullptr;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size; // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (screenDc != nullptr) {
        ReleaseDC(nullptr, screenDc);
    }
    if (memDc == nullptr || dib == nullptr || bits == nullptr) {
        if (dib != nullptr) {
            DeleteObject(dib);
        }
        if (memDc != nullptr) {
            DeleteDC(memDc);
        }
        return nullptr;
    }

    const std::size_t pixelCount = static_cast<std::size_t>(size) * static_cast<std::size_t>(size);
    std::memset(bits, 0, pixelCount * 4);
    HGDIOBJ oldObj = SelectObject(memDc, dib);
    DrawIconEx(memDc, 0, 0, hIcon, size, size, 0, nullptr, DI_NORMAL);
    SelectObject(memDc, oldObj);

    std::vector<std::uint8_t> rgba(pixelCount * 4, 0u);
    const auto* bgra = static_cast<const std::uint8_t*>(bits);
    bool hasAlpha = false;
    for (std::size_t i = 0; i < pixelCount; ++i) {
        const std::uint8_t b = bgra[i * 4 + 0];
        const std::uint8_t g = bgra[i * 4 + 1];
        const std::uint8_t r = bgra[i * 4 + 2];
        const std::uint8_t a = bgra[i * 4 + 3];
        if (a != 0) {
            hasAlpha = true;
        }
        rgba[i * 4 + 0] = r;
        rgba[i * 4 + 1] = g;
        rgba[i * 4 + 2] = b;
        rgba[i * 4 + 3] = a;
    }
    if (!hasAlpha) {
        for (std::size_t i = 0; i < pixelCount; ++i) {
            const std::size_t base = i * 4;
            if ((rgba[base + 0] | rgba[base + 1] | rgba[base + 2]) != 0u) {
                rgba[base + 3] = 255u;
            }
        }
    }

    DeleteObject(dib);
    DeleteDC(memDc);

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = static_cast<UINT>(size);
    desc.Height = static_cast<UINT>(size);
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA initData{};
    initData.pSysMem = rgba.data();
    initData.SysMemPitch = static_cast<UINT>(size * 4);

    ID3D11Texture2D* tex = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, &initData, &tex)) || tex == nullptr) {
        return nullptr;
    }

    ID3D11ShaderResourceView* srv = nullptr;
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = desc.Format;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;
    const HRESULT hr = device->CreateShaderResourceView(tex, &srvDesc, &srv);
    tex->Release();
    return SUCCEEDED(hr) ? srv : nullptr;
}

[[nodiscard]] std::vector<std::pair<std::string, std::wstring>> listRunningProcessInfos() {
    std::vector<std::pair<std::string, std::wstring>> result;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return result;
    }

    std::unordered_map<std::string, std::size_t> indexByExe;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(PROCESSENTRY32W);
    if (Process32FirstW(snap, &entry) != FALSE) {
        do {
            const int utf8Len = WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, nullptr, 0, nullptr, nullptr);
            if (utf8Len <= 1) {
                continue;
            }
            std::string exe(static_cast<std::size_t>(utf8Len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, entry.szExeFile, -1, exe.data(), utf8Len, nullptr, nullptr);
            std::string norm = socd::normalizeTargetExe(exe);
            if (norm.empty()) {
                continue;
            }

            std::size_t idx = 0;
            const auto it = indexByExe.find(norm);
            if (it == indexByExe.end()) {
                idx = result.size();
                indexByExe.emplace(norm, idx);
                result.emplace_back(std::move(norm), std::wstring{});
            } else {
                idx = it->second;
                if (!result[idx].second.empty()) {
                    continue;
                }
            }

            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
            if (proc != nullptr) {
                std::array<wchar_t, 512> pathBuf{};
                DWORD size = static_cast<DWORD>(pathBuf.size());
                if (QueryFullProcessImageNameW(proc, 0, pathBuf.data(), &size) != FALSE && size > 0) {
                    result[idx].second.assign(pathBuf.data(), size);
                }
                CloseHandle(proc);
            }
        } while (Process32NextW(snap, &entry) != FALSE);
    }
    CloseHandle(snap);

    std::sort(
        result.begin(),
        result.end(),
        [](const auto& a, const auto& b) { return a.first < b.first; }
    );
    return result;
}

void drawPlusIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float arm = std::round(5.0f * scale);
    const float halfT = std::max(1.0f, std::round(1.0f * scale));
    dl->AddRectFilled(ImVec2(cx - arm, cy - halfT), ImVec2(cx + arm, cy + halfT), color);
    dl->AddRectFilled(ImVec2(cx - halfT, cy - arm), ImVec2(cx + halfT, cy + arm), color);
}

void drawEditIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    // Crisp tilted pencil + subtle writing underline
    // Eraser cap (top-right, CW)
    dl->AddQuadFilled(
        ImVec2(cx + 2.0f * s, cy - 6.0f * s),
        ImVec2(cx + 5.0f * s, cy - 3.0f * s),
        ImVec2(cx + 3.5f * s, cy - 1.5f * s),
        ImVec2(cx + 0.5f * s, cy - 4.5f * s),
        color
    );
    // Pencil barrel (middle, CW, 1px gap from eraser)
    dl->AddQuadFilled(
        ImVec2(cx - 0.5f * s, cy - 3.5f * s),
        ImVec2(cx + 2.5f * s, cy - 0.5f * s),
        ImVec2(cx - 2.0f * s, cy + 4.0f * s),
        ImVec2(cx - 5.0f * s, cy + 1.0f * s),
        color
    );
    // Pointed tip (bottom-left, CW)
    dl->AddTriangleFilled(
        ImVec2(cx - 6.0f * s, cy + 5.0f * s),
        ImVec2(cx - 5.5f * s, cy + 2.0f * s),
        ImVec2(cx - 3.0f * s, cy + 4.5f * s),
        color
    );
    // Writing baseline (bottom-right)
    dl->AddRectFilled(ImVec2(cx - 1.0f * s, cy + 4.5f * s), ImVec2(cx + 6.0f * s, cy + 5.5f * s), color);
}

void drawTrashIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    // Lid + handle
    dl->AddLine(ImVec2(cx - 5.0f * s, cy - 3.0f * s), ImVec2(cx + 5.0f * s, cy - 3.0f * s), color, 1.4f * s);
    dl->AddLine(ImVec2(cx - 2.0f * s, cy - 5.0f * s), ImVec2(cx + 2.0f * s, cy - 5.0f * s), color, 1.4f * s);
    // Body
    dl->AddRect(ImVec2(cx - 4.0f * s, cy - 2.0f * s), ImVec2(cx + 4.0f * s, cy + 5.0f * s), color, 1.0f * s, 0, 1.3f * s);
    // Inner slats
    dl->AddLine(ImVec2(cx - 1.5f * s, cy), ImVec2(cx - 1.5f * s, cy + 3.5f * s), color, 1.1f * s);
    dl->AddLine(ImVec2(cx + 1.5f * s, cy), ImVec2(cx + 1.5f * s, cy + 3.5f * s), color, 1.1f * s);
}

void drawDuplicateIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    // Back sheet (top-left)
    dl->AddLine(ImVec2(cx - 4.5f * s, cy - 4.5f * s), ImVec2(cx + 1.5f * s, cy - 4.5f * s), color, 1.3f * s);
    dl->AddLine(ImVec2(cx - 4.5f * s, cy - 4.5f * s), ImVec2(cx - 4.5f * s, cy + 1.5f * s), color, 1.3f * s);
    // Front sheet (bottom-right)
    dl->AddRect(ImVec2(cx - 1.5f * s, cy - 1.5f * s), ImVec2(cx + 4.5f * s, cy + 4.5f * s), color, 1.0f * s, 0, 1.3f * s);
}

void drawImportIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    // Bottom tray
    dl->AddLine(ImVec2(cx - 5.0f * s, cy + 2.0f * s), ImVec2(cx - 5.0f * s, cy + 5.0f * s), color, 1.4f * s);
    dl->AddLine(ImVec2(cx - 5.0f * s, cy + 5.0f * s), ImVec2(cx + 5.0f * s, cy + 5.0f * s), color, 1.4f * s);
    dl->AddLine(ImVec2(cx + 5.0f * s, cy + 5.0f * s), ImVec2(cx + 5.0f * s, cy + 2.0f * s), color, 1.4f * s);
    // Down arrow (CW)
    dl->AddRectFilled(ImVec2(cx - 1.0f * s, cy - 5.0f * s), ImVec2(cx + 1.0f * s, cy - 0.5f * s), color);
    dl->AddTriangleFilled(
        ImVec2(cx, cy + 2.5f * s),
        ImVec2(cx - 3.5f * s, cy - 1.0f * s),
        ImVec2(cx + 3.5f * s, cy - 1.0f * s),
        color
    );
}

void drawExportIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    // Bottom tray
    dl->AddLine(ImVec2(cx - 5.0f * s, cy + 2.0f * s), ImVec2(cx - 5.0f * s, cy + 5.0f * s), color, 1.4f * s);
    dl->AddLine(ImVec2(cx - 5.0f * s, cy + 5.0f * s), ImVec2(cx + 5.0f * s, cy + 5.0f * s), color, 1.4f * s);
    dl->AddLine(ImVec2(cx + 5.0f * s, cy + 5.0f * s), ImVec2(cx + 5.0f * s, cy + 2.0f * s), color, 1.4f * s);
    // Up arrow (CW)
    dl->AddRectFilled(ImVec2(cx - 1.0f * s, cy - 2.0f * s), ImVec2(cx + 1.0f * s, cy + 2.5f * s), color);
    dl->AddTriangleFilled(
        ImVec2(cx, cy - 5.5f * s),
        ImVec2(cx + 3.5f * s, cy - 2.0f * s),
        ImVec2(cx - 3.5f * s, cy - 2.0f * s),
        color
    );
}

void showCompactTooltip(const char* text) {
    const ImGuiStyle& st = ImGui::GetStyle();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(std::floor(st.FramePadding.x * 0.8f), st.FramePadding.y));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, st.PopupRounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(text);
    ImGui::EndTooltip();
    ImGui::PopStyleVar(3);
}

void drawTemplatePlaceholderIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    dl->AddRect(ImVec2(cx - 5.0f * s, cy - 5.0f * s), ImVec2(cx + 5.0f * s, cy + 5.0f * s), color, 2.5f * s, 0, 1.3f * s);
    dl->AddCircleFilled(ImVec2(cx, cy), 1.8f * s, color);
}

void drawSwapIcon(ImDrawList* dl, ImVec2 center, ImU32 color, float scale = 1.0f) {
    const float cx = std::floor(center.x);
    const float cy = std::floor(center.y);
    const float s = scale;
    // Double-headed horizontal arrow (both arrowheads use identical CW winding for symmetric AA)
    dl->AddRectFilled(ImVec2(cx - 4.0f * s, cy - 1.0f * s), ImVec2(cx + 4.0f * s, cy + 1.0f * s), color);
    dl->AddTriangleFilled(
        ImVec2(cx - 8.0f * s, cy),
        ImVec2(cx - 4.0f * s, cy - 4.0f * s),
        ImVec2(cx - 4.0f * s, cy + 4.0f * s),
        color
    );
    dl->AddTriangleFilled(
        ImVec2(cx + 8.0f * s, cy),
        ImVec2(cx + 4.0f * s, cy + 4.0f * s),
        ImVec2(cx + 4.0f * s, cy - 4.0f * s),
        color
    );
}

std::string virtualKeyToName(socd::VirtualKey vk) {
    if (vk == 0) {
        return "None";
    }
    if (vk >= 'A' && vk <= 'Z') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= '0' && vk <= '9') {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return "F" + std::to_string(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return "Num" + std::to_string(vk - VK_NUMPAD0);
    }

    switch (vk) {
        case VK_SPACE: return "Space";
        case VK_TAB: return "Tab";
        case VK_RETURN: return "Enter";
        case VK_BACK: return "Back";
        case VK_ESCAPE: return "Esc";
        case VK_SHIFT:
        case VK_LSHIFT: return "LShift";
        case VK_RSHIFT: return "RShift";
        case VK_CONTROL:
        case VK_LCONTROL: return "LCtrl";
        case VK_RCONTROL: return "RCtrl";
        case VK_MENU:
        case VK_LMENU: return "LAlt";
        case VK_RMENU: return "RAlt";
        case VK_CAPITAL: return "Caps";
        case VK_LEFT: return "Left";
        case VK_RIGHT: return "Right";
        case VK_UP: return "Up";
        case VK_DOWN: return "Down";
        case VK_INSERT: return "Ins";
        case VK_DELETE: return "Del";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PgUp";
        case VK_NEXT: return "PgDn";
        case VK_OEM_3: return "`";
        case VK_OEM_MINUS: return "-";
        case VK_OEM_PLUS: return "=";
        case VK_OEM_4: return "[";
        case VK_OEM_6: return "]";
        case VK_OEM_5: return "\\";
        case VK_OEM_1: return ";";
        case VK_OEM_7: return "'";
        case VK_OEM_COMMA: return ",";
        case VK_OEM_PERIOD: return ".";
        case VK_OEM_2: return "/";
        default: break;
    }

    const UINT scanCode = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    if (scanCode != 0) {
        wchar_t buf[32]{};
        const int len = GetKeyNameTextW(static_cast<LONG>(scanCode << 16), buf, 32);
        if (len > 0) {
            std::string ascii;
            ascii.reserve(static_cast<std::size_t>(len));
            for (int i = 0; i < len; ++i) {
                ascii.push_back(buf[i] < 128 ? static_cast<char>(buf[i]) : '?');
            }
            return ascii;
        }
    }

    char hexBuf[16]{};
    std::snprintf(hexBuf, sizeof(hexBuf), "0x%02X", static_cast<unsigned int>(vk));
    return std::string(hexBuf);
}

void drawKeyCap(
    ImDrawList* drawList,
    ImVec2 pos,
    ImVec2 size,
    const std::string& label,
    bool physicalDown,
    bool logicalDown,
    float scale = 1.0f
) {
    const ImVec2 maxPos(pos.x + size.x, pos.y + size.y);
    const float kRounding = std::floor(7.0f * scale);

    const ImU32 colIdleFill = IM_COL32(45, 45, 48, 255);
    const ImU32 colIdleBorder = IM_COL32(68, 68, 74, 255);
    const ImU32 colIdleText = IM_COL32(212, 212, 212, 255);

    const ImU32 colPhysOutline = IM_COL32(241, 241, 241, 255); // Crisp light outline for physical-only
    const ImU32 colPhysText = IM_COL32(241, 241, 241, 255);

    const ImU32 colLogiFill = IM_COL32(16, 185, 129, 255); // Emerald fill for active logical output
    const ImU32 colLogiBorder = IM_COL32(52, 211, 153, 255);
    const ImU32 colLogiText = IM_COL32(11, 17, 23, 255);

    ImU32 fillCol = colIdleFill;
    ImU32 borderCol = colIdleBorder;
    ImU32 textCol = colIdleText;
    float borderThickness = 1.5f * scale;

    if (logicalDown) {
        fillCol = colLogiFill;
        borderCol = physicalDown ? colPhysOutline : colLogiBorder;
        textCol = colLogiText;
        borderThickness = 2.5f * scale;
    } else if (physicalDown) {
        fillCol = colIdleFill;
        borderCol = colPhysOutline;
        textCol = colPhysText;
        borderThickness = 3.0f * scale;
    }

    drawList->AddRectFilled(pos, maxPos, fillCol, kRounding);
    drawList->AddRect(pos, maxPos, borderCol, kRounding, 0, borderThickness);

    const ImVec2 textSize = ImGui::CalcTextSize(label.c_str());
    const ImVec2 textPos(
        pos.x + (size.x - textSize.x) * 0.5f,
        pos.y + (size.y - textSize.y) * 0.5f
    );
    drawList->AddText(textPos, textCol, label.c_str());
}

} // namespace

AppWindow::AppWindow(
    socd::platform::KeyboardHook& hook,
    socd::AppConfig config,
    std::filesystem::path configPath
)
    : hook_(hook),
      config_(std::move(config)),
      configPath_(std::move(configPath)),
      lastObservedEnabled_(config_.enabled) {
    if (config_.hasActiveProfile()) {
        selectedProfiles_.insert(config_.activeProfileIndex);
    }
}

AppWindow::~AppWindow() {
    removeTrayIcon();

    if (imguiInitialized_) {
        ImGui_ImplDX11_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        imguiInitialized_ = false;
    }

    cleanupDeviceD3D();

    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (instance_ != nullptr) {
        UnregisterClassW(kWindowClassName, instance_);
    }
}

bool AppWindow::initialize(HINSTANCE instance) {
    instance_ = instance;
    ImGui_ImplWin32_EnableDpiAwareness();

    HICON appIconLarge = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(kResIdAppIcon),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON),
        LR_SHARED
    ));
    HICON appIconSmall = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(kResIdAppIcon),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_SHARED
    ));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = &AppWindow::wndProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = (appIconLarge != nullptr) ? appIconLarge : LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = (appIconSmall != nullptr) ? appIconSmall : LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = kWindowClassName;

    if (RegisterClassExW(&wc) == 0) {
        return false;
    }

    RECT rect{0, 0, kInitialWindowWidth, kInitialWindowHeight};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_THICKFRAME | WS_MAXIMIZEBOX;
    AdjustWindowRect(&rect, style, FALSE);

    hwnd_ = CreateWindowExW(
        0,
        kWindowClassName,
        kWindowTitle,
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        rect.right - rect.left,
        rect.bottom - rect.top,
        nullptr,
        nullptr,
        instance_,
        this
    );

    if (hwnd_ == nullptr) {
        return false;
    }

    const float detectedDpi = ImGui_ImplWin32_GetDpiScaleForHwnd(hwnd_);
    dpiScale_ = (detectedDpi >= 0.75f && detectedDpi <= 4.0f) ? detectedDpi : 1.0f;
    {
        RECT scaledRect{
            0,
            0,
            static_cast<LONG>(std::lround(kInitialWindowWidth * dpiScale_)),
            static_cast<LONG>(std::lround(kInitialWindowHeight * dpiScale_))
        };
        AdjustWindowRect(&scaledRect, style, FALSE);
        int targetW = scaledRect.right - scaledRect.left;
        int targetH = scaledRect.bottom - scaledRect.top;

        // Clamp to the active monitor's work area so the window never spawns off-screen on smaller displays.
        if (HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST); mon != nullptr) {
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoW(mon, &mi) != FALSE) {
                const int maxW = static_cast<int>((mi.rcWork.right - mi.rcWork.left) * 0.94);
                const int maxH = static_cast<int>((mi.rcWork.bottom - mi.rcWork.top) * 0.94);
                targetW = std::min(targetW, maxW);
                targetH = std::min(targetH, maxH);
            }
        }

        SetWindowPos(
            hwnd_,
            nullptr,
            0,
            0,
            targetW,
            targetH,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE
        );
    }

    // Match the native Windows title bar to the dark UI theme (Win10 1903+ / Win11).
    {
        constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
        constexpr DWORD kDwmwaCaptionColor = 35;
        constexpr DWORD kDwmwaTextColor = 36;
        const BOOL darkMode = TRUE;
        DwmSetWindowAttribute(hwnd_, kDwmwaUseImmersiveDarkMode, &darkMode, sizeof(darkMode));
        const COLORREF captionCol = RGB(30, 30, 30);
        const COLORREF textCol = RGB(241, 241, 241);
        DwmSetWindowAttribute(hwnd_, kDwmwaCaptionColor, &captionCol, sizeof(captionCol));
        DwmSetWindowAttribute(hwnd_, kDwmwaTextColor, &textCol, sizeof(textCol));
    }

    if (!createDeviceD3D(hwnd_)) {
        cleanupDeviceD3D();
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // Disable imgui.ini creation next to the binary.
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    rebuildFontsForDpi();
    applyDarkTheme();

    ImGui_ImplWin32_Init(hwnd_);
    ImGui_ImplDX11_Init(device_, deviceContext_);
    imguiInitialized_ = true;

    addTrayIcon();

    if (config_.startMinimized) {
        minimizedToTray_ = true;
        ShowWindow(hwnd_, SW_HIDE);
    } else {
        minimizedToTray_ = false;
        ShowWindow(hwnd_, SW_SHOWDEFAULT);
        UpdateWindow(hwnd_);
    }

    return true;
}

int AppWindow::run() {
    bool running = true;
    bool hasRenderedOnce = false;
    int pendingFrames = 4;
    socd::platform::HookStateSnapshot lastRenderedSnap{};
    ULONGLONG lastCaretTick = GetTickCount64();

    while (running) {
        // When hidden in tray or minimized, block on GetMessageW so CPU/GPU usage stays at 0%.
        if (minimizedToTray_ || IsIconic(hwnd_)) {
            MSG msg{};
            const BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
            if (ret <= 0) {
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            pendingFrames = 4;
            continue;
        }

        bool gotUiMessage = false;
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            switch (msg.message) {
                case WM_TIMER:
                case WM_NCHITTEST:
                case WM_SETCURSOR:
                case WM_GETICON:
                case WM_NCMOUSEMOVE:
                    break;
                default:
                    gotUiMessage = true;
                    break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) {
                running = false;
            }
        }

        if (!running) {
            break;
        }

        if (minimizedToTray_ || IsIconic(hwnd_)) {
            continue;
        }

        const socd::platform::HookStateSnapshot currentSnap = hook_.snapshot();
        const bool snapChanged = (!hasRenderedOnce || currentSnap != lastRenderedSnap);
        const bool needsGeometryUpdate = (pendingResizeWidth_ != 0 && pendingResizeHeight_ != 0) || pendingDpiRebuild_;

        if (gotUiMessage || snapChanged || needsGeometryUpdate) {
            pendingFrames = std::max(pendingFrames, 4);
        } else if (imguiInitialized_ && ImGui::GetIO().WantTextInput) {
            // Gently blink the text input caret (~2 Hz) without spinning GPU.
            const ULONGLONG now = GetTickCount64();
            if (now - lastCaretTick >= 450) {
                lastCaretTick = now;
                pendingFrames = 1;
            }
        }

        if (pendingFrames > 0) {
            if (pendingResizeWidth_ != 0 && pendingResizeHeight_ != 0) {
                cleanupRenderTarget();
                swapChain_->ResizeBuffers(0, pendingResizeWidth_, pendingResizeHeight_, DXGI_FORMAT_UNKNOWN, 0);
                pendingResizeWidth_ = 0;
                pendingResizeHeight_ = 0;
                createRenderTarget();
            }

            renderFrame();
            lastRenderedSnap = currentSnap;
            hasRenderedOnce = true;
            --pendingFrames;
        } else {
            // Event-driven idle sleep: wakes immediately on any window/mouse/keyboard message,
            // and polls Live View snapshot at ~60 Hz with zero DX11 rendering when nothing changed.
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 16, QS_ALLINPUT);
        }
    }

    return 0;
}

LRESULT WINAPI AppWindow::wndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* self = static_cast<AppWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }

    auto* self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handleMessage(hWnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

LRESULT AppWindow::handleMessage(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Intercept keypresses during interactive key capture before ImGui consumes them.
    if (captureMode_ != CaptureMode::None && (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN)) {
        const auto vk = static_cast<socd::VirtualKey>(wParam);
        if (vk == VK_ESCAPE) {
            finishCapture(false);
        } else {
            finishCapture(true, vk);
        }
        return 0;
    }

    if (imguiInitialized_ && ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
        return 1;
    }

    switch (msg) {
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            if (mmi != nullptr) {
                RECT minRect{
                    0,
                    0,
                    static_cast<LONG>(std::lround(kMinWindowWidth * dpiScale_)),
                    static_cast<LONG>(std::lround(kMinWindowHeight * dpiScale_))
                };
                const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hWnd, GWL_STYLE));
                AdjustWindowRect(&minRect, style, FALSE);
                mmi->ptMinTrackSize.x = minRect.right - minRect.left;
                mmi->ptMinTrackSize.y = minRect.bottom - minRect.top;
            }
            return 0;
        }

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            if (newDpi >= 72 && newDpi <= 384) {
                dpiScale_ = static_cast<float>(newDpi) / 96.0f;
                pendingDpiRebuild_ = true;
            }
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                SetWindowPos(
                    hWnd,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE
                );
            }
            return 0;
        }

        case WM_PAINT:
            ValidateRect(hWnd, nullptr);
            return 0;

        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) {
                return 0;
            }
            pendingResizeWidth_ = LOWORD(lParam);
            pendingResizeHeight_ = HIWORD(lParam);
            return 0;

        case WM_SYSCOMMAND:
            if ((wParam & 0xFFF0u) == SC_KEYMENU) {
                return 0; // Disable ALT application menu beep.
            }
            break;

        case kMsgTrayIcon:
            if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) {
                restoreFromTray();
                return 0;
            }
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                showTrayContextMenu();
                return 0;
            }
            return 0;

        case WM_COMMAND: {
            const UINT_PTR cmdId = LOWORD(wParam);
            if (cmdId == kCmdTrayShow) {
                restoreFromTray();
                return 0;
            }
            if (cmdId == kCmdTrayToggle) {
                const bool next = !hook_.snapshot().enabled;
                config_.enabled = next;
                lastObservedEnabled_ = next;
                hook_.setEnabled(next);
                updateTrayTooltip(next);
                persistConfig();
                return 0;
            }
            if (cmdId == kCmdTrayExit) {
                PostMessageW(hWnd, WM_CLOSE, 0, 0);
                return 0;
            }
            break;
        }

        case WM_QUERYENDSESSION:
            hook_.stop();
            persistConfig();
            return TRUE;

        case WM_ENDSESSION:
            if (wParam != 0) {
                hook_.stop();
                persistConfig();
            }
            return 0;

        case WM_CLOSE:
            if (captureMode_ != CaptureMode::None) {
                finishCapture(false);
            }
            persistConfig();
            hook_.onWindowClose();
            removeTrayIcon();
            DestroyWindow(hWnd);
            return 0;

        case WM_DESTROY:
            hwnd_ = nullptr;
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

bool AppWindow::createDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = 0;
    sd.BufferDesc.Height = 0;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    UINT createDeviceFlags = 0;
    D3D_FEATURE_LEVEL featureLevel{};
    constexpr D3D_FEATURE_LEVEL featureLevelArray[2] = {
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_0,
    };

    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        createDeviceFlags,
        featureLevelArray,
        2,
        D3D11_SDK_VERSION,
        &sd,
        &swapChain_,
        &device_,
        &featureLevel,
        &deviceContext_
    );

    if (hr == DXGI_ERROR_UNSUPPORTED) {
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            createDeviceFlags,
            featureLevelArray,
            2,
            D3D11_SDK_VERSION,
            &sd,
            &swapChain_,
            &device_,
            &featureLevel,
            &deviceContext_
        );
    }

    if (FAILED(hr)) {
        return false;
    }

    createRenderTarget();
    return true;
}

void AppWindow::cleanupDeviceD3D() {
    clearProcessIcons();
    clearAssetIcons();
    cleanupRenderTarget();
    if (swapChain_ != nullptr) {
        swapChain_->Release();
        swapChain_ = nullptr;
    }
    if (deviceContext_ != nullptr) {
        deviceContext_->Release();
        deviceContext_ = nullptr;
    }
    if (device_ != nullptr) {
        device_->Release();
        device_ = nullptr;
    }
}

void AppWindow::createRenderTarget() {
    ID3D11Texture2D* backBuffer = nullptr;
    if (SUCCEEDED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer))) && backBuffer != nullptr) {
        device_->CreateRenderTargetView(backBuffer, nullptr, &mainRenderTargetView_);
        backBuffer->Release();
    }
}

void AppWindow::cleanupRenderTarget() {
    if (mainRenderTargetView_ != nullptr) {
        mainRenderTargetView_->Release();
        mainRenderTargetView_ = nullptr;
    }
}

void AppWindow::rebuildFontsForDpi() {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();
    io.FontDefault = nullptr;

    std::array<wchar_t, MAX_PATH> winDir{};
    const UINT len = GetWindowsDirectoryW(winDir.data(), static_cast<UINT>(winDir.size()));
    if (len > 0 && len < winDir.size()) {
        const std::filesystem::path fontPath =
            std::filesystem::path(std::wstring_view(winDir.data(), len)) / L"Fonts" / L"segoeui.ttf";
        std::error_code ec;
        if (std::filesystem::exists(fontPath, ec)) {
            ImFontConfig fontCfg{};
            fontCfg.OversampleH = 1;
            fontCfg.OversampleV = 1;
            fontCfg.PixelSnapH = true;
            fontCfg.FontLoaderFlags = 0; // Native TrueType hinting (FT_LOAD_TARGET_NORMAL)
            fontCfg.RasterizerMultiply = 1.25f;
            const float fontSizePx = std::round(16.0f * dpiScale_);
            const std::string utf8FontPath = fontPath.string();
            if (ImFont* segoe = io.Fonts->AddFontFromFileTTF(utf8FontPath.c_str(), fontSizePx, &fontCfg); segoe != nullptr) {
                io.FontDefault = segoe;
            }
        }
    }
}

void AppWindow::applyDarkTheme() {
    ImGui::GetStyle() = ImGuiStyle();
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.ChildRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 6.0f;
    style.GrabRounding = 6.0f;
    style.WindowPadding = ImVec2(14.0f, 14.0f);
    style.FramePadding = ImVec2(9.0f, 4.0f);
    style.ItemSpacing = ImVec2(8.0f, 7.0f);
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.ScaleAllSizes(dpiScale_);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg] = ImVec4(0.118f, 0.118f, 0.118f, 1.00f);       // #1E1E1E (VS Dark)
    colors[ImGuiCol_ChildBg] = ImVec4(0.145f, 0.145f, 0.149f, 1.00f);        // #252526
    colors[ImGuiCol_PopupBg] = ImVec4(0.176f, 0.176f, 0.188f, 1.00f);        // #2D2D30
    colors[ImGuiCol_Border] = ImVec4(0.243f, 0.243f, 0.259f, 1.00f);         // #3E3E42
    colors[ImGuiCol_Separator] = ImVec4(0.243f, 0.243f, 0.259f, 1.00f);      // #3E3E42
    colors[ImGuiCol_FrameBg] = ImVec4(0.200f, 0.200f, 0.216f, 1.00f);        // #333337
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.243f, 0.243f, 0.259f, 1.00f); // #3E3E42
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.290f, 0.290f, 0.314f, 1.00f);  // #4A4A50
    colors[ImGuiCol_Button] = ImVec4(0.200f, 0.200f, 0.216f, 1.00f);         // #333337
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.255f, 0.255f, 0.275f, 1.00f);  // #414146
    colors[ImGuiCol_ButtonActive] = ImVec4(0.302f, 0.302f, 0.325f, 1.00f);   // #4D4D53
    colors[ImGuiCol_CheckMark] = ImVec4(0.063f, 0.725f, 0.506f, 1.00f);      // #10B981
    colors[ImGuiCol_Header] = ImVec4(0.216f, 0.216f, 0.239f, 1.00f);         // #37373D
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.255f, 0.255f, 0.278f, 1.00f);  // #414147
    colors[ImGuiCol_HeaderActive] = ImVec4(0.294f, 0.294f, 0.318f, 1.00f);   // #4B4B51
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.145f, 0.145f, 0.149f, 1.00f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.267f, 0.267f, 0.286f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.345f, 0.345f, 0.369f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.420f, 0.420f, 0.447f, 1.00f);
    colors[ImGuiCol_Text] = ImVec4(1.000f, 1.000f, 1.000f, 1.00f);           // #FFFFFF (crisp white like title bar)
    colors[ImGuiCol_TextDisabled] = ImVec4(0.616f, 0.616f, 0.616f, 1.00f);   // #9D9D9D
}

void AppWindow::renderFrame() {
    const socd::platform::HookStateSnapshot snap = hook_.snapshot();

    // Sync hotkey-driven master enable/disable state back to config and tray tooltip.
    if (captureMode_ == CaptureMode::None && snap.enabled != lastObservedEnabled_) {
        lastObservedEnabled_ = snap.enabled;
        config_.enabled = snap.enabled;
        updateTrayTooltip(snap.enabled);
        persistConfig();
    }

    if (pendingDpiRebuild_) {
        pendingDpiRebuild_ = false;
        rebuildFontsForDpi();
        applyDarkTheme();
        clearAssetIcons();
        clearProcessIcons();
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->Pos);
    ImGui::SetNextWindowSize(viewport->Size);

    constexpr ImGuiWindowFlags kRootFlags =
        ImGuiWindowFlags_NoTitleBar |
        ImGuiWindowFlags_NoResize |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBringToFrontOnFocus;

    ImGui::Begin("SocdRoot", nullptr, kRootFlags);

    if (activePage_ == ActivePage::ProfileEditor) {
        renderProfileEditorPanel();
    } else if (activePage_ == ActivePage::Settings) {
        renderAppSettingsPanel();
    } else {
        // Left column: Profile selector + Live pair view.
        ImGui::BeginChild("LeftColumn", ImVec2(sc(264.0f), 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        renderProfilePanel(snap);
        renderVisualizer(snap);
        ImGui::EndChild();

        ImGui::SameLine();

        // Right column: Master toggle bar + Options.
        ImGui::BeginChild("RightColumn", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        renderMasterTogglePanel(snap);
        renderSettingsPanel(snap);
        ImGui::EndChild();
    }

    ImGui::End();

    ImGui::Render();
    constexpr float kClearColor[4] = {0.118f, 0.118f, 0.118f, 1.0f};
    deviceContext_->OMSetRenderTargets(1, &mainRenderTargetView_, nullptr);
    deviceContext_->ClearRenderTargetView(mainRenderTargetView_, kClearColor);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    swapChain_->Present(1, 0);
}

void AppWindow::renderProfilePanel(const socd::platform::HookStateSnapshot& snap) {
    ImGui::BeginChild(
        "ProfilePanel",
        ImVec2(0.0f, sc(220.0f)),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
    );
    const float btnSize = sc(24.0f);
    const float btnSpacing = sc(3.0f);
    const float rightGroupWidth = btnSize * 6.0f + btnSpacing * 5.0f;
    const float headerStartX = ImGui::GetCursorPosX();
    const float headerStartY = ImGui::GetCursorPosY();
    const float availWidth = ImGui::GetContentRegionAvail().x;
    const float buttonsStartX = headerStartX + std::max(0.0f, availWidth - rightGroupWidth);

    // Draw "Profiles" vertically centered on the 24px button row without polluting SameLine baseline.
    ImGui::SetCursorPos(ImVec2(headerStartX, headerStartY + std::floor((btnSize - ImGui::GetTextLineHeight()) * 0.5f)));
    ImGui::TextUnformatted("Profiles");
    if (ImGui::IsItemHovered()) {
        showCompactTooltip(
            "Per-app profiles switch automatically by foreground .exe.\n"
            "Drag to reorder; Ctrl+Click to select multiple for bulk delete."
        );
    }

    ImGui::SetCursorPos(ImVec2(buttonsStartX, headerStartY));

    const bool multiSelected = selectedProfiles_.size() > 1;
    const bool singleSelected = hasSingleSelectedProfile();
    const bool anySelected = !selectedProfiles_.empty() && !config_.profiles.empty();
    const ImU32 iconActiveCol = IM_COL32(235, 240, 245, 255);
    const ImU32 iconDisabledCol = IM_COL32(120, 128, 140, 160);

    ImDrawList* dl = ImGui::GetWindowDrawList();

    // 1. New Profile (+)
    const bool canNew = !multiSelected;
    if (!canNew) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("##NewProfile", ImVec2(btnSize, btnSize)) && canNew) {
        profileEditorIsEdit_ = false;
        newProfileGlobal_ = false;
        selectedTemplate_ = ProfileTemplate::None;
        newProfileName_.fill('\0');
        newProfileExe_.fill('\0');
        processFilter_.fill('\0');
        runningProcesses_.clear();
        for (auto& [exe, path] : listRunningProcessInfos()) {
            runningProcesses_.push_back(RunningProcessInfo{std::move(exe), std::move(path)});
        }
        activePage_ = ActivePage::ProfileEditor;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        showCompactTooltip("New Profile");
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        drawPlusIcon(dl, ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f), canNew ? iconActiveCol : iconDisabledCol, dpiScale_);
    }
    if (!canNew) {
        ImGui::EndDisabled();
    }

    // 2. Edit Profile
    ImGui::SameLine(0.0f, btnSpacing);
    const bool canEdit = singleSelected;
    if (!canEdit) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("##EditProfile", ImVec2(btnSize, btnSize)) && canEdit) {
        profileEditorIsEdit_ = true;
        selectedTemplate_ = ProfileTemplate::None;
        editingProfileIndex_ = config_.activeProfileIndex;
        const socd::SocdProfile& active = config_.activeProfile();
        newProfileGlobal_ = active.isGlobal();
        newProfileName_.fill('\0');
        std::memcpy(newProfileName_.data(), active.name.data(), std::min(active.name.size(), newProfileName_.size() - 1));
        newProfileExe_.fill('\0');
        std::memcpy(newProfileExe_.data(), active.targetExe.data(), std::min(active.targetExe.size(), newProfileExe_.size() - 1));
        processFilter_.fill('\0');
        runningProcesses_.clear();
        for (auto& [exe, path] : listRunningProcessInfos()) {
            runningProcesses_.push_back(RunningProcessInfo{std::move(exe), std::move(path)});
        }
        activePage_ = ActivePage::ProfileEditor;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        showCompactTooltip("Edit Profile");
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        drawEditIcon(dl, ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f), canEdit ? iconActiveCol : iconDisabledCol, dpiScale_);
    }
    if (!canEdit) {
        ImGui::EndDisabled();
    }

    // 3. Duplicate Profile
    ImGui::SameLine(0.0f, btnSpacing);
    const bool canDup = singleSelected;
    if (!canDup) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("##DupProfile", ImVec2(btnSize, btnSize)) && canDup) {
        socd::SocdProfile copy = config_.activeProfile();
        copy.name = (copy.name.empty() ? "Profile" : copy.name) + " (Copy)";
        const std::size_t insertPos = config_.activeProfileIndex + 1;
        config_.profiles.insert(
            config_.profiles.begin() + static_cast<std::ptrdiff_t>(insertPos),
            std::move(copy)
        );
        config_.activeProfileIndex = insertPos;
        selectedProfiles_.clear();
        selectedProfiles_.insert(insertPos);
        hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
        persistConfig();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        showCompactTooltip("Duplicate Profile");
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        drawDuplicateIcon(dl, ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f), canDup ? iconActiveCol : iconDisabledCol, dpiScale_);
    }
    if (!canDup) {
        ImGui::EndDisabled();
    }

    // 4. Import Profile
    ImGui::SameLine(0.0f, btnSpacing);
    const bool canImport = !multiSelected;
    if (!canImport) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("##ImportProfile", ImVec2(btnSize, btnSize)) && canImport) {
        const std::filesystem::path importPath = browseForImportJson(hwnd_);
        if (!importPath.empty()) {
            if (auto imported = socd::importProfile(importPath); imported.has_value()) {
                config_.profiles.push_back(std::move(*imported));
                config_.activeProfileIndex = config_.profiles.size() - 1;
                selectedProfiles_.clear();
                selectedProfiles_.insert(config_.activeProfileIndex);
                hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
                persistConfig();
            }
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        showCompactTooltip("Import Profile");
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        drawImportIcon(dl, ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f), canImport ? iconActiveCol : iconDisabledCol, dpiScale_);
    }
    if (!canImport) {
        ImGui::EndDisabled();
    }

    // 5. Export Profile
    ImGui::SameLine(0.0f, btnSpacing);
    const bool canExport = singleSelected;
    if (!canExport) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("##ExportProfile", ImVec2(btnSize, btnSize)) && canExport) {
        const socd::SocdProfile& active = config_.activeProfile();
        const std::filesystem::path exportPath = browseForExportJson(hwnd_, active.name);
        if (!exportPath.empty()) {
            (void)socd::exportProfile(exportPath, active);
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        showCompactTooltip("Export Profile");
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        drawExportIcon(dl, ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f), canExport ? iconActiveCol : iconDisabledCol, dpiScale_);
    }
    if (!canExport) {
        ImGui::EndDisabled();
    }

    // 6. Delete Profile(s)
    ImGui::SameLine(0.0f, btnSpacing);
    const bool canDelete = anySelected;
    if (!canDelete) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("##DelProfile", ImVec2(btnSize, btnSize)) && canDelete) {
        std::vector<std::size_t> toDelete;
        toDelete.reserve(selectedProfiles_.size());
        for (std::size_t idx : selectedProfiles_) {
            if (idx < config_.profiles.size()) {
                toDelete.push_back(idx);
            }
        }
        std::sort(toDelete.begin(), toDelete.end(), std::greater<std::size_t>{});
        for (std::size_t idx : toDelete) {
            config_.profiles.erase(config_.profiles.begin() + static_cast<std::ptrdiff_t>(idx));
        }
        selectedProfiles_.clear();
        if (config_.profiles.empty()) {
            config_.activeProfileIndex = 0;
        } else {
            if (config_.activeProfileIndex >= config_.profiles.size()) {
                config_.activeProfileIndex = config_.profiles.size() - 1;
            }
            selectedProfiles_.insert(config_.activeProfileIndex);
        }
        activePage_ = ActivePage::Main;
        hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
        persistConfig();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        showCompactTooltip(multiSelected ? "Delete Selected Profiles" : "Delete Profile");
    }
    {
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        const ImU32 trashCol = canDelete ? IM_COL32(248, 113, 113, 255) : iconDisabledCol;
        drawTrashIcon(dl, ImVec2((bMin.x + bMax.x) * 0.5f, (bMin.y + bMax.y) * 0.5f), trashCol, dpiScale_);
    }
    if (!canDelete) {
        ImGui::EndDisabled();
    }
    ImGui::Separator();

    ImGui::BeginChild("ProfileList", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    const float listTextMaxW = std::max(sc(40.0f), ImGui::GetContentRegionAvail().x - sc(16.0f));
    std::size_t dragSrcIdx = config_.profiles.size();
    std::size_t dragDstIdx = config_.profiles.size();

    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    ImDrawList* listDl = ImGui::GetWindowDrawList();

    for (std::size_t i = 0; i < config_.profiles.size(); ++i) {
        const socd::SocdProfile& p = config_.profiles[i];
        const bool isSelected = selectedProfiles_.contains(i);
        const bool isLive = (i == snap.activeProfileIndex);
        const std::string& rawName = p.name.empty() ? std::string("Unnamed") : p.name;
        const std::string displayName = truncateTextToWidth(rawName, isLive ? (listTextMaxW - sc(14.0f)) : listTextMaxW);
        const std::string selectableId = "##ProfileItem" + std::to_string(i);

        listDl->ChannelsSplit(2);
        listDl->ChannelsSetCurrent(1);
        const bool clicked = ImGui::Selectable(selectableId.c_str(), isSelected, ImGuiSelectableFlags_None, ImVec2(0.0f, sc(24.0f)));
        const bool hovered = ImGui::IsItemHovered();
        const ImVec2 itemMin = ImGui::GetItemRectMin();
        const ImVec2 itemMax = ImGui::GetItemRectMax();

        listDl->ChannelsSetCurrent(0);
        if (isSelected) {
            const ImU32 fillCol = hovered ? IM_COL32(66, 66, 72, 255) : IM_COL32(55, 55, 61, 255);
            listDl->AddRectFilled(itemMin, itemMax, fillCol, sc(5.0f));
        } else if (hovered) {
            listDl->AddRectFilled(itemMin, itemMax, IM_COL32(48, 48, 52, 255), sc(5.0f));
        }
        listDl->ChannelsSetCurrent(1);
        const float textY = std::floor(itemMin.y + (itemMax.y - itemMin.y - ImGui::GetTextLineHeight()) * 0.5f);
        listDl->AddText(ImVec2(itemMin.x + sc(8.0f), textY), ImGui::GetColorU32(ImGuiCol_Text), displayName.c_str());
        listDl->ChannelsMerge();

        if (clicked) {
            if (ImGui::GetIO().KeyCtrl) {
                if (selectedProfiles_.contains(i)) {
                    selectedProfiles_.erase(i);
                } else {
                    selectedProfiles_.insert(i);
                }
                if (selectedProfiles_.size() == 1) {
                    config_.activeProfileIndex = *selectedProfiles_.begin();
                    hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
                    persistConfig();
                }
            } else {
                selectedProfiles_.clear();
                selectedProfiles_.insert(i);
                config_.activeProfileIndex = i;
                activePage_ = ActivePage::Main;
                hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
                persistConfig();
            }
        }
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
            ImGui::SetDragDropPayload("SOCD_PROFILE_IDX", &i, sizeof(std::size_t));
            ImGui::TextUnformatted(rawName.c_str());
            ImGui::EndDragDropSource();
        }
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("SOCD_PROFILE_IDX")) {
                if (payload->DataSize == sizeof(std::size_t)) {
                    const std::size_t src = *static_cast<const std::size_t*>(payload->Data);
                    if (src < config_.profiles.size() && src != i) {
                        dragSrcIdx = src;
                        dragDstIdx = i;
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        if (isLive) {
            listDl->AddCircleFilled(
                ImVec2(itemMax.x - sc(7.0f), (itemMin.y + itemMax.y) * 0.5f),
                3.5f * dpiScale_,
                IM_COL32(16, 185, 129, 255)
            );
        }
        if (hovered) {
            std::string tip = rawName + " (" + (p.isGlobal() ? std::string("Global") : p.targetExe) + ")";
            if (isLive) {
                tip += " [Active]";
            }
            showCompactTooltip(tip.c_str());
        }
    }
    ImGui::PopStyleColor(3);

    if (dragSrcIdx < config_.profiles.size() && dragDstIdx < config_.profiles.size() && dragSrcIdx != dragDstIdx) {
        socd::SocdProfile moved = std::move(config_.profiles[dragSrcIdx]);
        config_.profiles.erase(config_.profiles.begin() + static_cast<std::ptrdiff_t>(dragSrcIdx));
        config_.profiles.insert(config_.profiles.begin() + static_cast<std::ptrdiff_t>(dragDstIdx), std::move(moved));
        config_.activeProfileIndex = dragDstIdx;
        selectedProfiles_.clear();
        selectedProfiles_.insert(dragDstIdx);
        hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
        persistConfig();
    }

    ImGui::EndChild();

    ImGui::EndChild();
}

void AppWindow::renderProfileEditorPanel() {
    const float footerBtnH = std::max(sc(26.0f), ImGui::GetFrameHeight());
    const float footerBarH = footerBtnH + ImGui::GetStyle().WindowPadding.y * 2.0f;
    const float mainPaneH = std::max(sc(120.0f), ImGui::GetContentRegionAvail().y - footerBarH - ImGui::GetStyle().ItemSpacing.y);
    ImGui::BeginChild(
        "ProfileEditorPanel",
        ImVec2(0.0f, mainPaneH),
        ImGuiChildFlags_Borders
    );

    ImGui::TextUnformatted(profileEditorIsEdit_ ? "Edit Profile" : "New Profile");
    ImGui::Separator();

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Templates:");
    ImGui::SameLine();
    {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 iconCol = IM_COL32(228, 228, 231, 255);
        const float kTplBtnW = sc(104.0f);
        const float kTplBtnH = sc(26.0f);
        const float kTplIconSize = sc(16.0f);

        auto drawTemplateButtonIcon = [&](const char* iconName, ImVec2 bMin, ImVec2 bMax) {
            const float centerX = std::floor(bMin.x + sc(16.0f));
            const float centerY = std::floor((bMin.y + bMax.y) * 0.5f);
            if (ID3D11ShaderResourceView* srv = getOrLoadAssetIcon(std::string("templates/") + iconName); srv != nullptr) {
                const float half = std::floor(kTplIconSize * 0.5f);
                dl->AddImage(
                    reinterpret_cast<ImTextureID>(srv),
                    ImVec2(centerX - half, centerY - half),
                    ImVec2(centerX - half + kTplIconSize, centerY - half + kTplIconSize)
                );
            } else {
                drawTemplatePlaceholderIcon(dl, ImVec2(centerX, centerY), iconCol, dpiScale_);
            }
        };

        if (ImGui::Button("     Default##TplDefault", ImVec2(kTplBtnW, kTplBtnH))) {
            selectedTemplate_ = ProfileTemplate::Default;
            newProfileGlobal_ = true;
            newProfileName_.fill('\0');
            std::memcpy(newProfileName_.data(), "Default", 7);
            newProfileExe_.fill('\0');
        }
        drawTemplateButtonIcon("default", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());

        ImGui::SameLine();
        if (ImGui::Button("     CS2##TplCs2", ImVec2(kTplBtnW, kTplBtnH))) {
            selectedTemplate_ = ProfileTemplate::Cs2;
            newProfileGlobal_ = false;
            newProfileName_.fill('\0');
            std::memcpy(newProfileName_.data(), "CS2", 3);
            newProfileExe_.fill('\0');
            std::memcpy(newProfileExe_.data(), "cs2.exe", 7);
        }
        drawTemplateButtonIcon("cs2", ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
    }

    ImGui::TextUnformatted("Profile Name");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##NewProfileName", "e.g. CS2, Valorant", newProfileName_.data(), newProfileName_.size());

    ImGui::Checkbox("Enable Globally", &newProfileGlobal_);
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Runs system-wide whenever the foreground app has no dedicated profile.");
    }
    if (newProfileGlobal_) {
        ImGui::TextDisabled("Runs system-wide unless the foreground app has its own profile.");
    } else {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Running Processes");
        ImGui::SameLine();
        if (ImGui::Button("Refresh##RefreshProcs", ImVec2(sc(80.0f), 0.0f))) {
            runningProcesses_.clear();
            for (auto& [exe, path] : listRunningProcessInfos()) {
                runningProcesses_.push_back(RunningProcessInfo{std::move(exe), std::move(path)});
            }
        }

        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##ProcFilter", "Filter processes...", processFilter_.data(), processFilter_.size());
        const std::string filterNorm = socd::normalizeTargetExe(processFilter_.data());

        const float targetExeSectionH = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeight() + sc(14.0f);
        const float listH = std::max(sc(100.0f), ImGui::GetContentRegionAvail().y - targetExeSectionH);
        ImGui::BeginChild("RunningProcList", ImVec2(0.0f, listH), ImGuiChildFlags_Borders);
        const std::string currentExe = socd::normalizeTargetExe(newProfileExe_.data());
        const float kIconSize = sc(16.0f);
        const float kRowH = std::max(sc(22.0f), ImGui::GetTextLineHeight() + sc(4.0f));
        for (std::size_t i = 0; i < runningProcesses_.size(); ++i) {
            const RunningProcessInfo& proc = runningProcesses_[i];
            if (!filterNorm.empty() && proc.exeName.find(filterNorm) == std::string::npos) {
                continue;
            }
            const bool selected = (!currentExe.empty() && currentExe == proc.exeName);

            ImGui::PushID(static_cast<int>(i));
            const ImVec2 rowStart = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##ProcRow", selected, ImGuiSelectableFlags_None, ImVec2(0.0f, kRowH))) {
                newProfileExe_.fill('\0');
                const std::size_t len = std::min(proc.exeName.size(), newProfileExe_.size() - 1);
                std::memcpy(newProfileExe_.data(), proc.exeName.data(), len);
                if (newProfileName_[0] == '\0') {
                    const std::size_t dot = proc.exeName.rfind('.');
                    const std::string stem = (dot != std::string::npos) ? proc.exeName.substr(0, dot) : proc.exeName;
                    const std::size_t nameLen = std::min(stem.size(), newProfileName_.size() - 1);
                    std::memcpy(newProfileName_.data(), stem.data(), nameLen);
                }
            }

            if (ImGui::IsItemVisible()) {
                ID3D11ShaderResourceView* iconSrv = getOrLoadProcessIcon(proc);
                ImDrawList* listDl = ImGui::GetWindowDrawList();
                const float iconY = std::floor(rowStart.y + (kRowH - kIconSize) * 0.5f);
                if (iconSrv != nullptr) {
                    listDl->AddImage(
                        reinterpret_cast<ImTextureID>(iconSrv),
                        ImVec2(rowStart.x + sc(2.0f), iconY),
                        ImVec2(rowStart.x + sc(2.0f) + kIconSize, iconY + kIconSize)
                    );
                } else {
                    listDl->AddRect(
                        ImVec2(rowStart.x + sc(4.0f), iconY + sc(2.0f)),
                        ImVec2(rowStart.x + kIconSize, iconY + kIconSize - sc(2.0f)),
                        IM_COL32(100, 110, 125, 160),
                        sc(2.0f)
                    );
                }
                const float textY = std::floor(rowStart.y + (kRowH - ImGui::GetTextLineHeight()) * 0.5f);
                listDl->AddText(
                    ImVec2(rowStart.x + kIconSize + sc(8.0f), textY),
                    ImGui::GetColorU32(ImGuiCol_Text),
                    proc.exeName.c_str()
                );
            }
            ImGui::PopID();
        }
        ImGui::EndChild();

        ImGui::Spacing();
        ImGui::TextUnformatted("Target Executable (.exe)");
        const float browseW = sc(90.0f);
        ImGui::SetNextItemWidth(std::max(sc(120.0f), ImGui::GetContentRegionAvail().x - browseW - ImGui::GetStyle().ItemSpacing.x));
        ImGui::InputTextWithHint("##NewProfileExe", "e.g. cs2.exe", newProfileExe_.data(), newProfileExe_.size());
        ImGui::SameLine();
        if (ImGui::Button("Browse##EditorBrowse", ImVec2(browseW, 0.0f))) {
            const std::string chosen = browseForExecutableName(hwnd_);
            if (!chosen.empty()) {
                newProfileExe_.fill('\0');
                const std::size_t len = std::min(chosen.size(), newProfileExe_.size() - 1);
                std::memcpy(newProfileExe_.data(), chosen.data(), len);
                if (newProfileName_[0] == '\0') {
                    const std::size_t dot = chosen.rfind('.');
                    const std::string stem = (dot != std::string::npos) ? chosen.substr(0, dot) : chosen;
                    const std::size_t nameLen = std::min(stem.size(), newProfileName_.size() - 1);
                    std::memcpy(newProfileName_.data(), stem.data(), nameLen);
                }
            }
        }
    }

    ImGui::EndChild();

    // Separate, always-visible footer pane for Create/Save and Cancel.
    ImGui::BeginChild(
        "ProfileEditorFooter",
        ImVec2(0.0f, footerBarH),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
    );

    const std::string targetNorm = newProfileGlobal_ ? std::string{} : socd::normalizeTargetExe(newProfileExe_.data());
    const bool canSave = newProfileGlobal_ || !targetNorm.empty();
    if (!canSave) {
        ImGui::BeginDisabled();
    }
    const char* actionLabel = profileEditorIsEdit_ ? "Save##SaveProfile" : "Create##CreateProfile";
    if (ImGui::Button(actionLabel, ImVec2(sc(100.0f), footerBtnH)) && canSave) {
        std::string profName = newProfileName_.data();
        if (profName.empty()) {
            if (newProfileGlobal_) {
                profName = "Global";
            } else {
                const std::size_t dot = targetNorm.rfind('.');
                profName = (dot != std::string::npos) ? targetNorm.substr(0, dot) : targetNorm;
            }
        }
        auto applySelectedTemplate = [&](socd::SocdProfile& target) {
            if (selectedTemplate_ == ProfileTemplate::Default) {
                target.mode = socd::SocdMode::LastInputPriority;
                target.inputMethod = socd::InputMethod::Release;
                target.activationDelayMinMs = 0;
                target.activationDelayMaxMs = 0;
                target.releaseDelayMinMs = 0;
                target.releaseDelayMaxMs = 0;
                target.pairs = {socd::KeyPair{socd::kVkA, socd::kVkD}, socd::KeyPair{socd::kVkW, socd::kVkS}};
            } else if (selectedTemplate_ == ProfileTemplate::Cs2) {
                target.mode = socd::SocdMode::LastInputPriority;
                target.inputMethod = socd::InputMethod::WindowMessage;
                target.activationDelayMinMs = 10;
                target.activationDelayMaxMs = 70;
                target.releaseDelayMinMs = 0;
                target.releaseDelayMaxMs = 10;
                target.pairs = {socd::KeyPair{socd::kVkA, socd::kVkD}, socd::KeyPair{socd::kVkW, socd::kVkS}};
            }
        };
        if (profileEditorIsEdit_ && editingProfileIndex_ < config_.profiles.size()) {
            applySelectedTemplate(config_.profiles[editingProfileIndex_]);
            config_.profiles[editingProfileIndex_].name = std::move(profName);
            config_.profiles[editingProfileIndex_].targetExe = targetNorm;
        } else {
            socd::SocdProfile created{};
            applySelectedTemplate(created);
            created.name = std::move(profName);
            created.targetExe = targetNorm;
            config_.profiles.push_back(std::move(created));
            config_.activeProfileIndex = config_.profiles.size() - 1;
            selectedProfiles_.clear();
            selectedProfiles_.insert(config_.activeProfileIndex);
        }
        hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
        persistConfig();
        activePage_ = ActivePage::Main;
    }
    if (!canSave) {
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    if (ImGui::Button("Cancel##CancelProfile", ImVec2(sc(100.0f), footerBtnH))) {
        activePage_ = ActivePage::Main;
    }

    ImGui::EndChild();
}

void AppWindow::renderAppSettingsPanel() {
    const float footerBtnH = std::max(sc(26.0f), ImGui::GetFrameHeight());
    const float footerBarH = footerBtnH + ImGui::GetStyle().WindowPadding.y * 2.0f;
    const float mainPaneH = std::max(sc(120.0f), ImGui::GetContentRegionAvail().y - footerBarH - ImGui::GetStyle().ItemSpacing.y);
    ImGui::BeginChild("AppSettingsPanel", ImVec2(0.0f, mainPaneH), ImGuiChildFlags_Borders);

    ImGui::TextUnformatted("Settings");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Master Toggle Hotkey");
    ImGui::SameLine();
    const bool capturingToggle = (captureMode_ == CaptureMode::ToggleHotkey);
    const std::string hotkeyLabel = capturingToggle ? "Press key..." : virtualKeyToName(config_.toggleHotkey);
    if (ImGui::Button((hotkeyLabel + "##ToggleHotkey").c_str(), ImVec2(sc(110.0f), footerBtnH))) {
        beginCapture(CaptureMode::ToggleHotkey);
    }
    if (config_.toggleHotkey != 0) {
        ImGui::SameLine();
        if (ImGui::Button("Clear##ClearHotkey", ImVec2(sc(60.0f), footerBtnH))) {
            config_.toggleHotkey = 0;
            hook_.setToggleHotkey(0);
            persistConfig();
        }
    }
    if (!statusNotice_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.98f, 0.75f, 0.14f, 1.0f), "%s", statusNotice_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted("System Tray & Startup");
    ImGui::Spacing();

    if (ImGui::Checkbox("Start in tray", &config_.startMinimized)) {
        persistConfig();
    }

    if (ImGui::Checkbox("Start with Windows", &config_.startWithWindows)) {
        if (!applyStartWithWindowsRegistry(config_.startWithWindows)) {
            config_.startWithWindows = !config_.startWithWindows;
            statusNotice_ = "Failed to update Windows startup entry";
        } else {
            statusNotice_.clear();
            persistConfig();
        }
    }

    ImGui::Spacing();
    if (ImGui::Button("Send to Tray##SendToTray", ImVec2(sc(120.0f), footerBtnH))) {
        if (captureMode_ != CaptureMode::None) {
            finishCapture(false);
        }
        activePage_ = ActivePage::Main;
        minimizeToTray();
    }

    ImGui::EndChild();

    ImGui::BeginChild(
        "AppSettingsFooter",
        ImVec2(0.0f, footerBarH),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
    );
    if (ImGui::Button("Back##SettingsBack", ImVec2(sc(100.0f), footerBtnH))) {
        if (captureMode_ != CaptureMode::None) {
            finishCapture(false);
        }
        statusNotice_.clear();
        activePage_ = ActivePage::Main;
    }

    ImGui::EndChild();
}

void AppWindow::renderMasterTogglePanel(const socd::platform::HookStateSnapshot& snap) {
    const float panelHeight = ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.y * 2.0f;
    ImGui::BeginChild(
        "MasterTogglePanel",
        ImVec2(0.0f, panelHeight),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
    );

    bool enabled = snap.enabled;
    if (ImGui::Checkbox("Enable SOCD", &enabled)) {
        config_.enabled = enabled;
        lastObservedEnabled_ = enabled;
        hook_.setEnabled(enabled);
        updateTrayTooltip(enabled);
        persistConfig();
    }

    const float frameH = ImGui::GetFrameHeight();
    const float kSettingsW = sc(78.0f);
    const float kIconBtnW = frameH;
    const float kBtnGap = sc(6.0f);
    const float kRightGroupW = kSettingsW + kBtnGap + kIconBtnW + kBtnGap + kIconBtnW;
    ImGui::SameLine();
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > kRightGroupW) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - kRightGroupW));
    }
    if (ImGui::Button("Settings##OpenSettings", ImVec2(kSettingsW, frameH))) {
        if (captureMode_ != CaptureMode::None) {
            finishCapture(false);
        }
        statusNotice_.clear();
        activePage_ = ActivePage::Settings;
    }

    auto renderIconLinkButton = [&](const char* btnId, const wchar_t* url, const char* tooltip, const char* iconName) {
        ImGui::SameLine(0.0f, kBtnGap);
        if (ImGui::Button(btnId, ImVec2(kIconBtnW, frameH))) {
            ShellExecuteW(hwnd_, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
        }
        if (ImGui::IsItemHovered()) {
            showCompactTooltip(tooltip);
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImVec2 bMin = ImGui::GetItemRectMin();
        const ImVec2 bMax = ImGui::GetItemRectMax();
        const float cx = std::floor((bMin.x + bMax.x) * 0.5f);
        const float cy = std::floor((bMin.y + bMax.y) * 0.5f);
        const float iconSize = sc(16.0f);
        if (ID3D11ShaderResourceView* srv = getOrLoadAssetIcon(iconName); srv != nullptr) {
            const float half = std::floor(iconSize * 0.5f);
            dl->AddImage(
                reinterpret_cast<ImTextureID>(srv),
                ImVec2(cx - half, cy - half),
                ImVec2(cx - half + iconSize, cy - half + iconSize)
            );
        } else {
            drawTemplatePlaceholderIcon(dl, ImVec2(cx, cy), IM_COL32(235, 240, 245, 255), dpiScale_);
        }
    };

    renderIconLinkButton(
        "##OpenPaypal",
        L"https://www.paypal.com/ncp/payment/D2YZP728SQXBW",
        "Support via PayPal",
        "paypal"
    );
    renderIconLinkButton(
        "##OpenGithubRepo",
        L"https://github.com/alexlicuriceanu/socd",
        "Open GitHub Repository",
        "github"
    );

    ImGui::EndChild();
}

void AppWindow::renderSettingsPanel(const socd::platform::HookStateSnapshot& snap) {
    (void)snap;
    ImGui::BeginChild("SettingsPanel", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);

    if (!hasSingleSelectedProfile()) {
        ImGui::EndChild();
        return;
    }

    socd::SocdProfile& profile = config_.activeProfile();
    bool profileChanged = false;

    ImGui::TextUnformatted("SOCD Resolution Mode");
    ImGui::Separator();

    int selectedMode = static_cast<int>(profile.mode);

    if (ImGui::RadioButton("Last Input (LIP)", &selectedMode, static_cast<int>(socd::SocdMode::LastInputPriority))) {
        profile.mode = socd::SocdMode::LastInputPriority;
        profileChanged = true;
    }
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("The most recently pressed opposing key wins.");
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Neutral", &selectedMode, static_cast<int>(socd::SocdMode::Neutral))) {
        profile.mode = socd::SocdMode::Neutral;
        profileChanged = true;
    }
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Holding both opposing keys cancels both until one is released.");
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("First Input (FIP)", &selectedMode, static_cast<int>(socd::SocdMode::FirstInputPriority))) {
        profile.mode = socd::SocdMode::FirstInputPriority;
        profileChanged = true;
    }
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("The first held key stays active until released.");
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Input Method");
    ImGui::Separator();

    int selectedMethod = static_cast<int>(profile.inputMethod);
    if (ImGui::RadioButton("Release", &selectedMethod, static_cast<int>(socd::InputMethod::Release))) {
        profile.inputMethod = socd::InputMethod::Release;
        profileChanged = true;
    }
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Releases the opposing key via SendInput; never injects synthetic key-downs.");
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Window Message", &selectedMethod, static_cast<int>(socd::InputMethod::WindowMessage))) {
        profile.inputMethod = socd::InputMethod::WindowMessage;
        profileChanged = true;
    }
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Sends WM_KEYDOWN / WM_KEYUP messages directly to the foreground window.");
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Raw Input (SendInput)", &selectedMethod, static_cast<int>(socd::InputMethod::SendInput))) {
        profile.inputMethod = socd::InputMethod::SendInput;
        profileChanged = true;
    }
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Injects via SendInput so Raw Input games receive the events.");
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Opposing Key Pairs");
    ImGui::Separator();

    std::size_t pairToRemove = profile.pairs.size();
    for (std::size_t i = 0; i < profile.pairs.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));

        const bool capturingFirst =
            (captureMode_ == CaptureMode::PairKey && capturePairIndex_ == i && captureSlot_ == 0);
        const bool capturingSecond =
            (captureMode_ == CaptureMode::PairKey && capturePairIndex_ == i && captureSlot_ == 1);

        const std::string firstLabel = capturingFirst ? "Press key..." : virtualKeyToName(profile.pairs[i].first);
        const std::string secondLabel = capturingSecond ? "Press key..." : virtualKeyToName(profile.pairs[i].second);

        if (ImGui::Button((firstLabel + "##First").c_str(), ImVec2(sc(115.0f), sc(26.0f)))) {
            beginCapture(CaptureMode::PairKey, i, 0);
        }
        ImGui::SameLine();
        {
            const ImVec2 pos = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(sc(20.0f), sc(26.0f)));
            drawSwapIcon(
                ImGui::GetWindowDrawList(),
                ImVec2(pos.x + sc(10.0f), pos.y + sc(13.0f)),
                IM_COL32(148, 163, 184, 255),
                dpiScale_
            );
        }
        ImGui::SameLine();
        if (ImGui::Button((secondLabel + "##Second").c_str(), ImVec2(sc(115.0f), sc(26.0f)))) {
            beginCapture(CaptureMode::PairKey, i, 1);
        }
        ImGui::SameLine();
        const bool hasCustomTiming = profile.pairs[i].useCustomDelays;
        if (hasCustomTiming) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.063f, 0.420f, 0.300f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.086f, 0.520f, 0.370f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.047f, 0.360f, 0.250f, 1.0f));
        }
        if (ImGui::Button("Timing##EditTiming", ImVec2(sc(66.0f), sc(26.0f)))) {
            ImGui::OpenPopup("PairTimingPopup");
        }
        if (hasCustomTiming) {
            ImGui::PopStyleColor(3);
        }
        if (ImGui::IsItemHovered()) {
            if (hasCustomTiming) {
                char tipBuf[128]{};
                std::snprintf(
                    tipBuf,
                    sizeof(tipBuf),
                    "Custom: Act %u-%u ms, Rel %u-%u ms",
                    profile.pairs[i].activationDelayMinMs,
                    profile.pairs[i].activationDelayMaxMs,
                    profile.pairs[i].releaseDelayMinMs,
                    profile.pairs[i].releaseDelayMaxMs
                );
                showCompactTooltip(tipBuf);
            } else {
                showCompactTooltip("Inheriting profile timings (click to override)");
            }
        }
        const ImVec2 timingBtnMax = ImGui::GetItemRectMax();
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        const float popupAnchorX = vp->Pos.x + vp->Size.x - sc(18.0f);
        const float popupAnchorY = std::min(timingBtnMax.y + sc(4.0f), vp->Pos.y + vp->Size.y - sc(210.0f));
        ImGui::SetNextWindowPos(ImVec2(popupAnchorX, popupAnchorY), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, sc(6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
        if (ImGui::BeginPopup("PairTimingPopup", ImGuiWindowFlags_AlwaysAutoResize)) {
            socd::KeyPair& pair = profile.pairs[i];
            ImGui::TextUnformatted("Pair Timing Override");
            ImGui::Separator();
            bool useCustom = pair.useCustomDelays;
            if (ImGui::Checkbox("Override profile timings", &useCustom)) {
                pair.useCustomDelays = useCustom;
                if (useCustom) {
                    pair.activationDelayMinMs = profile.activationDelayMinMs;
                    pair.activationDelayMaxMs = profile.activationDelayMaxMs;
                    pair.releaseDelayMinMs = profile.releaseDelayMinMs;
                    pair.releaseDelayMaxMs = profile.releaseDelayMaxMs;
                }
                profileChanged = true;
            }
            if (!pair.useCustomDelays) {
                ImGui::TextDisabled("Inheriting profile timings:");
                ImGui::TextDisabled("Activation: %u - %u ms", profile.activationDelayMinMs, profile.activationDelayMaxMs);
                ImGui::TextDisabled("Release: %u - %u ms", profile.releaseDelayMinMs, profile.releaseDelayMaxMs);
            } else {
                int pActMin = static_cast<int>(pair.activationDelayMinMs);
                int pActMax = static_cast<int>(pair.activationDelayMaxMs);
                bool pActChanged = false;
                ImGui::TextUnformatted("Activation Delay (ms)");
                ImGui::SetNextItemWidth(sc(95.0f));
                if (ImGui::DragInt("Min##PActMin", &pActMin, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs), "%d ms")) {
                    pActMin = std::clamp(pActMin, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs));
                    if (pActMin > pActMax) {
                        pActMax = pActMin;
                    }
                    pActChanged = true;
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(sc(95.0f));
                if (ImGui::DragInt("Max##PActMax", &pActMax, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs), "%d ms")) {
                    pActMax = std::clamp(pActMax, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs));
                    if (pActMax < pActMin) {
                        pActMin = pActMax;
                    }
                    pActChanged = true;
                }
                if (pActChanged) {
                    pair.activationDelayMinMs = static_cast<std::uint32_t>(pActMin);
                    pair.activationDelayMaxMs = static_cast<std::uint32_t>(pActMax);
                    profileChanged = true;
                }

                int pRelMin = static_cast<int>(pair.releaseDelayMinMs);
                int pRelMax = static_cast<int>(pair.releaseDelayMaxMs);
                bool pRelChanged = false;
                ImGui::Spacing();
                ImGui::TextUnformatted("Release Delay (ms)");
                ImGui::SetNextItemWidth(sc(95.0f));
                if (ImGui::DragInt("Min##PRelMin", &pRelMin, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs), "%d ms")) {
                    pRelMin = std::clamp(pRelMin, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs));
                    if (pRelMin > pRelMax) {
                        pRelMax = pRelMin;
                    }
                    pRelChanged = true;
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(sc(95.0f));
                if (ImGui::DragInt("Max##PRelMax", &pRelMax, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs), "%d ms")) {
                    pRelMax = std::clamp(pRelMax, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs));
                    if (pRelMax < pRelMin) {
                        pRelMin = pRelMax;
                    }
                    pRelChanged = true;
                }
                if (pRelChanged) {
                    pair.releaseDelayMinMs = static_cast<std::uint32_t>(pRelMin);
                    pair.releaseDelayMaxMs = static_cast<std::uint32_t>(pRelMax);
                    profileChanged = true;
                }
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleVar(2);
        ImGui::SameLine();
        if (ImGui::Button("Remove", ImVec2(sc(66.0f), sc(26.0f)))) {
            pairToRemove = i;
        }

        ImGui::PopID();
    }

    if (pairToRemove < profile.pairs.size()) {
        profile.pairs.erase(profile.pairs.begin() + static_cast<std::ptrdiff_t>(pairToRemove));
        profileChanged = true;
    }

    if (ImGui::Button("+ Add Pair", ImVec2(sc(100.0f), sc(24.0f)))) {
        socd::KeyPair added{0, 0};
        added.activationDelayMinMs = profile.activationDelayMinMs;
        added.activationDelayMaxMs = profile.activationDelayMaxMs;
        added.releaseDelayMinMs = profile.releaseDelayMinMs;
        added.releaseDelayMaxMs = profile.releaseDelayMaxMs;
        profile.pairs.push_back(added);
        profileChanged = true;
        statusNotice_.clear();
    }

    if (!statusNotice_.empty()) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.98f, 0.75f, 0.14f, 1.0f), "%s", statusNotice_.c_str());
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextUnformatted("Activation Delay (ms)");
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Bell-shaped random delay before pressing the newly active key.");
    }

    int minDelay = static_cast<int>(profile.activationDelayMinMs);
    int maxDelay = static_cast<int>(profile.activationDelayMaxMs);
    bool delayChanged = false;

    ImGui::SetNextItemWidth(sc(130.0f));
    if (ImGui::DragInt("Min##ActMin", &minDelay, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs), "%d ms")) {
        minDelay = std::clamp(minDelay, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs));
        if (minDelay > maxDelay) {
            maxDelay = minDelay;
        }
        delayChanged = true;
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(sc(130.0f));
    if (ImGui::DragInt("Max##ActMax", &maxDelay, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs), "%d ms")) {
        maxDelay = std::clamp(maxDelay, 0, static_cast<int>(socd::AppConfig::kMaxAllowedActivationDelayMs));
        if (maxDelay < minDelay) {
            minDelay = maxDelay;
        }
        delayChanged = true;
    }

    if (delayChanged) {
        profile.activationDelayMinMs = static_cast<std::uint32_t>(minDelay);
        profile.activationDelayMaxMs = static_cast<std::uint32_t>(maxDelay);
        for (socd::KeyPair& pair : profile.pairs) {
            if (!pair.useCustomDelays) {
                pair.activationDelayMinMs = profile.activationDelayMinMs;
                pair.activationDelayMaxMs = profile.activationDelayMaxMs;
            }
        }
        profileChanged = true;
    }

    ImGui::Spacing();
    ImGui::TextUnformatted("Release Delay (ms)");
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Bell-shaped random delay before releasing the overridden key.");
    }

    int minRel = static_cast<int>(profile.releaseDelayMinMs);
    int maxRel = static_cast<int>(profile.releaseDelayMaxMs);
    bool relChanged = false;

    ImGui::SetNextItemWidth(sc(130.0f));
    if (ImGui::DragInt("Min##RelMin", &minRel, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs), "%d ms")) {
        minRel = std::clamp(minRel, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs));
        if (minRel > maxRel) {
            maxRel = minRel;
        }
        relChanged = true;
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(sc(130.0f));
    if (ImGui::DragInt("Max##RelMax", &maxRel, 1.0f, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs), "%d ms")) {
        maxRel = std::clamp(maxRel, 0, static_cast<int>(socd::AppConfig::kMaxAllowedReleaseDelayMs));
        if (maxRel < minRel) {
            minRel = maxRel;
        }
        relChanged = true;
    }

    if (relChanged) {
        profile.releaseDelayMinMs = static_cast<std::uint32_t>(minRel);
        profile.releaseDelayMaxMs = static_cast<std::uint32_t>(maxRel);
        for (socd::KeyPair& pair : profile.pairs) {
            if (!pair.useCustomDelays) {
                pair.releaseDelayMinMs = profile.releaseDelayMinMs;
                pair.releaseDelayMaxMs = profile.releaseDelayMaxMs;
            }
        }
        profileChanged = true;
    }

    if (profileChanged) {
        hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
        persistConfig();
    }

    ImGui::EndChild();
}

void AppWindow::renderVisualizer(const socd::platform::HookStateSnapshot& snap) {
    ImGui::BeginChild(
        "InputVisualizer",
        ImVec2(0.0f, 0.0f),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
    );

    ImGui::TextUnformatted("Live View");
    if (ImGui::IsItemHovered()) {
        showCompactTooltip("Shows physical (outline) vs logical (fill) state and last transition timing.");
    }
    ImGui::Separator();
    ImGui::TextDisabled("Outline = Physical\nFill = Logical");

    const float kFooterH = sc(34.0f);
    const float pairsAreaH = std::max(sc(40.0f), ImGui::GetContentRegionAvail().y - kFooterH);
    ImGui::BeginChild("LivePairsArea", ImVec2(0.0f, pairsAreaH), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float availWidth = ImGui::GetContentRegionAvail().x;

    const float kKeyW = sc(64.0f);
    const float kKeyH = sc(32.0f);
    const float kPairGap = sc(24.0f);

    float yCursor = origin.y + sc(8.0f);
    const float rowWidth = kKeyW * 2.0f + kPairGap;
    const float startX = origin.x + std::max(0.0f, (availWidth - rowWidth) * 0.5f);

    if (hasSingleSelectedProfile()) {
        const auto& pairs = config_.activeProfile().pairs;
        for (std::size_t i = 0; i < pairs.size(); ++i) {
            if (pairs[i].first == 0 && pairs[i].second == 0) {
                continue;
            }
            drawKeyCap(
                dl,
                ImVec2(startX, yCursor),
                ImVec2(kKeyW, kKeyH),
                virtualKeyToName(pairs[i].first),
                snap.isVkPhysicallyDown(pairs[i].first),
                snap.isVkLogicallyDown(pairs[i].first),
                dpiScale_
            );

            drawSwapIcon(
                dl,
                ImVec2(startX + kKeyW + kPairGap * 0.5f, yCursor + kKeyH * 0.5f),
                IM_COL32(148, 163, 184, 255),
                dpiScale_
            );

            drawKeyCap(
                dl,
                ImVec2(startX + kKeyW + kPairGap, yCursor),
                ImVec2(kKeyW, kKeyH),
                virtualKeyToName(pairs[i].second),
                snap.isVkPhysicallyDown(pairs[i].second),
                snap.isVkLogicallyDown(pairs[i].second),
                dpiScale_
            );
            yCursor += kKeyH + sc(10.0f);
        }
    }

    ImGui::Dummy(ImVec2(availWidth, std::max(0.0f, yCursor - origin.y)));
    ImGui::EndChild();

    ImGui::Separator();
    if (hasSingleSelectedProfile() && snap.hasLastTransition) {
        const std::string fromName = virtualKeyToName(snap.lastTransitionFromVk);
        const std::string toName = virtualKeyToName(snap.lastTransitionToVk);
        const double deltaMs = static_cast<double>(snap.lastTransitionDeltaUs) / 1000.0;
        if (snap.lastTransitionDeltaUs > 0) {
            ImGui::TextColored(
                ImVec4(0.204f, 0.827f, 0.600f, 1.0f),
                "%s -> %s: +%.1f ms gap",
                fromName.c_str(),
                toName.c_str(),
                deltaMs
            );
        } else if (snap.lastTransitionDeltaUs < 0) {
            ImGui::TextColored(
                ImVec4(0.984f, 0.749f, 0.141f, 1.0f),
                "%s -> %s: %.1f ms ovlp",
                fromName.c_str(),
                toName.c_str(),
                deltaMs
            );
        } else {
            ImGui::TextColored(
                ImVec4(0.580f, 0.780f, 0.980f, 1.0f),
                "%s -> %s: 0.0 ms",
                fromName.c_str(),
                toName.c_str()
            );
        }
    } else {
        ImGui::TextDisabled("Last: --");
    }

    ImGui::EndChild();
}

void AppWindow::beginCapture(CaptureMode mode, std::size_t pairIndex, std::size_t slot) {
    if (captureMode_ == CaptureMode::None) {
        wasEnabledBeforeCapture_ = hook_.snapshot().enabled;
        if (wasEnabledBeforeCapture_) {
            hook_.setEnabled(false);
        }
    }
    captureMode_ = mode;
    capturePairIndex_ = pairIndex;
    captureSlot_ = slot;
    statusNotice_ = "Press a key (Esc to cancel)";
}

void AppWindow::finishCapture(bool apply, socd::VirtualKey capturedVk) {
    const CaptureMode mode = captureMode_;
    captureMode_ = CaptureMode::None;

    if (apply && capturedVk != 0 && capturedVk <= 0xFEu) {
        if (mode == CaptureMode::ToggleHotkey) {
            config_.toggleHotkey = capturedVk;
            hook_.setToggleHotkey(capturedVk);
            persistConfig();
            statusNotice_.clear();
        } else if (mode == CaptureMode::PairKey &&
                   config_.hasActiveProfile() &&
                   capturePairIndex_ < config_.activeProfile().pairs.size()) {
            if (isKeyUsedElsewhere(capturedVk, capturePairIndex_, captureSlot_)) {
                statusNotice_ = "Key already bound";
            } else {
                socd::SocdProfile& active = config_.activeProfile();
                if (captureSlot_ == 0) {
                    active.pairs[capturePairIndex_].first = capturedVk;
                } else {
                    active.pairs[capturePairIndex_].second = capturedVk;
                }
                hook_.setProfiles(config_.profiles, config_.activeProfileIndex);
                persistConfig();
                statusNotice_.clear();
            }
        }
    } else {
        statusNotice_.clear();
    }

    if (wasEnabledBeforeCapture_) {
        hook_.setEnabled(true);
        lastObservedEnabled_ = true;
    }
}

bool AppWindow::isKeyUsedElsewhere(socd::VirtualKey vk, std::size_t ignorePair, std::size_t ignoreSlot) const {
    if (vk == 0 || !config_.hasActiveProfile()) {
        return false;
    }
    const auto& pairs = config_.activeProfile().pairs;
    for (std::size_t i = 0; i < pairs.size(); ++i) {
        if (!(i == ignorePair && ignoreSlot == 0) && pairs[i].first == vk) {
            return true;
        }
        if (!(i == ignorePair && ignoreSlot == 1) && pairs[i].second == vk) {
            return true;
        }
    }
    return false;
}

void AppWindow::addTrayIcon() {
    if (trayIconAdded_ || hwnd_ == nullptr) {
        return;
    }

    trayData_ = {};
    trayData_.cbSize = sizeof(NOTIFYICONDATAW);
    trayData_.hWnd = hwnd_;
    trayData_.uID = kTrayIconId;
    trayData_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    trayData_.uCallbackMessage = kMsgTrayIcon;
    HICON trayIcon = static_cast<HICON>(LoadImageW(
        instance_,
        MAKEINTRESOURCEW(kResIdAppIcon),
        IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON),
        LR_SHARED
    ));
    trayData_.hIcon = (trayIcon != nullptr) ? trayIcon : LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(trayData_.szTip, config_.enabled ? L"SOCD - Active" : L"SOCD - Paused");

    if (Shell_NotifyIconW(NIM_ADD, &trayData_)) {
        trayIconAdded_ = true;
    }
}

void AppWindow::removeTrayIcon() {
    if (trayIconAdded_) {
        Shell_NotifyIconW(NIM_DELETE, &trayData_);
        trayIconAdded_ = false;
    }
}

void AppWindow::updateTrayTooltip(bool enabled) {
    if (!trayIconAdded_) {
        return;
    }
    trayData_.uFlags = NIF_TIP;
    wcscpy_s(trayData_.szTip, enabled ? L"SOCD - Active" : L"SOCD - Paused");
    Shell_NotifyIconW(NIM_MODIFY, &trayData_);
}

void AppWindow::showTrayContextMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    const bool active = hook_.snapshot().enabled;
    AppendMenuW(menu, MF_STRING, kCmdTrayShow, L"Show Window");
    AppendMenuW(menu, MF_STRING, kCmdTrayToggle, active ? L"Disable SOCD" : L"Enable SOCD");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTrayExit, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);

    SetForegroundWindow(hwnd_);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

void AppWindow::minimizeToTray() {
    if (captureMode_ != CaptureMode::None) {
        finishCapture(false);
    }
    minimizedToTray_ = true;
    ShowWindow(hwnd_, SW_HIDE);
}

void AppWindow::restoreFromTray() {
    minimizedToTray_ = false;
    ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void AppWindow::persistConfig() {
    socd::saveConfig(configPath_, config_);
}

bool AppWindow::hasSingleSelectedProfile() const noexcept {
    return selectedProfiles_.size() == 1 && config_.hasActiveProfile();
}

float AppWindow::sc(float px) const noexcept {
    return std::floor(px * dpiScale_);
}

ID3D11ShaderResourceView* AppWindow::getOrLoadProcessIcon(const RunningProcessInfo& proc) {
    const auto it = processIcons_.find(proc.exeName);
    if (it != processIcons_.end()) {
        return it->second;
    }

    ID3D11ShaderResourceView* srv = nullptr;
    if (device_ != nullptr && !proc.fullPath.empty()) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(proc.fullPath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) != 0 &&
            sfi.hIcon != nullptr) {
            srv = createIconTextureFromHIcon(device_, sfi.hIcon);
            DestroyIcon(sfi.hIcon);
        }
    }

    processIcons_.emplace(proc.exeName, srv);
    return srv;
}

void AppWindow::clearProcessIcons() {
    for (auto& [key, srv] : processIcons_) {
        if (srv != nullptr) {
            srv->Release();
        }
    }
    processIcons_.clear();
}

ID3D11ShaderResourceView* AppWindow::getOrLoadAssetIcon(const std::string& iconRelPath) {
    const auto it = templateIcons_.find(iconRelPath);
    if (it != templateIcons_.end()) {
        return it->second;
    }

    ID3D11ShaderResourceView* srv = nullptr;
    if (device_ != nullptr && !iconRelPath.empty()) {
        const int iconPx = static_cast<int>(std::round(32.0f * dpiScale_));

        // 1. Check embedded executable icon resources first so SOCD.exe works standalone.
        WORD resId = 0;
        if (iconRelPath == "github") {
            resId = kResIdGithubIcon;
        } else if (iconRelPath == "paypal") {
            resId = kResIdPaypalIcon;
        } else if (iconRelPath == "templates/cs2") {
            resId = kResIdTemplateCs2Icon;
        }
        if (resId != 0 && instance_ != nullptr) {
            HICON hIcon = static_cast<HICON>(LoadImageW(
                instance_,
                MAKEINTRESOURCEW(resId),
                IMAGE_ICON,
                iconPx,
                iconPx,
                0
            ));
            if (hIcon != nullptr) {
                srv = createIconTextureFromHIcon(device_, hIcon, iconPx);
                DestroyIcon(hIcon);
            }
        }

        // 2. Fall back to external assets/icons/<iconRelPath>.ico if present on disk.
        if (srv == nullptr) {
            std::array<wchar_t, MAX_PATH> exeBuf{};
            const DWORD exeLen = GetModuleFileNameW(nullptr, exeBuf.data(), static_cast<DWORD>(exeBuf.size()));
            const std::filesystem::path exeDir = (exeLen > 0 && exeLen < exeBuf.size())
                                                     ? std::filesystem::path(std::wstring_view(exeBuf.data(), exeLen)).parent_path()
                                                     : std::filesystem::current_path();

            const std::filesystem::path relIco = std::filesystem::path("assets") / "icons" / (iconRelPath + ".ico");
            const std::array<std::filesystem::path, 3> candidates = {
                exeDir / relIco,
                exeDir.parent_path() / relIco,
                std::filesystem::current_path() / relIco
            };

            std::error_code ec;
            for (const auto& candidate : candidates) {
                if (std::filesystem::exists(candidate, ec)) {
                    HICON hIcon = static_cast<HICON>(LoadImageW(
                        nullptr,
                        candidate.c_str(),
                        IMAGE_ICON,
                        iconPx,
                        iconPx,
                        LR_LOADFROMFILE
                    ));
                    if (hIcon != nullptr) {
                        srv = createIconTextureFromHIcon(device_, hIcon, iconPx);
                        DestroyIcon(hIcon);
                        break;
                    }
                }
            }
        }
    }

    templateIcons_.emplace(iconRelPath, srv);
    return srv;
}

void AppWindow::clearAssetIcons() {
    for (auto& [key, srv] : templateIcons_) {
        if (srv != nullptr) {
            srv->Release();
        }
    }
    templateIcons_.clear();
}

} // namespace socd::ui

