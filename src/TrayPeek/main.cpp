// TrayMotion — POC 3: "TrayPeek" (native C++ / Win32 + Direct2D, drop-and-run)
//
// A playful, PowerToys-flavored character that pops up from *behind* the taskbar
// and peeks over its top edge near the notification area. It rises with a bouncy
// overshoot, glances left and right (pupils track), blinks, holds, then ducks
// back down. Click-through, topmost, non-activating, per-pixel alpha.
//
// The "peeking over the edge" illusion comes from anchoring the window's BOTTOM
// edge exactly to the taskbar's TOP line: the character is drawn from a pivot at
// the window bottom, so everything below that line is clipped away — only the
// head/eyes that clear the bar are visible, as if the body is hidden behind it.
//
// Rendering matches POC 2: Direct2D draws into a premultiplied-BGRA WIC bitmap,
// presented to a WS_EX_LAYERED window via UpdateLayeredWindow(ULW_ALPHA).
// Honors "reduce motion" by snapping to a brief static peek.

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
constexpr UINT kIdleTimer = 2;
constexpr int  kCharWDip = 120;   // window width (logical)
constexpr int  kCharHDip = 78;    // peek height above the taskbar (logical)
constexpr UINT kMenuPeek = 100;
constexpr UINT kMenuAmbient = 101;
constexpr UINT kMenuQuit = 102;

enum class Edge { Bottom, Top, Left, Right };

// --- Choreography (ms) ------------------------------------------------------
constexpr double kRise    = 480.0;   // pop up with overshoot
constexpr double kLookL   = 920.0;   // glance left
constexpr double kLookR   = 1420.0;  // glance right
constexpr double kBlink   = 1900.0;  // recenter + blink
constexpr double kHoldEnd = 2350.0;  // brief hold
constexpr double kDuckEnd = 2820.0;  // duck back down

HINSTANCE g_inst = nullptr;
HWND g_msgWnd = nullptr;
HWND g_peekWnd = nullptr;
NOTIFYICONDATAW g_nid = {};
bool g_ambient = true;
bool g_reduceMotion = false;

ComPtr<ID2D1Factory> g_d2d;
ComPtr<IWICImagingFactory> g_wic;

LARGE_INTEGER g_qpf = {};
LARGE_INTEGER g_animStart = {};
int g_w = kCharWDip, g_h = kCharHDip;     // device pixels
Edge g_edge = Edge::Bottom;
POINT g_winTopLeft = {};

double Clamp01(double v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
double EaseOutCubic(double t) { t = Clamp01(t); double u = 1 - t; return 1 - u*u*u; }
double EaseInCubic(double t) { t = Clamp01(t); return t*t*t; }
// Playful overshoot for the pop-up.
double EaseOutBack(double t) {
    t = Clamp01(t);
    const double c1 = 1.70158, c3 = c1 + 1.0;
    double u = t - 1.0;
    return 1.0 + c3 * u*u*u + c1 * u*u;
}

bool SystemReduceMotion() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on == FALSE;
}

// Anchor the window so its bottom edge meets the taskbar's top edge, near the
// tray. For non-bottom taskbars we still peek from the taskbar's inner edge.
void ComputeAnchor() {
    UINT dpi = GetDpiForWindow(g_msgWnd ? g_msgWnd : GetDesktopWindow());
    if (dpi == 0) dpi = 96;
    g_w = MulDiv(kCharWDip, (int)dpi, 96);
    g_h = MulDiv(kCharHDip, (int)dpi, 96);

    RECT icon = {}; bool haveIcon = false;
    NOTIFYICONIDENTIFIER id = { sizeof(id) };
    id.hWnd = g_msgWnd; id.uID = kTrayId;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&id, &icon)) && (icon.right - icon.left) > 0)
        haveIcon = true;

    APPBARDATA abd = { sizeof(abd) };
    g_edge = Edge::Bottom;
    RECT tb = {};
    if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
        tb = abd.rc;
        switch (abd.uEdge) {
            case ABE_TOP: g_edge = Edge::Top; break;
            case ABE_LEFT: g_edge = Edge::Left; break;
            case ABE_RIGHT: g_edge = Edge::Right; break;
            default: g_edge = Edge::Bottom; break;
        }
    }

    // Horizontal center near the tray (a touch left of the icon so we don't
    // cover the clock), else the taskbar's right region.
    int cx = haveIcon ? ((icon.left + icon.right) / 2 - g_w / 4)
                      : (tb.right - g_w);
    int x = cx - g_w / 2;
    int y = 0;
    switch (g_edge) {
        case Edge::Bottom: y = tb.top - g_h; break;          // bottom edge on taskbar top
        case Edge::Top:    y = tb.bottom; break;
        case Edge::Left:   x = tb.right; y = (haveIcon ? (icon.top+icon.bottom)/2 : (tb.top+tb.bottom)/2) - g_h/2; break;
        case Edge::Right:  x = tb.left - g_w; y = (haveIcon ? (icon.top+icon.bottom)/2 : (tb.top+tb.bottom)/2) - g_h/2; break;
    }

    HMONITOR mon = MonitorFromRect(&tb, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof(mi) };
    if (GetMonitorInfoW(mon, &mi)) {
        x = std::max((int)mi.rcMonitor.left, std::min(x, (int)mi.rcMonitor.right - g_w));
    }
    g_winTopLeft = { x, y };
}

// Draw one frame. `peek` 0..1 = how far the head has risen; `pupil` -1..1 =
// gaze direction; `blink` 0..1 = eyelid close (1 = shut). `opacity` for fades.
HRESULT RenderFrame(double peek, double pupil, double blink, double opacity,
                    ComPtr<IWICBitmap>& outBmp) {
    const UINT W = (UINT)g_w, H = (UINT)g_h;
    HRESULT hr = g_wic->CreateBitmap(W, H, GUID_WICPixelFormat32bppPBGRA,
                                     WICBitmapCacheOnLoad, &outBmp);
    if (FAILED(hr)) return hr;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1RenderTarget> rt;
    hr = g_d2d->CreateWicBitmapRenderTarget(outBmp.Get(), props, &rt);
    if (FAILED(hr)) return hr;

    const float a = (float)Clamp01(opacity);
    const float w = (float)g_w, h = (float)g_h;

    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0.0f));

    // Vertical offset: peek=1 -> head fully up; peek=0 -> pushed below bottom.
    const float dy = (1.0f - (float)peek) * (h * 1.15f);

    // Pivot near window bottom; head sits above it so the body is clipped off.
    const float cx = w * 0.5f;
    const float headCy = h * 0.62f + dy;
    const float headR  = w * 0.30f;

    // --- Little hands gripping the taskbar edge (sells the "peeking" gag) ---
    ComPtr<ID2D1SolidColorBrush> body;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.31f, 0.42f, 0.93f, a), &body); // friendly indigo
    {
        const float handY = h - h * 0.02f + dy * 0.65f;
        const float handR = w * 0.075f;
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - headR * 0.95f, handY), handR, handR * 0.8f), body.Get());
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + headR * 0.95f, handY), handR, handR * 0.8f), body.Get());
    }

    // --- Head ---------------------------------------------------------------
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, headCy), headR, headR), body.Get());

    // A little antenna with a glowing tip — playful PowerToys-y spark.
    ComPtr<ID2D1SolidColorBrush> stalk;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.31f, 0.42f, 0.93f, a), &stalk);
    rt->DrawLine(D2D1::Point2F(cx, headCy - headR),
                 D2D1::Point2F(cx, headCy - headR * 1.55f), stalk.Get(), w * 0.018f);
    ComPtr<ID2D1SolidColorBrush> spark;
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.85f, 0.30f, a), &spark);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, headCy - headR * 1.62f), w*0.035f, w*0.035f), spark.Get());

    // --- Eyes ---------------------------------------------------------------
    const float eyeDX = headR * 0.46f;
    const float eyeCy = headCy - headR * 0.10f;
    const float eyeRx = headR * 0.30f;
    const float eyeRy = headR * 0.38f;
    ComPtr<ID2D1SolidColorBrush> white;
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, a), &white);
    ComPtr<ID2D1SolidColorBrush> pup;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.10f, 0.22f, a), &pup);

    const float lid = (float)Clamp01(blink);            // 1 = fully shut
    const float openRy = eyeRy * (1.0f - 0.85f * lid);  // squish vertically to blink
    const float pdx = (float)pupil * eyeRx * 0.5f;

    for (int s = -1; s <= 1; s += 2) {
        float ex = cx + s * eyeDX;
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ex, eyeCy), eyeRx, openRy), white.Get());
        if (lid < 0.6f) {  // hide pupils mid-blink
            rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ex + pdx, eyeCy + openRy*0.12f),
                            eyeRx * 0.5f, eyeRx * 0.5f), pup.Get());
        }
    }

    // Rosy cheeks for charm.
    ComPtr<ID2D1SolidColorBrush> cheek;
    rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 0.45f, 0.55f, 0.55f * a), &cheek);
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - headR*0.62f, headCy + headR*0.34f), headR*0.18f, headR*0.12f), cheek.Get());
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + headR*0.62f, headCy + headR*0.34f), headR*0.18f, headR*0.12f), cheek.Get());

    // A small smile.
    ComPtr<ID2D1PathGeometry> smile;
    g_d2d->CreatePathGeometry(&smile);
    {
        ComPtr<ID2D1GeometrySink> sink;
        smile->Open(&sink);
        float my = headCy + headR * 0.30f;
        sink->BeginFigure(D2D1::Point2F(cx - headR*0.22f, my), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(
            D2D1::Point2F(cx, my + headR*0.22f), D2D1::Point2F(cx + headR*0.22f, my)));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
    }
    rt->DrawGeometry(smile.Get(), pup.Get(), w * 0.014f);

    HRESULT end = rt->EndDraw();
    return FAILED(end) ? end : S_OK;
}

void PresentFrame(IWICBitmap* bmp) {
    static int frameNo = 0;
    static bool dumped = false;
    if (!dumped && ++frameNo >= 24) {
        wchar_t path[MAX_PATH];
        if (GetEnvironmentVariableW(L"TRAYMOTION_DUMP", path, MAX_PATH) > 0) {
            ComPtr<IWICStream> st; ComPtr<IWICBitmapEncoder> enc; ComPtr<IWICBitmapFrameEncode> fr;
            if (SUCCEEDED(g_wic->CreateStream(&st)) &&
                SUCCEEDED(st->InitializeFromFilename(path, GENERIC_WRITE)) &&
                SUCCEEDED(g_wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
                SUCCEEDED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)) &&
                SUCCEEDED(enc->CreateNewFrame(&fr, nullptr))) {
                fr->Initialize(nullptr); fr->WriteSource(bmp, nullptr); fr->Commit(); enc->Commit();
            }
            dumped = true;
        }
    }

    const UINT W = (UINT)g_w, H = (UINT)g_h;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = (LONG)W;
    bi.bmiHeader.biHeight = -(LONG)H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        UINT stride = W * 4;
        bmp->CopyPixels(nullptr, stride, stride * H, (BYTE*)bits);
        HDC mem = CreateCompatibleDC(screen);
        HGDIOBJ old = SelectObject(mem, dib);
        POINT src = { 0, 0 };
        SIZE size = { (LONG)W, (LONG)H };
        POINT pos = g_winTopLeft;
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_peekWnd, screen, &pos, &size, mem, &src, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
        DeleteDC(mem);
    }
    if (dib) DeleteObject(dib);
    ReleaseDC(nullptr, screen);
}

void Tick() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double ms = (now.QuadPart - g_animStart.QuadPart) * 1000.0 / g_qpf.QuadPart;

    if (ms >= kDuckEnd) {
        KillTimer(g_msgWnd, kAnimTimer);
        ShowWindow(g_peekWnd, SW_HIDE);
        return;
    }

    double peek, pupil = 0.0, blink = 0.0, opacity = 1.0;

    if (g_reduceMotion) {
        peek = 1.0; pupil = 0.0; blink = 0.0;
        if (ms > kHoldEnd) opacity = 1.0 - (ms - kHoldEnd) / (kDuckEnd - kHoldEnd);
    } else if (ms < kRise) {
        peek = EaseOutBack(ms / kRise);
    } else if (ms < kLookL) {
        peek = 1.0;
        pupil = -EaseOutCubic((ms - kRise) / (kLookL - kRise));   // look left
    } else if (ms < kLookR) {
        peek = 1.0;
        double t = (ms - kLookL) / (kLookR - kLookL);
        pupil = -1.0 + 2.0 * EaseOutCubic(t);                     // sweep to right
    } else if (ms < kBlink) {
        peek = 1.0;
        double t = (ms - kLookR) / (kBlink - kLookR);
        pupil = 1.0 - EaseOutCubic(t);                            // back to center
        // a quick blink in the middle of this phase
        double bt = (t - 0.4) / 0.3;
        if (bt > 0 && bt < 1) blink = std::sin(bt * 3.14159);
    } else if (ms < kHoldEnd) {
        peek = 1.0; pupil = 0.0;
    } else {
        double t = (ms - kHoldEnd) / (kDuckEnd - kHoldEnd);
        peek = 1.0 - EaseInCubic(t);                              // duck down
        pupil = 0.0;
    }

    ComPtr<IWICBitmap> bmp;
    if (SUCCEEDED(RenderFrame(peek, pupil, blink, opacity, bmp)))
        PresentFrame(bmp.Get());
}

void StartPeek() {
    if (!g_peekWnd) return;
    g_reduceMotion = SystemReduceMotion();
    ComputeAnchor();
    SetWindowPos(g_peekWnd, HWND_TOPMOST, g_winTopLeft.x, g_winTopLeft.y,
                 g_w, g_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    QueryPerformanceCounter(&g_animStart);
    Tick();
    SetTimer(g_msgWnd, kAnimTimer, 16, nullptr);   // ~60 FPS
}

LRESULT CALLBACK PeekProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
}

void ShowMenu() {
    POINT pt; GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuPeek, L"Peek now");
    AppendMenuW(menu, MF_STRING | (g_ambient ? MF_CHECKED : 0), kMenuAmbient, L"Ambient peeks");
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
        else if (w == kIdleTimer && g_ambient) StartPeek();
        return 0;
    case WM_TRAY:
        if (LOWORD(l) == WM_LBUTTONUP) StartPeek();
        else if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) ShowMenu();
        return 0;
    case WM_COMMAND:
        if (LOWORD(w) == kMenuPeek) StartPeek();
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

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, g_d2d.GetAddressOf()))) return 1;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&g_wic)))) return 1;

    WNDCLASSW mc = {};
    mc.lpfnWndProc = MsgProc; mc.hInstance = hInst; mc.lpszClassName = L"TrayPeekMsg";
    RegisterClassW(&mc);
    g_msgWnd = CreateWindowExW(0, mc.lpszClassName, L"TrayMotion.Peek", 0,
                               0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);

    WNDCLASSW pc = {};
    pc.lpfnWndProc = PeekProc; pc.hInstance = hInst; pc.lpszClassName = L"TrayPeekWnd";
    RegisterClassW(&pc);
    DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
               WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    g_peekWnd = CreateWindowExW(ex, pc.lpszClassName, L"", WS_POPUP,
                                0, 0, kCharWDip, kCharHDip, nullptr, nullptr, hInst, nullptr);

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_msgWnd; g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wcsncpy_s(g_nid.szTip, L"TrayPeek — click to peek", _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);

    SetTimer(g_msgWnd, kIdleTimer, 30000, nullptr);  // ambient peek ~every 30 s
    StartPeek();                                     // peek once on launch

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    CoUninitialize();
    return 0;
}
