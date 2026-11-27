#include "com_drop_target.hpp"
#include "pdf_writer.hpp"
#include "shell_reg.hpp"
#include "ui_window.hpp"

#include <windows.h>
#include <shellapi.h>

#include <cwchar>
#include <string>
#include <vector>

namespace {

bool isFlag(const wchar_t* arg, const wchar_t* target) {
    return _wcsicmp(arg, target) == 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool comMode = false;
    bool cliInstall = false;
    bool cliUninstall = false;
    bool quietMode = false;
    std::vector<std::wstring> fileArgs;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const wchar_t* arg = argv[i];
            if (isFlag(arg, L"--com") || isFlag(arg, L"-Embedding") || isFlag(arg, L"/Embedding")) {
                comMode = true;
            } else if (isFlag(arg, L"--install")) {
                cliInstall = true;
            } else if (isFlag(arg, L"--uninstall")) {
                cliUninstall = true;
            } else if (isFlag(arg, L"--quiet")) {
                quietMode = true;
            } else if (arg[0] != L'\0') {
                fileArgs.emplace_back(arg);
            }
        }
        LocalFree(argv);
    }

    if (comMode) {
        return rc2pdf::runComDropServer();
    }

    if (cliInstall) {
        std::wstring err;
        return rc2pdf::installContextMenu(err) ? 0 : 1;
    }

    if (cliUninstall) {
        std::wstring err;
        return rc2pdf::uninstallContextMenu(err) ? 0 : 1;
    }

    if (!fileArgs.empty()) {
        if (quietMode) {
            return rc2pdf::combineImagesToPdf(std::move(fileArgs)).success ? 0 : 1;
        }
        return rc2pdf::runDirectCombineWithToast(std::move(fileArgs));
    }

    return rc2pdf::runMainWindow();
}
