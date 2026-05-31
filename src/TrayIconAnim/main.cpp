// TrayMotion — POC 1: Animated system-tray icon (native C++ / Win32, zero deps)
//
// Demonstrates the ONLY real way to animate a notification-area icon: build a
// small set of HICON frames once, cache them, and cycle them by calling
// Shell_NotifyIcon(NIM_MODIFY) on a timer at a calm ~10-11 FPS.
//
// Design: a passive "breathing" ring — a soft pulse that gently expands and
// contracts, with a slowly rotating accent. No engagement loop; honors the
// system "reduce motion" setting by falling back to a single static frame.
//
// Frames are generated procedurally into 32-bit ARGB buffers, so there are no
// image assets and no third-party runtime — drop-and-run. The FrameSource is
// deliberately a clean seam: swap GenerateProceduralFrame() for a Lottie ->
// RGBA renderer (e.g. ThorVG) and the rest of the pipeline is unchanged.

#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include <shellapi.h>
#include <cmath>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace {

constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT kTrayId = 1;
constexpr UINT kTimerId = 1;
constexpr UINT kFrameCount = 24;     // one calm breathing loop
constexpr UINT kFrameIntervalMs = 90; // ~11 FPS — safe, flicker-free
constexpr int  kIconSize = 32;       // render at 32px; Windows down-scales as needed

constexpr UINT kMenuToggle = 100;
constexpr UINT kMenuQuit = 101;

NOTIFYICONDATAW g_nid = {};
std::vector<HICON> g_frames;          // cached, one HICON per animation frame
HICON g_staticIcon = nullptr;         // shown when motion is reduced / paused
UINT  g_frame = 0;
bool  g_animating = true;
bool  g_reduceMotion = false;

// --- Procedural frame source ------------------------------------------------
// Writes a straight-alpha ARGB pixel (0xAARRGGBB) for frame `f` of `kFrameCount`.
// This is the seam to replace with a real vector/Lottie rasterizer.
inline DWORD Argb(int a, int r, int g, int b) {
    return (DWORD(a) << 24) | (DWORD(r) << 16) | (DWORD(g) << 8) | DWORD(b);
}

void GenerateProceduralFrame(UINT f, DWORD* px, int size) {
    const double t = (double)f / kFrameCount;          // 0..1 around the loop
    const double cx = (size - 1) / 2.0;
    const double cy = (size - 1) / 2.0;

    // Calm breathing: ring radius eases in and out via a cosine (no harsh edges).
    const double breathe = 0.5 - 0.5 * std::cos(t * 2.0 * 3.14159265358979);
    const double ringR = size * 0.26 + size * 0.10 * breathe;
    const double ringW = size * 0.085;                 // stroke half-width
    // A single accent dot orbiting slowly for a gentle sense of life.
    const double ang = t * 2.0 * 3.14159265358979;
    const double ax = cx + std::cos(ang) * ringR;
    const double ay = cy + std::sin(ang) * ringR;
    const double dotR = size * 0.10;

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const double dx = x - cx, dy = y - cy;
            const double dist = std::sqrt(dx * dx + dy * dy);

            // Soft ring: alpha peaks on the stroke centerline, feathers out.
            double ring = 1.0 - std::min(1.0, std::fabs(dist - ringR) / ringW);
            ring = std::max(0.0, ring);
            // Brighten the ring slightly as it expands (the "inhale").
            int rr = 80 + (int)(60 * breathe);
            int gg = 170 + (int)(50 * breathe);
            int bb = 235;
            double aRing = ring * 0.85;

            // Accent dot with a soft edge.
            const double ddx = x - ax, ddy = y - ay;
            const double ddist = std::sqrt(ddx * ddx + ddy * ddy);
            double dot = 1.0 - std::min(1.0, ddist / dotR);
            dot = std::max(0.0, dot);
            double aDot = dot;

            // Composite dot over ring (dot is brighter/whiter).
            double a = aRing + aDot * (1.0 - aRing);
            int R = (int)((rr * aRing * (1 - aDot) + 245 * aDot) / std::max(1e-6, a));
            int G = (int)((gg * aRing * (1 - aDot) + 250 * aDot) / std::max(1e-6, a));
            int B = (int)((bb * aRing * (1 - aDot) + 255 * aDot) / std::max(1e-6, a));

            int A = (int)(std::min(1.0, a) * 255.0 + 0.5);
            px[y * size + x] = Argb(A, std::min(255, R), std::min(255, G), std::min(255, B));
        }
    }
}

// Turn one ARGB buffer into an alpha-blended HICON via CreateIconIndirect.
HICON MakeIconFromArgb(const DWORD* argb, int size) {
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = size;
    bi.bV5Height = -size;            // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    HDC hdc = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(hdc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!color || !bits) { if (color) DeleteObject(color); return nullptr; }
    memcpy(bits, argb, (size_t)size * size * 4);

    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr); // empty mask; alpha drives blend
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

void BuildFrames() {
    std::vector<DWORD> buf((size_t)kIconSize * kIconSize);
    for (UINT f = 0; f < kFrameCount; ++f) {
        GenerateProceduralFrame(f, buf.data(), kIconSize);
        g_frames.push_back(MakeIconFromArgb(buf.data(), kIconSize));
    }
    // Static icon = the mid-breath frame, used when motion is reduced/paused.
    GenerateProceduralFrame(kFrameCount / 2, buf.data(), kIconSize);
    g_staticIcon = MakeIconFromArgb(buf.data(), kIconSize);
}

void DestroyFrames() {
    for (HICON h : g_frames) if (h) DestroyIcon(h);
    g_frames.clear();
    if (g_staticIcon) { DestroyIcon(g_staticIcon); g_staticIcon = nullptr; }
}

bool SystemReduceMotion() {
    BOOL animationsOn = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animationsOn, 0);
    return animationsOn == FALSE;
}

void SetTrayIcon(HICON icon, const wchar_t* tip) {
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.hIcon = icon;
    wcsncpy_s(g_nid.szTip, tip, _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

void ApplyMotionState(HWND hwnd) {
    if (g_reduceMotion || !g_animating) {
        KillTimer(hwnd, kTimerId);
        SetTrayIcon(g_staticIcon,
            g_reduceMotion ? L"TrayMotion (motion reduced)" : L"TrayMotion (paused)");
    } else {
        SetTrayIcon(g_frames[g_frame], L"TrayMotion");
        SetTimer(hwnd, kTimerId, kFrameIntervalMs, nullptr);
    }
}

void ShowMenu(HWND hwnd) {
    POINT pt; GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    UINT flags = MF_STRING | (g_reduceMotion ? MF_GRAYED : 0);
    AppendMenuW(menu, flags, kMenuToggle,
        g_animating ? L"Pause animation" : L"Resume animation");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit");
    // Required so the menu dismisses correctly for tray windows.
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == kTimerId && g_animating && !g_reduceMotion) {
            g_frame = (g_frame + 1) % kFrameCount;
            SetTrayIcon(g_frames[g_frame], L"TrayMotion");
        }
        return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU)
            ShowMenu(hwnd);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == kMenuToggle) { g_animating = !g_animating; ApplyMotionState(hwnd); }
        else if (LOWORD(wp) == kMenuQuit) DestroyWindow(hwnd);
        return 0;
    case WM_SETTINGCHANGE: {
        bool was = g_reduceMotion;
        g_reduceMotion = SystemReduceMotion();
        if (was != g_reduceMotion) ApplyMotionState(hwnd);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, kTimerId);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        DestroyFrames();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"TrayMotionIconWnd";
    RegisterClassW(&wc);

    // Message-only-ish hidden window to receive tray callbacks and timers.
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"TrayMotion", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);
    if (!hwnd) return 1;

    g_reduceMotion = SystemReduceMotion();
    BuildFrames();

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = (g_reduceMotion || !g_animating) ? g_staticIcon : g_frames[0];
    wcsncpy_s(g_nid.szTip, L"TrayMotion", _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);

    ApplyMotionState(hwnd);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
