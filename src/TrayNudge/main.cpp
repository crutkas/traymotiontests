// TrayMotion — POC 2: Tray "nudge" (native C++ / Win32 + Direct2D, drop-and-run)
//
// A DesktopGrass-style calm overlay that "peeks" up from where the system tray
// is, plays a brief sprout animation, then settles back down and fades. It is
// click-through, topmost, non-activating, and per-pixel alpha-blended, so input
// passes straight through to the taskbar/tray underneath.
//
// Rendering: Direct2D draws a vector sprout into a premultiplied-BGRA WIC bitmap;
// the pixels are pushed to a WS_EX_LAYERED window via UpdateLayeredWindow(ULW_ALPHA).
// Per the R3 research note, this is the simplest robust path for a small, short-
// lived popup (no DirectComposition device-loss/swap-chain bookkeeping needed) and
// still gives true per-pixel alpha. The motion respects "reduce motion".
//
// Anchoring: we own a tray icon, so Shell_NotifyIconGetRect gives us the exact
// icon rectangle; we fall back to ABM_GETTASKBARPOS for the taskbar edge. The
// nudge is edge-aware (rises from whichever side the taskbar is on).

#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <d2d1.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT kTrayId = 1;
constexpr UINT kAnimTimer = 1;
constexpr UINT kIdleTimer = 2;            // periodic ambient nudge
constexpr int  kNudgeDip = 116;           // logical size of the nudge canvas
constexpr UINT kMenuNudge = 100;
constexpr UINT kMenuAmbient = 101;
constexpr UINT kMenuQuit = 102;

enum class Edge { Bottom, Top, Left, Right };

// --- Animation timeline (ms) ------------------------------------------------
constexpr double kIn = 320.0;
constexpr double kSettle = 470.0;
constexpr double kHoldEnd = 1500.0;
constexpr double kOutEnd = 2050.0;

HINSTANCE g_inst = nullptr;
HWND g_msgWnd = nullptr;        // hidden owner of the tray icon + timers
HWND g_nudgeWnd = nullptr;      // the layered popup
NOTIFYICONDATAW g_nid = {};
bool g_ambient = true;
bool g_reduceMotion = false;

ComPtr<ID2D1Factory> g_d2d;
ComPtr<IWICImagingFactory> g_wic;

LARGE_INTEGER g_qpf = {};
LARGE_INTEGER g_animStart = {};
int g_pxSize = kNudgeDip;       // device-pixel canvas size (DPI scaled)
Edge g_edge = Edge::Bottom;
POINT g_anchorTopLeft = {};     // where to position the window (screen px)

double Clamp01(double v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
double EaseOutCubic(double t) { t = Clamp01(t); double u = 1 - t; return 1 - u * u * u; }
double EaseInOut(double t) { t = Clamp01(t); return t < 0.5 ? 4*t*t*t : 1 - std::pow(-2*t+2,3)/2; }

bool SystemReduceMotion() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on == FALSE;
}

// --- Anchor: find our icon rect (preferred) or the taskbar edge -------------
void ComputeAnchor() {
    UINT dpi = GetDpiForWindow(g_msgWnd ? g_msgWnd : GetDesktopWindow());
    if (dpi == 0) dpi = 96;
    g_pxSize = MulDiv(kNudgeDip, (int)dpi, 96);

    RECT icon = {};
    bool haveIcon = false;
    NOTIFYICONIDENTIFIER id = {};
    id.cbSize = sizeof(id);
    id.hWnd = g_msgWnd;
    id.uID = kTrayId;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&id, &icon)) &&
        (icon.right - icon.left) > 0) {
        haveIcon = true;
    }

    APPBARDATA abd = { sizeof(abd) };
    g_edge = Edge::Bottom;
    if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
        switch (abd.uEdge) {
            case ABE_TOP: g_edge = Edge::Top; break;
            case ABE_LEFT: g_edge = Edge::Left; break;
            case ABE_RIGHT: g_edge = Edge::Right; break;
            default: g_edge = Edge::Bottom; break;
        }
    }

    // Center point of the tray icon (or the tray corner) to anchor against.
    POINT c;
    if (haveIcon) {
        c.x = (icon.left + icon.right) / 2;
        c.y = (icon.top + icon.bottom) / 2;
    } else {
        c.x = abd.rc.right - 40;
        c.y = (abd.rc.top + abd.rc.bottom) / 2;
    }

    const int gap = MulDiv(10, (int)dpi, 96);
    int x = c.x - g_pxSize / 2;
    int y = 0;
    switch (g_edge) {
        case Edge::Bottom: y = (haveIcon ? icon.top : abd.rc.top) - g_pxSize - gap; break;
        case Edge::Top:    y = (haveIcon ? icon.bottom : abd.rc.bottom) + gap; break;
        case Edge::Left:   x = (haveIcon ? icon.right : abd.rc.right) + gap;
                           y = c.y - g_pxSize / 2; break;
        case Edge::Right:  x = (haveIcon ? icon.left : abd.rc.left) - g_pxSize - gap;
                           y = c.y - g_pxSize / 2; break;
    }

    // Clamp to the monitor work area containing the anchor.
    HMONITOR mon = MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    if (GetMonitorInfoW(mon, &mi)) {
        const int m = MulDiv(8, (int)dpi, 96);
        x = std::max((int)mi.rcWork.left + m, std::min(x, (int)mi.rcWork.right - g_pxSize - m));
        y = std::max((int)mi.rcWork.top + m, std::min(y, (int)mi.rcWork.bottom - g_pxSize - m));
    }
    g_anchorTopLeft = { x, y };
}

// --- Draw one frame of the sprout into a premultiplied-BGRA WIC bitmap ------
// `progress` 0..1 reveals the sprout growing; `opacity` and `scale`/`dy` drive
// the pop/settle/fade choreography.
HRESULT RenderFrame(double progress, double opacity, double scale, double dyPx,
                    ComPtr<IWICBitmap>& outBmp) {
    const UINT S = (UINT)g_pxSize;
    HRESULT hr = g_wic->CreateBitmap(S, S, GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapCacheOnLoad, &outBmp);
    if (FAILED(hr)) return hr;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1RenderTarget> rt;
    hr = g_d2d->CreateWicBitmapRenderTarget(outBmp.Get(), props, &rt);
    if (FAILED(hr)) return hr;

    const float a = (float)Clamp01(opacity);
    const float cs = (float)g_pxSize;

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0.0f));

    // Pop/settle transform: scale about the bottom-center, vertical settle offset.
    D2D1_MATRIX_3X2_F xf =
        D2D1::Matrix3x2F::Scale((float)scale, (float)scale, D2D1::Point2F(cs * 0.5f, cs * 0.92f)) *
        D2D1::Matrix3x2F::Translation(0.0f, (float)dyPx);
    rt->SetTransform(xf);

    // Soft rounded "card" backdrop — calm, low-alpha, theme-neutral.
    ComPtr<ID2D1SolidColorBrush> card;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.105f, 0.121f, 0.137f, 0.78f * a), &card);
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
        D2D1::RectF(cs*0.10f, cs*0.10f, cs*0.90f, cs*0.90f), cs*0.18f, cs*0.18f);
    rt->FillRoundedRectangle(rr, card.Get());

    // A subtle lighter rim for a soft "glass" feel.
    ComPtr<ID2D1SolidColorBrush> rim;
    rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.06f * a), &rim);
    rt->DrawRoundedRectangle(rr, rim.Get(), cs*0.012f);

    // --- The sprout: a stem that grows, with two leaves unfurling ----------
    const float baseX = cs * 0.5f;
    const float baseY = cs * 0.78f;
    const float grow = (float)EaseOutCubic(progress);
    const float stemTopY = baseY - cs * 0.34f * grow;

    ComPtr<ID2D1SolidColorBrush> stem;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.36f, 0.72f, 0.36f, a), &stem);
    // Gentle sway keyed to a slow sine over the frame's progress.
    const float sway = std::sin((float)progress * 3.14159f) * cs * 0.02f;

    ComPtr<ID2D1PathGeometry> stemPath;
    g_d2d->CreatePathGeometry(&stemPath);
    {
        ComPtr<ID2D1GeometrySink> sink;
        stemPath->Open(&sink);
        sink->BeginFigure(D2D1::Point2F(baseX, baseY), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddBezier(D2D1::BezierSegment(
            D2D1::Point2F(baseX, baseY - cs*0.15f*grow),
            D2D1::Point2F(baseX + sway, stemTopY + cs*0.10f),
            D2D1::Point2F(baseX + sway, stemTopY)));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
    }
    rt->DrawGeometry(stemPath.Get(), stem.Get(), cs*0.028f);

    // Leaves appear in the second half of the growth; scale up as they unfurl.
    const float leafT = Clamp01((progress - 0.45) / 0.55);
    if (leafT > 0.0f) {
        ComPtr<ID2D1SolidColorBrush> leaf;
        rt->CreateSolidColorBrush(D2D1::ColorF(0.42f, 0.80f, 0.40f, a), &leaf);
        const float lr = cs * 0.16f * EaseOutCubic(leafT);
        const float ly = stemTopY + cs * 0.04f;
        // Left leaf
        D2D1_ELLIPSE le = D2D1::Ellipse(D2D1::Point2F(baseX + sway - lr*0.7f, ly), lr, lr*0.55f);
        D2D1_ELLIPSE re = D2D1::Ellipse(D2D1::Point2F(baseX + sway + lr*0.7f, ly), lr, lr*0.55f);
        rt->FillEllipse(le, leaf.Get());
        rt->FillEllipse(re, leaf.Get());
        // A tiny highlight dot at the tip for life.
        ComPtr<ID2D1SolidColorBrush> tip;
        rt->CreateSolidColorBrush(D2D1::ColorF(0.85f, 0.95f, 0.6f, a), &tip);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(baseX + sway, stemTopY), cs*0.022f, cs*0.022f), tip.Get());
    }

    HRESULT end = rt->EndDraw();
    return FAILED(end) ? end : S_OK;
}

// Push a rendered WIC frame to the layered window with true per-pixel alpha.
void PresentFrame(IWICBitmap* bmp) {
    // Debug: TRAYMOTION_DUMP=<path> writes the first rendered frame to a PNG so
    // the vector render can be verified independently of DWM/screen capture.
    static int frameNo = 0;
    static bool dumped = false;
    if (!dumped && ++frameNo >= 30) {   // ~480ms in: fully opaque, sprout grown
        wchar_t path[MAX_PATH];
        if (GetEnvironmentVariableW(L"TRAYMOTION_DUMP", path, MAX_PATH) > 0) {
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapEncoder> enc;
            ComPtr<IWICBitmapFrameEncode> frame;
            if (SUCCEEDED(g_wic->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromFilename(path, GENERIC_WRITE)) &&
                SUCCEEDED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&frame, nullptr))) {
                frame->Initialize(nullptr);
                frame->WriteSource(bmp, nullptr);
                frame->Commit();
                enc->Commit();
            }
            dumped = true;
        }
    }
    const UINT S = (UINT)g_pxSize;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = (LONG)S;
    bi.bmiHeader.biHeight = -(LONG)S;       // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (dib && dibBits) {
        UINT stride = S * 4;
        bmp->CopyPixels(nullptr, stride, stride * S, (BYTE*)dibBits);

        HDC mem = CreateCompatibleDC(screen);
        HGDIOBJ old = SelectObject(mem, dib);
        POINT src = { 0, 0 };
        SIZE size = { (LONG)S, (LONG)S };
        POINT pos = g_anchorTopLeft;
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_nudgeWnd, screen, &pos, &size, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
        DeleteDC(mem);
    }
    if (dib) DeleteObject(dib);
    ReleaseDC(nullptr, screen);
}

// Map elapsed time to (progress, opacity, scale, settle-offset) and present.
void Tick() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double ms = (now.QuadPart - g_animStart.QuadPart) * 1000.0 / g_qpf.QuadPart;

    if (ms >= kOutEnd) {
        KillTimer(g_msgWnd, kAnimTimer);
        ShowWindow(g_nudgeWnd, SW_HIDE);
        return;
    }

    double opacity, scale, dy;
    double progress;                 // sprout growth, finished by end of "in"
    const double dir = (g_edge == Edge::Top) ? -1.0 : 1.0; // travel toward taskbar
    const double travel = g_pxSize * 0.09;

    if (g_reduceMotion) {
        // Snap in, hold, quick fade — no translation/scale.
        progress = 1.0; scale = 1.0; dy = 0.0;
        if (ms < kHoldEnd) opacity = 1.0;
        else opacity = 1.0 - (ms - kHoldEnd) / (kOutEnd - kHoldEnd);
    } else if (ms < kIn) {
        double t = ms / kIn;
        progress = t;
        opacity = EaseOutCubic(t);
        scale = 0.96 + 0.04 * EaseOutCubic(t);
        dy = dir * travel * (1.0 - EaseOutCubic(t));
    } else if (ms < kSettle) {
        double t = (ms - kIn) / (kSettle - kIn);
        progress = 1.0;
        opacity = 1.0;
        // barely-perceptible overshoot returning to rest
        scale = 1.0 + 0.012 * std::sin(t * 3.14159) ;
        dy = -dir * (g_pxSize * 0.01) * std::sin(t * 3.14159);
    } else if (ms < kHoldEnd) {
        double t = (ms - kSettle) / (kHoldEnd - kSettle);
        progress = 1.0; opacity = 1.0; scale = 1.0;
        dy = std::sin(t * 3.14159 * 2.0) * (g_pxSize * 0.004); // tiny breathing
    } else {
        double t = (ms - kHoldEnd) / (kOutEnd - kHoldEnd);
        progress = 1.0;
        opacity = 1.0 - EaseInOut(t);
        scale = 1.0;
        dy = dir * travel * 0.4 * EaseInOut(t);              // settle back toward tray
    }

    ComPtr<IWICBitmap> bmp;
    if (SUCCEEDED(RenderFrame(progress, opacity, scale, dy, bmp)))
        PresentFrame(bmp.Get());
}

void StartNudge() {
    if (!g_nudgeWnd) return;
    g_reduceMotion = SystemReduceMotion();
    ComputeAnchor();
    SetWindowPos(g_nudgeWnd, HWND_TOPMOST, g_anchorTopLeft.x, g_anchorTopLeft.y,
                 g_pxSize, g_pxSize, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    QueryPerformanceCounter(&g_animStart);
    Tick();
    SetTimer(g_msgWnd, kAnimTimer, 16, nullptr);  // ~60 FPS
}

LRESULT CALLBACK NudgeProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;   // input passes through
    return DefWindowProcW(h, m, w, l);
}

void ShowMenu() {
    POINT pt; GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuNudge, L"Nudge now");
    AppendMenuW(menu, MF_STRING | (g_ambient ? MF_CHECKED : 0), kMenuAmbient,
                L"Ambient nudges");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit");
    SetForegroundWindow(g_msgWnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_msgWnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK MsgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_TIMER:
        if (w == kAnimTimer) Tick();
        else if (w == kIdleTimer && g_ambient) StartNudge();
        return 0;
    case WM_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP) StartNudge();
        else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) ShowMenu();
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == kMenuNudge) StartNudge();
        else if (LOWORD(w) == kMenuAmbient) g_ambient = !g_ambient;
        else if (LOWORD(w) == kMenuQuit) DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, kAnimTimer); KillTimer(h, kIdleTimer);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    g_inst = hInst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    QueryPerformanceFrequency(&g_qpf);

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_d2d.GetAddressOf())))
        return 1;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&g_wic))))
        return 1;

    WNDCLASSW msgClass = {};
    msgClass.lpfnWndProc = MsgProc;
    msgClass.hInstance = hInst;
    msgClass.lpszClassName = L"TrayMotionNudgeMsg";
    RegisterClassW(&msgClass);
    g_msgWnd = CreateWindowExW(0, msgClass.lpszClassName, L"TrayMotion.Nudge", 0,
                               0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);

    WNDCLASSW nudgeClass = {};
    nudgeClass.lpfnWndProc = NudgeProc;
    nudgeClass.hInstance = hInst;
    nudgeClass.lpszClassName = L"TrayMotionNudgeWnd";
    RegisterClassW(&nudgeClass);
    DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
               WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    g_nudgeWnd = CreateWindowExW(ex, nudgeClass.lpszClassName, L"", WS_POPUP,
                                 0, 0, kNudgeDip, kNudgeDip, nullptr, nullptr, hInst, nullptr);

    // A simple static tray icon to own the anchor and host the menu.
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_msgWnd;
    g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = LoadIcon(nullptr, IDI_INFORMATION);
    wcsncpy_s(g_nid.szTip, L"TrayMotion — click for a nudge", _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);

    // Ambient: a calm nudge roughly every 45s (passive, never nagging).
    SetTimer(g_msgWnd, kIdleTimer, 45000, nullptr);
    StartNudge();   // greet once on launch

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}
