#include "toast_window.hpp"
#include "d2d_utils.hpp"

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <format>
#include <string>

#pragma comment(lib, "user32.lib")

namespace rc2pdf {
namespace {

constexpr wchar_t kToastClassName[] = L"RC2PDF_ToastWindow";
constexpr UINT_PTR kAnimTimerId = 1;
constexpr UINT_PTR kDismissTimerId = 2;
constexpr float kLogicalW = 348.0f;
constexpr float kLogicalH = 78.0f;

struct ToastState {
    CombineResult result;
    bool quitOnClose = false;
    UINT dpi = 96;

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwFactory = nullptr;
    ID2D1HwndRenderTarget* rt = nullptr;
    ID2D1Bitmap* iconBitmap = nullptr;
    IDWriteTextFormat* titleFmt = nullptr;
    IDWriteTextFormat* bodyFmt = nullptr;
    IDWriteTextFormat* subFmt = nullptr;
    IDWriteTextFormat* closeFmt = nullptr;

    D2D1_RECT_F closeRect{kLogicalW - 30.0f, 8.0f, kLogicalW - 8.0f, 30.0f};
    bool hoverClose = false;
    bool hoverBody = false;
    bool mouseTracked = false;

    int alpha = 0;
    bool fadingOut = false;

    ~ToastState() {
        discardResources();
        if (titleFmt) titleFmt->Release();
        if (bodyFmt) bodyFmt->Release();
        if (subFmt) subFmt->Release();
        if (closeFmt) closeFmt->Release();
        if (dwFactory) dwFactory->Release();
        if (d2dFactory) d2dFactory->Release();
    }

    void discardResources() {
        if (iconBitmap) { iconBitmap->Release(); iconBitmap = nullptr; }
        if (rt) { rt->Release(); rt = nullptr; }
    }

    void ensureResources(HWND hwnd) {
        if (!d2dFactory) {
            D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory);
        }
        if (!dwFactory) {
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                reinterpret_cast<IUnknown**>(&dwFactory));
        }
        if (dwFactory && !titleFmt) {
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.5f, L"en-us", &titleFmt);
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", &bodyFmt);
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.0f, L"en-us", &subFmt);
            dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.0f, L"en-us", &closeFmt);

            if (bodyFmt) {
                bodyFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                IDWriteInlineObject* ellipsis = nullptr;
                if (SUCCEEDED(dwFactory->CreateEllipsisTrimmingSign(bodyFmt, &ellipsis)) && ellipsis) {
                    bodyFmt->SetTrimming(&trim, ellipsis);
                    ellipsis->Release();
                }
            }
            if (closeFmt) {
                closeFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                closeFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }

        if (!rt && d2dFactory) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            D2D1_SIZE_U pxSize = D2D1::SizeU(
                static_cast<UINT32>(std::max(1L, rc.right - rc.left)),
                static_cast<UINT32>(std::max(1L, rc.bottom - rc.top)));

            D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
            rtProps.dpiX = static_cast<float>(dpi);
            rtProps.dpiY = static_cast<float>(dpi);

            if (SUCCEEDED(d2dFactory->CreateHwndRenderTarget(
                    rtProps, D2D1::HwndRenderTargetProperties(hwnd, pxSize), &rt))) {
                iconBitmap = ui::loadEmbeddedPngBitmap(GetModuleHandleW(nullptr), rt);
            }
        }
    }

    void renderToTarget(ID2D1RenderTarget* target, ID2D1Bitmap* bmp) {
        if (!target) return;

        target->BeginDraw();
        target->Clear(ui::colorFromHex(0x161820));

        ID2D1SolidColorBrush* brush = nullptr;
        auto setColor = [&](uint32_t hex, float a = 1.0f) {
            if (!brush) {
                target->CreateSolidColorBrush(ui::colorFromHex(hex, a), &brush);
            } else {
                brush->SetColor(ui::colorFromHex(hex, a));
            }
        };

        // Subtle highlight card fill on hover (only when clickable)
        if (hoverBody && !hoverClose && result.success) {
            setColor(0x1E212B);
            target->FillRectangle(D2D1::RectF(0, 0, kLogicalW, kLogicalH), brush);
        }

        // Left status accent stripe
        uint32_t accentHex = result.success ? 0x22C55E : 0xEF4444;
        setColor(accentHex);
        target->FillRectangle(D2D1::RectF(0, 0, 3.5f, kLogicalH), brush);

        // App icon
        if (bmp) {
            D2D1_RECT_F iconRect = D2D1::RectF(16.0f, 20.0f, 52.0f, 56.0f);
            target->DrawBitmap(bmp, iconRect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }

        // Title
        setColor(0xF8FAFC);
        std::wstring title = result.success ? L"RC2PDF \u2014 Done" : L"RC2PDF \u2014 Error";
        if (titleFmt) {
            target->DrawText(title.c_str(), static_cast<UINT32>(title.size()), titleFmt,
                             D2D1::RectF(64.0f, 12.0f, kLogicalW - 36.0f, 32.0f), brush);
        }

        // Body summary
        setColor(0xE2E8F0);
        std::wstring body;
        if (result.success) {
            if (result.inputFileCount == 1) {
                body = std::format(L"Saved 1 image \u2192 {}", result.outputFileName);
            } else {
                body = std::format(L"Combined {} images \u2192 {}", result.inputFileCount, result.outputFileName);
            }
        } else {
            body = result.errorMessage.empty() ? L"Failed to combine images." : result.errorMessage;
        }
        if (bodyFmt) {
            target->DrawText(body.c_str(), static_cast<UINT32>(body.size()), bodyFmt,
                             D2D1::RectF(64.0f, 33.0f, kLogicalW - 14.0f, 53.0f), brush);
        }

        // Subtitle hint
        if (subFmt) {
            setColor(result.success ? 0x94A3B8 : 0xFCA5A5);
            std::wstring sub = result.success ? L"Click to reveal in File Explorer" : L"Right-click valid image files";
            target->DrawText(sub.c_str(), static_cast<UINT32>(sub.size()), subFmt,
                             D2D1::RectF(64.0f, 52.0f, kLogicalW - 14.0f, 70.0f), brush);
        }

        // Close button
        if (hoverClose) {
            setColor(0x2B303E);
            target->FillRoundedRectangle(D2D1::RoundedRect(closeRect, 6.0f, 6.0f), brush);
        }
        if (closeFmt) {
            setColor(hoverClose ? 0xF8FAFC : 0x94A3B8);
            const wchar_t* xStr = L"\u2715";
            target->DrawText(xStr, 1, closeFmt, closeRect, brush);
        }

        if (brush) brush->Release();
        if (target->EndDraw() == D2DERR_RECREATE_TARGET && target == rt) {
            discardResources();
        }
    }

    void paint(HWND hwnd) {
        ensureResources(hwnd);
        renderToTarget(rt, iconBitmap);
    }

    void paintToDc(HWND hwnd, HDC hdc) {
        ensureResources(hwnd);
        if (!d2dFactory) return;
        RECT rc{};
        GetClientRect(hwnd, &rc);
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
            static_cast<float>(dpi), static_cast<float>(dpi));
        ID2D1DCRenderTarget* dcRt = nullptr;
        if (SUCCEEDED(d2dFactory->CreateDCRenderTarget(&props, &dcRt)) && dcRt) {
            if (SUCCEEDED(dcRt->BindDC(hdc, &rc))) {
                ID2D1Bitmap* dcBmp = ui::loadEmbeddedPngBitmap(GetModuleHandleW(nullptr), dcRt);
                renderToTarget(dcRt, dcBmp);
                if (dcBmp) dcBmp->Release();
            }
            dcRt->Release();
        }
    }
};

LRESULT CALLBACK toastWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<ToastState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            auto* st = static_cast<ToastState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            return TRUE;
        }

        case WM_CREATE:
            SetTimer(hwnd, kAnimTimerId, 16, nullptr);
            SetTimer(hwnd, kDismissTimerId, 4500, nullptr);
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            if (state) state->paint(hwnd);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_PRINTCLIENT:
            if (state && (lParam & PRF_CLIENT)) {
                state->paintToDc(hwnd, reinterpret_cast<HDC>(wParam));
            }
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_MOUSEMOVE:
            if (state) {
                if (!state->mouseTracked) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    state->mouseTracked = true;
                    KillTimer(hwnd, kDismissTimerId);
                    if (state->fadingOut) {
                        state->fadingOut = false;
                        state->alpha = 248;
                        SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(state->alpha), LWA_ALPHA);
                        SetTimer(hwnd, kAnimTimerId, 16, nullptr);
                    }
                }
                float scale = static_cast<float>(state->dpi) / 96.0f;
                float x = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
                float y = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
                bool hc = ui::hitTestRect(state->closeRect, x, y);
                if (hc != state->hoverClose || !state->hoverBody) {
                    state->hoverClose = hc;
                    state->hoverBody = true;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;

        case WM_MOUSELEAVE:
            if (state) {
                state->mouseTracked = false;
                state->hoverClose = false;
                state->hoverBody = false;
                SetTimer(hwnd, kDismissTimerId, 2800, nullptr);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (state && LOWORD(lParam) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, (state->result.success || state->hoverClose) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_LBUTTONUP:
            if (state) {
                float scale = static_cast<float>(state->dpi) / 96.0f;
                float x = static_cast<float>(GET_X_LPARAM(lParam)) / scale;
                float y = static_cast<float>(GET_Y_LPARAM(lParam)) / scale;
                if (ui::hitTestRect(state->closeRect, x, y)) {
                    DestroyWindow(hwnd);
                    return 0;
                }
                if (state->result.success && !state->result.outputPdfPath.empty()) {
                    std::wstring args = L"/select,\"" + state->result.outputPdfPath + L"\"";
                    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
                    DestroyWindow(hwnd);
                    return 0;
                }
                DestroyWindow(hwnd);
            }
            return 0;

        case WM_TIMER:
            if (!state) break;
            if (wParam == kDismissTimerId) {
                KillTimer(hwnd, kDismissTimerId);
                state->fadingOut = true;
                SetTimer(hwnd, kAnimTimerId, 16, nullptr);
            } else if (wParam == kAnimTimerId) {
                if (!state->fadingOut) {
                    state->alpha = std::min(248, state->alpha + 28);
                    SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(state->alpha), LWA_ALPHA);
                    if (state->alpha >= 248) {
                        KillTimer(hwnd, kAnimTimerId);
                    }
                } else {
                    state->alpha = std::max(0, state->alpha - 20);
                    SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(state->alpha), LWA_ALPHA);
                    if (state->alpha <= 0) {
                        KillTimer(hwnd, kAnimTimerId);
                        DestroyWindow(hwnd);
                    }
                }
            }
            return 0;

        case WM_DESTROY: {
            bool shouldQuit = state && state->quitOnClose;
            delete state;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            if (shouldQuit) {
                PostQuitMessage(0);
            }
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

HWND showResultToast(const CombineResult& result, bool quitOnClose) {
    HINSTANCE hInst = GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = toastWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kToastClassName;
    RegisterClassExW(&wc);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);

    HMONITOR mon = MonitorFromPoint(POINT{workArea.right - 10, workArea.bottom - 10}, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    HDC hdc = GetDC(nullptr);
    if (hdc) {
        dpiX = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX));
        ReleaseDC(nullptr, hdc);
    }
    (void)mon;
    (void)dpiY;

    float scale = static_cast<float>(dpiX) / 96.0f;
    int pxW = static_cast<int>(kLogicalW * scale + 0.5f);
    int pxH = static_cast<int>(kLogicalH * scale + 0.5f);
    int margin = static_cast<int>(16.0f * scale + 0.5f);

    int x = workArea.right - pxW - margin;
    int y = workArea.bottom - pxH - margin;

    auto* state = new ToastState();
    state->result = result;
    state->quitOnClose = quitOnClose;
    state->dpi = dpiX;

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        kToastClassName,
        L"RC2PDF",
        WS_POPUP,
        x, y, pxW, pxH,
        nullptr, nullptr, hInst, state);

    if (!hwnd) {
        delete state;
        return nullptr;
    }

    UINT actualDpi = GetDpiForWindow(hwnd);
    if (actualDpi != 0 && actualDpi != dpiX) {
        state->dpi = actualDpi;
        float s2 = static_cast<float>(actualDpi) / 96.0f;
        pxW = static_cast<int>(kLogicalW * s2 + 0.5f);
        pxH = static_cast<int>(kLogicalH * s2 + 0.5f);
        margin = static_cast<int>(16.0f * s2 + 0.5f);
        SetWindowPos(hwnd, HWND_TOPMOST, workArea.right - pxW - margin, workArea.bottom - pxH - margin,
                     pxW, pxH, SWP_NOACTIVATE);
    }

    ui::applyModernWindowFrame(hwnd, 0x2F3443);
    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(hwnd);
    return hwnd;
}

} // namespace rc2pdf
