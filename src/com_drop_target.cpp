#include "com_drop_target.hpp"
#include "pdf_writer.hpp"
#include "toast_window.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace rc2pdf {
namespace {

// {7D9E4A21-6C38-4F9E-9A5B-3E8C1D2F4B70}
static const CLSID CLSID_RC2PDFDropTarget = {
    0x7D9E4A21, 0x6C38, 0x4F9E, {0x9A, 0x5B, 0x3E, 0x8C, 0x1D, 0x2F, 0x4B, 0x70}
};

constexpr UINT WM_APP_RUN_DROP = WM_APP + 10;
constexpr UINT WM_APP_COMBINE_DONE = WM_APP + 11;
constexpr UINT_PTR kIdleExitTimerId = 1;
constexpr UINT kIdleTimeoutMs = 15000;

std::vector<std::wstring> extractHDropPaths(IDataObject* pDataObj) {
    std::vector<std::wstring> paths;
    if (!pDataObj) return paths;

    FORMATETC fmt{};
    fmt.cfFormat = CF_HDROP;
    fmt.ptd = nullptr;
    fmt.dwAspect = DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = TYMED_HGLOBAL;

    STGMEDIUM stg{};
    if (FAILED(pDataObj->GetData(&fmt, &stg))) {
        return paths;
    }

    if (stg.tymed == TYMED_HGLOBAL && stg.hGlobal) {
        HDROP hDrop = static_cast<HDROP>(GlobalLock(stg.hGlobal));
        if (hDrop) {
            UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
            paths.reserve(count);
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
                if (len > 0) {
                    std::wstring path(len + 1, L'\0');
                    UINT copied = DragQueryFileW(hDrop, i, path.data(), len + 1);
                    if (copied > 0) {
                        path.resize(copied);
                        paths.push_back(std::move(path));
                    }
                }
            }
            GlobalUnlock(stg.hGlobal);
        }
    }

    ReleaseStgMedium(&stg);
    return paths;
}

class DropTargetImpl final : public IDropTarget {
public:
    explicit DropTargetImpl(HWND serverHwnd) : serverHwnd_(serverHwnd) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&refCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject*, DWORD, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect) *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect) *pdwEffect = DROPEFFECT_COPY;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* pDataObj, DWORD, POINTL, DWORD* pdwEffect) override {
        if (pdwEffect) *pdwEffect = DROPEFFECT_COPY;

        auto paths = extractHDropPaths(pDataObj);
        auto* heapPaths = new std::vector<std::wstring>(std::move(paths));
        if (!PostMessageW(serverHwnd_, WM_APP_RUN_DROP, 0, reinterpret_cast<LPARAM>(heapPaths))) {
            delete heapPaths;
            return E_FAIL;
        }
        return S_OK;
    }

private:
    LONG refCount_ = 1;
    HWND serverHwnd_ = nullptr;
};

class DropTargetFactory final : public IClassFactory {
public:
    explicit DropTargetFactory(HWND serverHwnd) : serverHwnd_(serverHwnd) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&refCount_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = static_cast<ULONG>(InterlockedDecrement(&refCount_));
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* pUnkOuter, REFIID riid, void** ppv) override {
        if (pUnkOuter) return CLASS_E_NOAGGREGATION;
        auto* target = new DropTargetImpl(serverHwnd_);
        HRESULT hr = target->QueryInterface(riid, ppv);
        target->Release();
        return hr;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL) override {
        return S_OK;
    }

private:
    LONG refCount_ = 1;
    HWND serverHwnd_ = nullptr;
};

void startCombineWorker(HWND notifyHwnd, std::vector<std::wstring> paths) {
    std::thread([notifyHwnd, p = std::move(paths)]() mutable {
        auto* res = new CombineResult(combineImagesToPdf(std::move(p)));
        if (!PostMessageW(notifyHwnd, WM_APP_COMBINE_DONE, 0, reinterpret_cast<LPARAM>(res))) {
            delete res;
        }
    }).detach();
}

LRESULT CALLBACK serverWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE:
            SetTimer(hwnd, kIdleExitTimerId, kIdleTimeoutMs, nullptr);
            return 0;

        case WM_TIMER:
            if (wParam == kIdleExitTimerId) {
                KillTimer(hwnd, kIdleExitTimerId);
                PostQuitMessage(0);
            }
            return 0;

        case WM_APP_RUN_DROP: {
            KillTimer(hwnd, kIdleExitTimerId);
            auto* paths = reinterpret_cast<std::vector<std::wstring>*>(lParam);
            if (paths) {
                std::vector<std::wstring> local = std::move(*paths);
                delete paths;
                startCombineWorker(hwnd, std::move(local));
            } else {
                PostQuitMessage(0);
            }
            return 0;
        }

        case WM_APP_COMBINE_DONE: {
            auto* res = reinterpret_cast<CombineResult*>(lParam);
            if (res) {
                HWND toast = showResultToast(*res, true);
                bool ok = res->success;
                delete res;
                if (!toast) {
                    PostQuitMessage(ok ? 0 : 1);
                }
            } else {
                PostQuitMessage(1);
            }
            return 0;
        }

        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

HWND createHiddenServerWindow() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    constexpr wchar_t kClassName[] = L"RC2PDF_ServerMessageWnd";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = serverWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    return CreateWindowExW(0, kClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);
}

} // namespace

int runComDropServer() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;

    HWND serverHwnd = createHiddenServerWindow();
    if (!serverHwnd) {
        CoUninitialize();
        return 1;
    }

    auto* factory = new DropTargetFactory(serverHwnd);
    DWORD regCookie = 0;
    hr = CoRegisterClassObject(
        CLSID_RC2PDFDropTarget,
        factory,
        CLSCTX_LOCAL_SERVER,
        REGCLS_SINGLEUSE | REGCLS_SUSPENDED,
        &regCookie);
    factory->Release();

    if (FAILED(hr)) {
        DestroyWindow(serverHwnd);
        CoUninitialize();
        return 1;
    }

    CoResumeClassObjects();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoRevokeClassObject(regCookie);
    DestroyWindow(serverHwnd);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

int runDirectCombineWithToast(std::vector<std::wstring> imagePaths) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;

    HWND serverHwnd = createHiddenServerWindow();
    if (!serverHwnd) {
        CoUninitialize();
        return 1;
    }
    KillTimer(serverHwnd, kIdleExitTimerId);

    startCombineWorker(serverHwnd, std::move(imagePaths));

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(serverHwnd);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

} // namespace rc2pdf
