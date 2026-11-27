#include "shell_reg.hpp"

#include <windows.h>
#include <shlobj.h>

#include <format>
#include <string>
#include <vector>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace rc2pdf {
namespace {

inline constexpr wchar_t kVerbSubKey[] = L"Software\\Classes\\SystemFileAssociations\\image\\shell\\RC2PDF";
inline constexpr wchar_t kDropTargetSubKey[] = L"Software\\Classes\\SystemFileAssociations\\image\\shell\\RC2PDF\\DropTarget";
inline constexpr wchar_t kClsidBaseSubKey[] = L"Software\\Classes\\CLSID\\{7D9E4A21-6C38-4F9E-9A5B-3E8C1D2F4B70}";
inline constexpr wchar_t kLocalServerSubKey[] = L"Software\\Classes\\CLSID\\{7D9E4A21-6C38-4F9E-9A5B-3E8C1D2F4B70}\\LocalServer32";

bool writeRegString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, const std::wstring& value, std::wstring& err) {
    HKEY hKey = nullptr;
    LONG rc = RegCreateKeyExW(root, subKey, 0, nullptr, REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (rc != ERROR_SUCCESS) {
        err = std::format(L"Registry error {} opening {}", rc, subKey);
        return false;
    }

    DWORD bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    rc = RegSetValueExW(hKey, valueName, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), bytes);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS) {
        err = std::format(L"Registry error {} writing {}", rc, subKey);
        return false;
    }
    return true;
}

bool readRegString(HKEY root, const wchar_t* subKey, const wchar_t* valueName, std::wstring& out) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }

    DWORD type = 0;
    DWORD bytes = 0;
    LONG rc = RegQueryValueExW(hKey, valueName, nullptr, &type, nullptr, &bytes);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || bytes < sizeof(wchar_t)) {
        RegCloseKey(hKey);
        return false;
    }

    std::wstring buf(bytes / sizeof(wchar_t), L'\0');
    rc = RegQueryValueExW(hKey, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &bytes);
    RegCloseKey(hKey);
    if (rc != ERROR_SUCCESS) return false;

    while (!buf.empty() && buf.back() == L'\0') {
        buf.pop_back();
    }
    out = std::move(buf);
    return true;
}

std::wstring buildExpectedLocalServerCmd(const std::wstring& exePath) {
    return std::format(L"\"{}\" --com", exePath);
}

} // namespace

std::wstring getCurrentExePath() {
    std::vector<wchar_t> buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return L"";
        if (len < buf.size() - 1) {
            return std::wstring(buf.data(), len);
        }
        buf.resize(buf.size() * 2, L'\0');
    }
}

InstallStatus queryInstallStatus() {
    std::wstring clsidVal;
    std::wstring localServerCmd;
    bool hasDropTarget = readRegString(HKEY_CURRENT_USER, kDropTargetSubKey, L"Clsid", clsidVal);
    bool hasLocalServer = readRegString(HKEY_CURRENT_USER, kLocalServerSubKey, nullptr, localServerCmd);

    if (!hasDropTarget && !hasLocalServer) {
        return InstallStatus::NotInstalled;
    }

    if (_wcsicmp(clsidVal.c_str(), kDropTargetClsidStr) != 0 || !hasLocalServer) {
        return InstallStatus::PathMismatch;
    }

    std::wstring expected = buildExpectedLocalServerCmd(getCurrentExePath());
    if (_wcsicmp(localServerCmd.c_str(), expected.c_str()) != 0) {
        return InstallStatus::PathMismatch;
    }

    return InstallStatus::Installed;
}

bool installContextMenu(std::wstring& errorOut) {
    std::wstring exePath = getCurrentExePath();
    if (exePath.empty()) {
        errorOut = L"Could not determine RC2PDF.exe location.";
        return false;
    }

    // 1. Register out-of-proc COM DropTarget server in HKCU (no admin required)
    if (!writeRegString(HKEY_CURRENT_USER, kClsidBaseSubKey, nullptr, L"RC2PDF Shell DropTarget", errorOut)) return false;
    if (!writeRegString(HKEY_CURRENT_USER, kLocalServerSubKey, nullptr, buildExpectedLocalServerCmd(exePath), errorOut)) return false;

    // 2. Register image right-click shell verb pointing to our COM DropTarget
    if (!writeRegString(HKEY_CURRENT_USER, kVerbSubKey, nullptr, L"Combine to PDF", errorOut)) return false;
    if (!writeRegString(HKEY_CURRENT_USER, kVerbSubKey, L"Icon", std::format(L"\"{}\",0", exePath), errorOut)) return false;
    if (!writeRegString(HKEY_CURRENT_USER, kVerbSubKey, L"MultiSelectModel", L"Player", errorOut)) return false;
    if (!writeRegString(HKEY_CURRENT_USER, kDropTargetSubKey, L"Clsid", kDropTargetClsidStr, errorOut)) return false;

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

bool uninstallContextMenu(std::wstring& errorOut) {
    LONG rc1 = RegDeleteTreeW(HKEY_CURRENT_USER, kVerbSubKey);
    LONG rc2 = RegDeleteTreeW(HKEY_CURRENT_USER, kClsidBaseSubKey);

    if ((rc1 != ERROR_SUCCESS && rc1 != ERROR_FILE_NOT_FOUND) ||
        (rc2 != ERROR_SUCCESS && rc2 != ERROR_FILE_NOT_FOUND)) {
        errorOut = std::format(L"Failed removing registry keys (codes {}, {}).", rc1, rc2);
        return false;
    }

    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

} // namespace rc2pdf
