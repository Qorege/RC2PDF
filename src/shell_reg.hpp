#pragma once

#include <string>

namespace rc2pdf {

// Fixed CLSID for RC2PDF out-of-proc COM IDropTarget server:
// {7D9E4A21-6C38-4F9E-9A5B-3E8C1D2F4B70}
inline constexpr wchar_t kDropTargetClsidStr[] = L"{7D9E4A21-6C38-4F9E-9A5B-3E8C1D2F4B70}";
inline constexpr wchar_t kRepoUrl[] = L"https://github.com/Qorege/RC2PDF.git";

enum class InstallStatus {
    NotInstalled,
    Installed,
    PathMismatch
};

std::wstring getCurrentExePath();
InstallStatus queryInstallStatus();
bool installContextMenu(std::wstring& errorOut);
bool uninstallContextMenu(std::wstring& errorOut);

} // namespace rc2pdf
