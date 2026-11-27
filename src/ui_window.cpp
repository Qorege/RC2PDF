#include "ui_window.hpp"
#include "d2d_utils.hpp"
#include "resource.h"
#include "shell_reg.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <string>

#pragma comment(lib, "comctl32.lib")

namespace rc2pdf {
namespace {

constexpr wchar_t kMainWndClass[] = L"RC2PDF_MainWindow";
constexpr float kLogicalW = 392.0f;
constexpr float kLogicalH = 228.0f;

enum class HitArea {
    None,
    Minimize,
    Close,
    Install,
    Uninstall,
    GitHub
};

struct MainUiState {
    UINT dpi = 96;
    HWND hwnd = nullptr;
    HWND tooltipHwnd = nullptr;

    ID2D1Factory* d2dFactory = nullptr;
    IDWriteFactory* dwFactory = nullptr;
    ID2D1HwndRenderTarget* rt = nullptr;
    ID2D1Bitmap* iconBitmap = nullptr;
    ID2D1PathGeometry* githubGeo = nullptr;

    IDWriteTextFormat* titleFmt = nullptr;
    IDWriteTextFormat* subtitleFmt = nullptr;
    IDWriteTextFormat* badgeFmt = nullptr;
    IDWriteTextFormat* btnFmt = nullptr;
    IDWriteTextFormat* hintFmt = nullptr;
    IDWriteTextFormat* capBtnFmt = nullptr;

    D2D1_RECT_F minRect{kLogicalW - 68.0f, 10.0f, kLogicalW - 40.0f, 34.0f};
    D2D1_RECT_F closeRect{kLogicalW - 36.0f, 10.0f, kLogicalW - 8.0f, 34.0f};
    D2D1_RECT_F installRect{24.0f, 118.0f, 190.0f, 160.0f};
    D2D1_RECT_F uninstallRect{202.0f, 118.0f, 368.0f, 160.0f};
    D2D1_RECT_F githubRect{340.0f, 182.0f, 370.0f, 212.0f};

    HitArea hover = HitArea::None;
    HitArea pressed = HitArea::None;
    int focusIndex = 0; // 0: Install, 1: Uninstall, 2: GitHub (used on keyboard Tab)
    bool showFocusRing = false;
    bool mouseTracked = false;

    InstallStatus installStatus = InstallStatus::NotInstalled;
    std::wstring feedbackText;
    uint32_t feedbackColorHex = 0x94A3B8;

    ~MainUiState() {
        discardRenderTarget();
        if (githubGeo) githubGeo->Release();
        if (titleFmt) titleFmt->Release();
        if (subtitleFmt) subtitleFmt->Release();
        if (badgeFmt) badgeFmt->Release();
        if (btnFmt) btnFmt->Release();
        if (hintFmt) hintFmt->Release();
        if (capBtnFmt) capBtnFmt->Release();
        if (dwFactory) dwFactory->Release();
        if (d2dFactory) d2dFactory->Release();
    }

    void refreshStatus(bool resetFeedback = false) {
        installStatus = queryInstallStatus();
        if (resetFeedback) {
            if (installStatus == InstallStatus::Installed) {
                feedbackText = L"Ready \u2014 Right-click images \u2192 Combine to PDF";
                feedbackColorHex = 0x94A3B8;
            } else if (installStatus == InstallStatus::PathMismatch) {
                feedbackText = L"Executable moved \u2014 click Install to update path";
                feedbackColorHex = 0xFBBF24;
            } else {
                feedbackText = L"Click Install to add right-click PDF option";
                feedbackColorHex = 0x94A3B8;
            }
        }
    }

    void discardRenderTarget() {
        if (iconBitmap) { iconBitmap->Release(); iconBitmap = nullptr; }
        if (rt) { rt->Release(); rt = nullptr; }
    }

    void buildGithubGeometry() {
        if (!d2dFactory || githubGeo) return;
        if (FAILED(d2dFactory->CreatePathGeometry(&githubGeo)) || !githubGeo) return;

        ID2D1GeometrySink* sink = nullptr;
        if (FAILED(githubGeo->Open(&sink)) || !sink) {
            githubGeo->Release();
            githubGeo = nullptr;
            return;
        }

        // Exact GitHub Octocat mark path in 16x16 coordinate space
        D2D1_POINT_2F cur{8.0f, 0.0f};
        sink->BeginFigure(cur, D2D1_FIGURE_BEGIN_FILLED);

        auto absBezier = [&](float x1, float y1, float x2, float y2, float x3, float y3) {
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x3, y3)));
            cur = D2D1::Point2F(x3, y3);
        };
        auto relBezier = [&](float dx1, float dy1, float dx2, float dy2, float dx3, float dy3) {
            absBezier(cur.x + dx1, cur.y + dy1, cur.x + dx2, cur.y + dy2, cur.x + dx3, cur.y + dy3);
        };

        absBezier(3.58f, 0.0f, 0.0f, 3.58f, 0.0f, 8.0f);
        relBezier(0.0f, 3.54f, 2.29f, 6.53f, 5.47f, 7.59f);
        relBezier(0.4f, 0.07f, 0.55f, -0.17f, 0.55f, -0.38f);
        relBezier(0.0f, -0.19f, -0.01f, -0.82f, -0.01f, -1.49f);
        relBezier(-2.01f, 0.37f, -2.53f, -0.49f, -2.69f, -0.94f);
        relBezier(-0.09f, -0.23f, -0.48f, -0.94f, -0.82f, -1.13f);
        relBezier(-0.28f, -0.15f, -0.68f, -0.52f, -0.01f, -0.53f);
        relBezier(0.63f, -0.01f, 1.08f, 0.58f, 1.23f, 0.82f);
        relBezier(0.72f, 1.21f, 1.87f, 0.87f, 2.33f, 0.66f);
        relBezier(0.07f, -0.52f, 0.28f, -0.87f, 0.51f, -1.07f);
        relBezier(-1.78f, -0.2f, -3.64f, -0.89f, -3.64f, -3.95f);
        relBezier(0.0f, -0.87f, 0.31f, -1.59f, 0.82f, -2.15f);
        relBezier(-0.08f, -0.2f, -0.36f, -1.02f, 0.08f, -2.12f);
        relBezier(0.0f, 0.0f, 0.67f, -0.21f, 2.2f, 0.82f);
        relBezier(0.64f, -0.18f, 1.32f, -0.27f, 2.0f, -0.27f);
        relBezier(0.68f, 0.0f, 1.36f, 0.09f, 2.0f, 0.27f);
        relBezier(1.53f, -1.04f, 2.2f, -0.82f, 2.2f, -0.82f);
        relBezier(0.44f, 1.1f, 0.16f, 1.92f, 0.08f, 2.12f);
        relBezier(0.51f, 0.56f, 0.82f, 1.27f, 0.82f, 2.15f);
        relBezier(0.0f, 3.07f, -1.87f, 3.75f, -3.65f, 3.95f);
        relBezier(0.29f, 0.25f, 0.54f, 0.73f, 0.54f, 1.48f);
        relBezier(0.0f, 1.07f, -0.01f, 1.93f, -0.01f, 2.2f);
        relBezier(0.0f, 0.21f, 0.15f, 0.46f, 0.55f, 0.38f);

        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(16.0f, 8.0f),
            D2D1::SizeF(8.013f, 8.013f),
            0.0f,
            D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL));
        cur = D2D1::Point2F(16.0f, 8.0f);
        relBezier(0.0f, -4.42f, -3.58f, -8.0f, -8.0f, -8.0f);

        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        sink->Release();
    }

    void ensureResources() {
        if (!d2dFactory) {
            D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory);
            buildGithubGeometry();
        }
        if (!dwFactory) {
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                reinterpret_cast<IUnknown**>(&dwFactory));
        }
        if (dwFactory && !titleFmt) {
            dwFactory->CreateTextFormat(L"Segoe UI Variable Display", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 21.0f, L"en-us", &titleFmt);
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.5f, L"en-us", &subtitleFmt);
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.0f, L"en-us", &badgeFmt);
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 13.5f, L"en-us", &btnFmt);
            dwFactory->CreateTextFormat(L"Segoe UI Variable Text", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"en-us", &hintFmt);
            dwFactory->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-us", &capBtnFmt);

            if (badgeFmt) {
                badgeFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                badgeFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
            if (btnFmt) {
                btnFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                btnFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
            if (hintFmt) {
                hintFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                hintFmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
            if (capBtnFmt) {
                capBtnFmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                capBtnFmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }

        if (!rt && d2dFactory && hwnd) {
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

    HitArea hitTest(float x, float y) const {
        if (ui::hitTestRect(closeRect, x, y)) return HitArea::Close;
        if (ui::hitTestRect(minRect, x, y)) return HitArea::Minimize;
        if (ui::hitTestRect(installRect, x, y)) return HitArea::Install;
        if (ui::hitTestRect(uninstallRect, x, y)) return HitArea::Uninstall;
        if (ui::hitTestRect(githubRect, x, y)) return HitArea::GitHub;
        return HitArea::None;
    }

    void triggerAction(HitArea area) {
        if (area == HitArea::Minimize) {
            ShowWindow(hwnd, SW_MINIMIZE);
        } else if (area == HitArea::Close) {
            DestroyWindow(hwnd);
        } else if (area == HitArea::Install) {
            std::wstring err;
            if (installContextMenu(err)) {
                refreshStatus(false);
                feedbackText = L"Context menu installed successfully";
                feedbackColorHex = 0x4ADE80;
            } else {
                feedbackText = err;
                feedbackColorHex = 0xFCA5A5;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (area == HitArea::Uninstall) {
            std::wstring err;
            if (uninstallContextMenu(err)) {
                refreshStatus(false);
                feedbackText = L"Context menu removed";
                feedbackColorHex = 0x94A3B8;
            } else {
                feedbackText = err;
                feedbackColorHex = 0xFCA5A5;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (area == HitArea::GitHub) {
            ShellExecuteW(hwnd, L"open", kRepoUrl, nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    void renderToTarget(ID2D1RenderTarget* target, ID2D1Bitmap* bmp) {
        if (!target) return;

        target->BeginDraw();

        // Deep modern slate background
        target->Clear(ui::colorFromHex(0x13151B));

        ID2D1SolidColorBrush* brush = nullptr;
        auto setColor = [&](uint32_t hex, float a = 1.0f) {
            if (!brush) {
                target->CreateSolidColorBrush(ui::colorFromHex(hex, a), &brush);
            } else {
                brush->SetColor(ui::colorFromHex(hex, a));
            }
        };

        // Top subtle radial header glow
        {
            D2D1_GRADIENT_STOP stops[2] = {
                {0.0f, ui::colorFromHex(0xEF4444, 0.11f)},
                {1.0f, ui::colorFromHex(0xEF4444, 0.0f)}
            };
            ID2D1GradientStopCollection* stopCol = nullptr;
            if (SUCCEEDED(target->CreateGradientStopCollection(stops, 2, &stopCol)) && stopCol) {
                ID2D1RadialGradientBrush* radBrush = nullptr;
                D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES radProps =
                    D2D1::RadialGradientBrushProperties(D2D1::Point2F(48.0f, 60.0f), D2D1::Point2F(0, 0), 130.0f, 110.0f);
                if (SUCCEEDED(target->CreateRadialGradientBrush(radProps, stopCol, &radBrush)) && radBrush) {
                    target->FillRectangle(D2D1::RectF(0, 0, kLogicalW, kLogicalH), radBrush);
                    radBrush->Release();
                }
                stopCol->Release();
            }
        }

        // Caption Minimize & Close buttons
        if (hover == HitArea::Minimize) {
            setColor(pressed == HitArea::Minimize ? 0x202430 : 0x262A36);
            target->FillRoundedRectangle(D2D1::RoundedRect(minRect, 6.0f, 6.0f), brush);
        }
        if (capBtnFmt) {
            setColor(hover == HitArea::Minimize ? 0xF8FAFC : 0x8A93A6);
            target->DrawText(L"\u2014", 1, capBtnFmt, minRect, brush);
        }

        if (hover == HitArea::Close) {
            setColor(pressed == HitArea::Close ? 0x9F1239 : 0xE11D48);
            target->FillRoundedRectangle(D2D1::RoundedRect(closeRect, 6.0f, 6.0f), brush);
        }
        if (capBtnFmt) {
            setColor(hover == HitArea::Close ? 0xFFFFFF : 0x8A93A6);
            target->DrawText(L"\u2715", 1, capBtnFmt, closeRect, brush);
        }

        // App icon
        if (bmp) {
            target->DrawBitmap(bmp, D2D1::RectF(24.0f, 36.0f, 72.0f, 84.0f), 1.0f,
                               D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }

        // App Title
        if (titleFmt) {
            setColor(0xF8FAFC);
            target->DrawText(L"RC2PDF", 6, titleFmt, D2D1::RectF(86.0f, 34.0f, 184.0f, 62.0f), brush);
        }

        // Status Pill
        uint32_t pillBg = 0x222632;
        uint32_t dotClr = 0x64748B;
        uint32_t txtClr = 0x94A3B8;
        std::wstring statusLabel = L"Not installed";
        if (installStatus == InstallStatus::Installed) {
            pillBg = 0x132B1E;
            dotClr = 0x22C55E;
            txtClr = 0x4ADE80;
            statusLabel = L"Installed";
        } else if (installStatus == InstallStatus::PathMismatch) {
            pillBg = 0x2D2212;
            dotClr = 0xF59E0B;
            txtClr = 0xFBBF24;
            statusLabel = L"Update path";
        }

        float pillW = (installStatus == InstallStatus::Installed) ? 84.0f : 104.0f;
        D2D1_RECT_F pillRect = D2D1::RectF(186.0f, 39.0f, 186.0f + pillW, 60.0f);
        setColor(pillBg);
        target->FillRoundedRectangle(D2D1::RoundedRect(pillRect, 10.5f, 10.5f), brush);
        setColor(dotClr);
        target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pillRect.left + 12.0f, 49.5f), 3.2f, 3.2f), brush);
        if (badgeFmt) {
            setColor(txtClr);
            D2D1_RECT_F pillTxt = D2D1::RectF(pillRect.left + 18.0f, pillRect.top, pillRect.right - 6.0f, pillRect.bottom);
            target->DrawText(statusLabel.c_str(), static_cast<UINT32>(statusLabel.size()), badgeFmt, pillTxt, brush);
        }

        // Subtitle
        if (subtitleFmt) {
            setColor(0x94A3B8);
            const wchar_t sub[] = L"Lossless right-click image combiner";
            target->DrawText(sub, static_cast<UINT32>(wcslen(sub)), subtitleFmt,
                             D2D1::RectF(86.0f, 64.0f, kLogicalW - 24.0f, 86.0f), brush);
        }

        // Button 1: Install (coral-red accent)
        uint32_t instFill = 0xEF4444;
        if (pressed == HitArea::Install) instFill = 0xB91C1C;
        else if (hover == HitArea::Install) instFill = 0xDC2626;
        setColor(instFill);
        target->FillRoundedRectangle(D2D1::RoundedRect(installRect, 10.0f, 10.0f), brush);
        if (showFocusRing && focusIndex == 0) {
            setColor(0xFCA5A5);
            target->DrawRoundedRectangle(D2D1::RoundedRect(
                D2D1::RectF(installRect.left - 2, installRect.top - 2, installRect.right + 2, installRect.bottom + 2),
                12.0f, 12.0f), brush, 1.5f);
        }
        if (btnFmt) {
            setColor(0xFFFFFF);
            target->DrawText(L"Install", 7, btnFmt, installRect, brush);
        }

        // Button 2: Uninstall (dark slate)
        uint32_t unFill = 0x1E212B;
        uint32_t unBorder = 0x323746;
        if (pressed == HitArea::Uninstall) {
            unFill = 0x191B23;
            unBorder = 0x474E63;
        } else if (hover == HitArea::Uninstall) {
            unFill = 0x262A36;
            unBorder = 0x474E63;
        }
        setColor(unFill);
        target->FillRoundedRectangle(D2D1::RoundedRect(uninstallRect, 10.0f, 10.0f), brush);
        setColor(unBorder);
        target->DrawRoundedRectangle(D2D1::RoundedRect(uninstallRect, 10.0f, 10.0f), brush, 1.0f);
        if (showFocusRing && focusIndex == 1) {
            setColor(0x94A3B8);
            target->DrawRoundedRectangle(D2D1::RoundedRect(
                D2D1::RectF(uninstallRect.left - 2, uninstallRect.top - 2, uninstallRect.right + 2, uninstallRect.bottom + 2),
                12.0f, 12.0f), brush, 1.5f);
        }
        if (btnFmt) {
            setColor(0xE2E8F0);
            target->DrawText(L"Uninstall", 9, btnFmt, uninstallRect, brush);
        }

        // Subtle footer divider
        setColor(0x232734);
        target->DrawLine(D2D1::Point2F(24.0f, 174.0f), D2D1::Point2F(kLogicalW - 24.0f, 174.0f), brush, 1.0f);

        // Footer status text
        if (hintFmt) {
            setColor(feedbackColorHex);
            target->DrawText(feedbackText.c_str(), static_cast<UINT32>(feedbackText.size()), hintFmt,
                             D2D1::RectF(24.0f, 182.0f, 332.0f, 212.0f), brush);
        }

        // Small GitHub icon button
        if (hover == HitArea::GitHub || (showFocusRing && focusIndex == 2)) {
            setColor(pressed == HitArea::GitHub ? 0x1E222D : 0x272C3A);
            target->FillRoundedRectangle(D2D1::RoundedRect(githubRect, 8.0f, 8.0f), brush);
            if (showFocusRing && focusIndex == 2) {
                setColor(0x64748B);
                target->DrawRoundedRectangle(D2D1::RoundedRect(githubRect, 8.0f, 8.0f), brush, 1.2f);
            }
        }

        if (githubGeo) {
            float iconSize = 16.0f;
            float ox = (githubRect.left + githubRect.right - iconSize) * 0.5f;
            float oy = (githubRect.top + githubRect.bottom - iconSize) * 0.5f;
            D2D1::Matrix3x2F oldXf;
            target->GetTransform(&oldXf);
            target->SetTransform(D2D1::Matrix3x2F::Translation(ox, oy));
            setColor(hover == HitArea::GitHub ? 0xFFFFFF : 0x94A3B8);
            target->FillGeometry(githubGeo, brush);
            target->SetTransform(oldXf);
        }

        if (brush) brush->Release();
        if (target->EndDraw() == D2DERR_RECREATE_TARGET && target == rt) {
            discardRenderTarget();
        }
    }

    void paint() {
        ensureResources();
        renderToTarget(rt, iconBitmap);
    }

    void paintToDc(HDC hdc) {
        ensureResources();
        if (!d2dFactory || !hwnd) return;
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

void updateTooltipToolRect(MainUiState* state) {
    if (!state || !state->tooltipHwnd) return;
    float scale = static_cast<float>(state->dpi) / 96.0f;
    TOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.hwnd = state->hwnd;
    ti.uId = 1;
    ti.rect.left = static_cast<LONG>(state->githubRect.left * scale);
    ti.rect.top = static_cast<LONG>(state->githubRect.top * scale);
    ti.rect.right = static_cast<LONG>(state->githubRect.right * scale);
    ti.rect.bottom = static_cast<LONG>(state->githubRect.bottom * scale);
    SendMessageW(state->tooltipHwnd, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&ti));
}

LRESULT CALLBACK mainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<MainUiState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_NCCREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            auto* st = static_cast<MainUiState*>(cs->lpCreateParams);
            st->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
            return TRUE;
        }

        case WM_CREATE:
            if (state) {
                state->refreshStatus(true);

                // Native tooltip for the GitHub button showing the repo URL
                INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
                InitCommonControlsEx(&icc);
                state->tooltipHwnd = CreateWindowExW(
                    WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                    WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                    CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                    hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
                if (state->tooltipHwnd) {
                    float scale = static_cast<float>(state->dpi) / 96.0f;
                    TOOLINFOW ti{};
                    ti.cbSize = sizeof(ti);
                    ti.uFlags = TTF_SUBCLASS;
                    ti.hwnd = hwnd;
                    ti.uId = 1;
                    ti.lpszText = const_cast<LPWSTR>(kRepoUrl);
                    ti.rect.left = static_cast<LONG>(state->githubRect.left * scale);
                    ti.rect.top = static_cast<LONG>(state->githubRect.top * scale);
                    ti.rect.right = static_cast<LONG>(state->githubRect.right * scale);
                    ti.rect.bottom = static_cast<LONG>(state->githubRect.bottom * scale);
                    SendMessageW(state->tooltipHwnd, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
                }
            }
            return 0;

        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            if (state) state->paint();
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_PRINTCLIENT:
            if (state && (lParam & PRF_CLIENT)) {
                state->paintToDc(reinterpret_cast<HDC>(wParam));
            }
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_SIZE:
            if (state && state->rt) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                state->rt->Resize(D2D1::SizeU(
                    static_cast<UINT32>(std::max(1L, rc.right - rc.left)),
                    static_cast<UINT32>(std::max(1L, rc.bottom - rc.top))));
            }
            return 0;

        case WM_DPICHANGED:
            if (state) {
                state->dpi = HIWORD(wParam);
                if (state->rt) {
                    state->rt->SetDpi(static_cast<float>(state->dpi), static_cast<float>(state->dpi));
                }
                const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                updateTooltipToolRect(state);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_NCHITTEST:
            if (state) {
                POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
                ScreenToClient(hwnd, &pt);
                float scale = static_cast<float>(state->dpi) / 96.0f;
                HitArea ha = state->hitTest(static_cast<float>(pt.x) / scale, static_cast<float>(pt.y) / scale);
                if (ha == HitArea::None) {
                    return HTCAPTION; // Drag window freely from any non-button area
                }
                return HTCLIENT;
            }
            break;

        case WM_MOUSEMOVE:
            if (state) {
                if (!state->mouseTracked) {
                    TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                    TrackMouseEvent(&tme);
                    state->mouseTracked = true;
                }
                float scale = static_cast<float>(state->dpi) / 96.0f;
                HitArea ha = state->hitTest(static_cast<float>(GET_X_LPARAM(lParam)) / scale,
                                            static_cast<float>(GET_Y_LPARAM(lParam)) / scale);
                if (ha != state->hover) {
                    state->hover = ha;
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            return 0;

        case WM_MOUSELEAVE:
            if (state) {
                state->mouseTracked = false;
                state->hover = HitArea::None;
                state->pressed = HitArea::None;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_SETCURSOR:
            if (state && LOWORD(lParam) == HTCLIENT) {
                bool isClickable = (state->hover == HitArea::Install ||
                                    state->hover == HitArea::Uninstall ||
                                    state->hover == HitArea::GitHub);
                SetCursor(LoadCursorW(nullptr, isClickable ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_LBUTTONDOWN:
            if (state) {
                state->showFocusRing = false;
                float scale = static_cast<float>(state->dpi) / 96.0f;
                state->pressed = state->hitTest(static_cast<float>(GET_X_LPARAM(lParam)) / scale,
                                                static_cast<float>(GET_Y_LPARAM(lParam)) / scale);
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;

        case WM_LBUTTONUP:
            if (state) {
                ReleaseCapture();
                float scale = static_cast<float>(state->dpi) / 96.0f;
                HitArea released = state->hitTest(static_cast<float>(GET_X_LPARAM(lParam)) / scale,
                                                  static_cast<float>(GET_Y_LPARAM(lParam)) / scale);
                HitArea wasPressed = state->pressed;
                state->pressed = HitArea::None;
                InvalidateRect(hwnd, nullptr, FALSE);
                if (released != HitArea::None && released == wasPressed) {
                    state->triggerAction(released);
                }
            }
            return 0;

        case WM_KEYDOWN:
            if (state) {
                if (wParam == VK_TAB) {
                    bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                    state->showFocusRing = true;
                    state->focusIndex = (state->focusIndex + (shift ? 2 : 1)) % 3;
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else if (wParam == VK_RETURN || wParam == VK_SPACE) {
                    HitArea target = (state->focusIndex == 0) ? HitArea::Install :
                                     (state->focusIndex == 1) ? HitArea::Uninstall : HitArea::GitHub;
                    state->triggerAction(target);
                } else if (wParam == VK_ESCAPE) {
                    DestroyWindow(hwnd);
                }
            }
            return 0;

        case WM_DESTROY:
            delete state;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int runMainWindow() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) return 1;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HICON hAppIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = mainWndProc;
    wc.hInstance = hInst;
    wc.hIcon = hAppIcon;
    wc.hIconSm = hAppIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kMainWndClass;
    RegisterClassExW(&wc);

    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);

    UINT dpiX = 96;
    HDC hdc = GetDC(nullptr);
    if (hdc) {
        dpiX = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSX));
        ReleaseDC(nullptr, hdc);
    }

    float scale = static_cast<float>(dpiX) / 96.0f;
    int pxW = static_cast<int>(kLogicalW * scale + 0.5f);
    int pxH = static_cast<int>(kLogicalH * scale + 0.5f);
    int x = workArea.left + ((workArea.right - workArea.left) - pxW) / 2;
    int y = workArea.top + ((workArea.bottom - workArea.top) - pxH) / 2;

    auto* state = new MainUiState();
    state->dpi = dpiX;

    HWND hwnd = CreateWindowExW(
        WS_EX_APPWINDOW,
        kMainWndClass,
        L"RC2PDF",
        WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
        x, y, pxW, pxH,
        nullptr, nullptr, hInst, state);

    if (!hwnd) {
        delete state;
        CoUninitialize();
        return 1;
    }

    UINT winDpi = GetDpiForWindow(hwnd);
    if (winDpi != 0 && winDpi != dpiX) {
        state->dpi = winDpi;
        float s2 = static_cast<float>(winDpi) / 96.0f;
        pxW = static_cast<int>(kLogicalW * s2 + 0.5f);
        pxH = static_cast<int>(kLogicalH * s2 + 0.5f);
        x = workArea.left + ((workArea.right - workArea.left) - pxW) / 2;
        y = workArea.top + ((workArea.bottom - workArea.top) - pxH) / 2;
        SetWindowPos(hwnd, nullptr, x, y, pxW, pxH, SWP_NOZORDER);
        updateTooltipToolRect(state);
    }

    ui::applyModernWindowFrame(hwnd, 0x2B2F3C);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return static_cast<int>(msg.wParam);
}

} // namespace rc2pdf
