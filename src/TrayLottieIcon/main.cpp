// TrayMotion — TrayLottieIcon: a Lottie-driven *state-transition* tray icon.
//
// The idea (PowerToys-shaped): the notification-area icon is NOT animated
// constantly. It rests on a static "base" icon, and when an application *state
// change* happens (a scan finished, an update is ready, a module toggled on),
// it plays a short Lottie ONCE as the transition / flourish, then settles back
// to the base. People do exactly this all the time — a brief, meaningful nudge.
//
// Windows has no "play a Lottie in the tray" API: the shell only takes a static
// HICON. So we render Lottie frames with ThorVG into a small ARGB buffer,
// composite them over the base, turn each frame into an HICON, and swap it via
// Shell_NotifyIcon(NIM_MODIFY) for the ~1-2 s the transition lasts. The render
// half is shared, unchanged, with LottieView and TrayLottiePeek; the only extra
// piece here is the ARGB -> HICON adapter (MakeIconFromArgb) reused from POC 1.
//
// Featured/default animation = confetti.json (the "carnival" burst — like a
// task-complete celebration). Right-click to trigger, cycle animations, toggle
// the ambient demo, or quit. Honors the system "reduce motion" setting.
//
// Build: see build.ps1 (links the vcpkg static thorvg-1.lib; TVG_STATIC required).

#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define TVG_STATIC                 // we link thorvg statically; keep TVG_API empty
#include <windows.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <thorvg.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT WM_TRAY        = WM_APP + 1;
constexpr UINT kTrayId        = 1;
constexpr UINT kAnimTimer     = 1;     // steps Lottie frames *only during a burst*
constexpr UINT kAmbientTimer  = 2;     // fires demo state-changes periodically
constexpr int  kIconSize      = 32;    // render at 32px; Windows down-scales as needed
constexpr UINT kAnimIntervalMs= 33;    // ~30 FPS — only runs for the brief transition
constexpr UINT kAmbientMs     = 7000;  // demo: simulate a state-change every 7 s
constexpr float kBurstMinSec  = 0.7f;  // clamp the transition length to a calm window
constexpr float kBurstMaxSec  = 2.4f;

constexpr UINT kMenuTrigger = 100;
constexpr UINT kMenuNext    = 101;
constexpr UINT kMenuAmbient = 102;
constexpr UINT kMenuQuit    = 103;

NOTIFYICONDATAW g_nid = {};

// ThorVG
tvg::SwCanvas*  g_canvas = nullptr;
tvg::Animation* g_anim   = nullptr;          // owns the loaded picture
std::vector<uint32_t> g_tvg;                 // ThorVG target (premultiplied ARGB)
std::vector<uint32_t> g_base;                // persistent base icon (straight ARGB)
std::vector<uint32_t> g_compose;             // base + lottie (straight ARGB) -> HICON

// Icons (HICON lifetime is manual)
HICON g_baseIcon = nullptr;                  // resting state, always valid
HICON g_dynIcon  = nullptr;                  // current burst frame (destroyed on swap)

// Playback / state machine
bool  g_playing    = false;
ULONGLONG g_playStart = 0;
float g_totalFrames = 0.0f;
float g_burstSec    = 1.2f;
bool  g_reduceMotion = false;
bool  g_ambient    = true;                   // demo auto-triggers; off in "real" apps
bool  g_dumpedOnce = false;

// Animation files
std::vector<std::wstring> g_files;
int g_index = -1;

std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

// --- ARGB helpers -----------------------------------------------------------
inline uint32_t Argb(int a, int r, int g, int b) {
    return (uint32_t(a) << 24) | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}

// The persistent "app icon": a soft PowerToys-blue rounded dot so the tray is
// always showing something intentional between events. Straight-alpha ARGB.
void BuildBase() {
    g_base.assign((size_t)kIconSize * kIconSize, 0);
    const double cx = (kIconSize - 1) / 2.0, cy = (kIconSize - 1) / 2.0;
    const double R  = kIconSize * 0.40;           // disc radius
    const double edge = 1.6;                       // antialias band
    for (int y = 0; y < kIconSize; ++y) {
        for (int x = 0; x < kIconSize; ++x) {
            double d = std::sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
            double cov = std::clamp((R - d) / edge + 0.5, 0.0, 1.0);
            if (cov <= 0.0) continue;
            // subtle vertical sheen so the dot reads as a glossy badge
            double t = (double)y / kIconSize;
            int r = (int)(38 + 18 * (1 - t));
            int g = (int)(126 + 34 * (1 - t));
            int b = (int)(232 + 16 * (1 - t));
            g_base[(size_t)y * kIconSize + x] =
                Argb((int)(cov * 255 + 0.5), std::min(255, r), std::min(255, g), std::min(255, b));
        }
    }
}

// Turn one straight-alpha ARGB buffer into an alpha-blended HICON. (From POC 1.)
HICON MakeIconFromArgb(const uint32_t* argb, int size) {
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = size;
    bi.bV5Height = -size;                          // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask   = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask  = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    HDC hdc = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(hdc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!color || !bits) { if (color) DeleteObject(color); return nullptr; }
    memcpy(bits, argb, (size_t)size * size * 4);

    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);   // empty; alpha drives blend
    ICONINFO ii = {};
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask  = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// --- ThorVG plumbing --------------------------------------------------------
void DestroyAnim() {
    if (g_anim) {
        if (g_canvas) g_canvas->remove();
        delete g_anim;
        g_anim = nullptr;
    }
}

// Center + uniformly scale the picture to fill the icon square.
void FitPicture() {
    if (!g_anim) return;
    tvg::Picture* pic = g_anim->picture();
    if (!pic) return;
    float fw = 0, fh = 0;
    pic->size(&fw, &fh);
    if (fw <= 0 || fh <= 0) return;
    float s = std::min((float)kIconSize / fw, (float)kIconSize / fh);  // fill, no padding
    float rw = fw * s, rh = fh * s;
    pic->size(rw, rh);
    pic->translate((kIconSize - rw) * 0.5f, (kIconSize - rh) * 0.5f);
}

bool LoadLottie(const std::wstring& path) {
    DestroyAnim();
    tvg::Animation* anim = tvg::Animation::gen();
    tvg::Picture* pic = anim->picture();
    int n = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(n > 0 ? n - 1 : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8.data(), n, nullptr, nullptr);
    if (pic->load(utf8.c_str()) != tvg::Result::Success) {
        delete anim;
        return false;
    }
    g_anim = anim;
    g_totalFrames = g_anim->totalFrame();
    float dur = g_anim->duration();
    if (dur <= 0.0f) dur = std::max(0.8f, g_totalFrames / 30.0f);
    g_burstSec = std::clamp(dur, kBurstMinSec, kBurstMaxSec);
    if (g_canvas) g_canvas->add(pic);
    FitPicture();
    return true;
}

// Composite ThorVG's premultiplied ARGB (g_tvg) over the straight-alpha base
// (g_base) into straight-alpha g_compose, ready for MakeIconFromArgb.
void Compose() {
    for (size_t i = 0; i < g_compose.size(); ++i) {
        uint32_t s = g_tvg[i];                         // premultiplied 0xAARRGGBB
        int sa = (int)(s >> 24);
        int sr = (int)((s >> 16) & 0xFF);              // already * sa/255
        int sg = (int)((s >> 8) & 0xFF);
        int sb = (int)(s & 0xFF);

        uint32_t d = g_base[i];                         // straight 0xAARRGGBB
        int da = (int)(d >> 24);
        int dr = (int)((d >> 16) & 0xFF);
        int dg = (int)((d >> 8) & 0xFF);
        int db = (int)(d & 0xFF);
        // premultiply the base so we can do source-over in premultiplied space
        int dpr = dr * da / 255, dpg = dg * da / 255, dpb = db * da / 255;

        int inv = 255 - sa;
        int oa = sa + da * inv / 255;
        int opr = sr + dpr * inv / 255;
        int opg = sg + dpg * inv / 255;
        int opb = sb + dpb * inv / 255;
        // un-premultiply back to straight alpha for the icon DIB
        int orr = oa ? std::min(255, opr * 255 / oa) : 0;
        int ogg = oa ? std::min(255, opg * 255 / oa) : 0;
        int obb = oa ? std::min(255, opb * 255 / oa) : 0;
        g_compose[i] = Argb(oa, orr, ogg, obb);
    }
}

// Render Lottie frame `f` over the base and return a fresh HICON.
HICON RenderFrameIcon(float f) {
    if (!g_anim || !g_canvas) return nullptr;
    if (f < 0) f = 0;
    if (f >= g_totalFrames) f = g_totalFrames - 1;
    g_anim->frame(f);
    g_canvas->update();
    g_canvas->draw(true);
    g_canvas->sync();
    Compose();
    return MakeIconFromArgb(g_compose.data(), kIconSize);
}

bool SystemReduceMotion() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on == FALSE;
}

void SetTray(HICON icon, const wchar_t* tip) {
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.hIcon = icon;
    wcsncpy_s(g_nid.szTip, tip, _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}

std::wstring CurrentName() {
    return (g_index >= 0 && g_index < (int)g_files.size())
        ? BaseName(g_files[g_index]) : L"(none)";
}

void RestToBase() {
    if (g_dynIcon) { DestroyIcon(g_dynIcon); g_dynIcon = nullptr; }
    std::wstring tip = L"TrayLottieIcon — " + CurrentName();
    SetTray(g_baseIcon, tip.c_str());
}

// One-shot, headless verification: dump the composed icon (straight BGRA) to PNG.
void DumpHook() {
    wchar_t path[MAX_PATH];
    if (GetEnvironmentVariableW(L"TRAYMOTION_DUMP", path, MAX_PATH) == 0) return;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic)))) return;
    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return;
    if (FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE))) return;
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return;
    enc->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> frame;
    enc->CreateNewFrame(&frame, nullptr);
    frame->Initialize(nullptr);
    frame->SetSize(kIconSize, kIconSize);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    frame->WritePixels(kIconSize, kIconSize * 4, (UINT)g_compose.size() * 4, (BYTE*)g_compose.data());
    frame->Commit();
    enc->Commit();
}

// DEBUG: render N frames across the animation into one wide PNG strip, so the
// whole transition can be judged at icon scale. Gated behind TRAYMOTION_MONTAGE.
void MontageHook() {
    wchar_t path[MAX_PATH];
    if (GetEnvironmentVariableW(L"TRAYMOTION_MONTAGE", path, MAX_PATH) == 0) return;
    if (!g_anim) return;
    const int N = 12, S = kIconSize;
    const int W = N * S, H = S;
    std::vector<uint32_t> strip((size_t)W * H, 0);
    for (int k = 0; k < N; ++k) {
        float f = (g_totalFrames - 1) * (float)k / (N - 1);
        g_anim->frame(f); g_canvas->update(); g_canvas->draw(true); g_canvas->sync();
        Compose();
        for (int y = 0; y < S; ++y)
            for (int x = 0; x < S; ++x)
                strip[(size_t)y * W + k * S + x] = g_compose[(size_t)y * S + x];
    }
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic)))) return;
    ComPtr<IWICStream> stream; if (FAILED(wic->CreateStream(&stream))) return;
    if (FAILED(stream->InitializeFromFilename(path, GENERIC_WRITE))) return;
    ComPtr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc))) return;
    enc->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> frame; enc->CreateNewFrame(&frame, nullptr);
    frame->Initialize(nullptr); frame->SetSize(W, H);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA; frame->SetPixelFormat(&fmt);
    frame->WritePixels(H, W * 4, (UINT)strip.size() * 4, (BYTE*)strip.data());
    frame->Commit(); enc->Commit();
}

// Begin a state-change transition: play the Lottie once, then settle to base.
void StartBurst(HWND hwnd) {
    if (!g_anim) return;
    if (g_reduceMotion) { RestToBase(); return; }   // calm: no motion, just the state
    g_playing = true;
    g_playStart = GetTickCount64();
    SetTimer(hwnd, kAnimTimer, kAnimIntervalMs, nullptr);
}

void LoadIndex(HWND hwnd, int i, bool preview) {
    if (g_files.empty()) return;
    g_index = (i % (int)g_files.size() + (int)g_files.size()) % (int)g_files.size();
    LoadLottie(g_files[g_index]);
    RestToBase();
    if (preview) StartBurst(hwnd);                  // show the new one immediately
}

void ShowMenu(HWND hwnd) {
    POINT pt; GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuTrigger, L"Trigger state change");
    std::wstring next = L"Next animation  (" + CurrentName() + L")";
    AppendMenuW(menu, MF_STRING, kMenuNext, next.c_str());
    AppendMenuW(menu, MF_STRING | (g_ambient ? MF_CHECKED : 0), kMenuAmbient,
                L"Ambient demo (auto-fire)");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuQuit, L"Quit");
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == kAnimTimer && g_playing) {
            double el = (GetTickCount64() - g_playStart) / 1000.0;
            float prog = (float)(el / g_burstSec);
            if (prog >= 1.0f) {                      // transition done -> settle
                g_playing = false;
                KillTimer(hwnd, kAnimTimer);
                RestToBase();
            } else {
                HICON icon = RenderFrameIcon(prog * g_totalFrames);
                if (icon) {
                    std::wstring tip = L"TrayLottieIcon — " + CurrentName();
                    SetTray(icon, tip.c_str());
                    if (g_dynIcon) DestroyIcon(g_dynIcon);
                    g_dynIcon = icon;
                }
            }
        } else if (wp == kAmbientTimer) {
            if (g_ambient && !g_playing) StartBurst(hwnd);
        }
        return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP)
            StartBurst(hwnd);                        // left-click = simulate an event
        else if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU)
            ShowMenu(hwnd);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case kMenuTrigger: StartBurst(hwnd); break;
        case kMenuNext:    LoadIndex(hwnd, g_index + 1, true); break;
        case kMenuAmbient: g_ambient = !g_ambient; break;
        case kMenuQuit:    DestroyWindow(hwnd); break;
        }
        return 0;
    case WM_SETTINGCHANGE: {
        bool was = g_reduceMotion;
        g_reduceMotion = SystemReduceMotion();
        if (was != g_reduceMotion && g_reduceMotion && g_playing) {
            g_playing = false; KillTimer(hwnd, kAnimTimer); RestToBase();
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, kAnimTimer);
        KillTimer(hwnd, kAmbientTimer);
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        if (g_dynIcon) DestroyIcon(g_dynIcon);
        if (g_baseIcon) DestroyIcon(g_baseIcon);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// Resolve <repo>\assets\lottie relative to the exe (…\src\TrayLottieIcon\out\).
std::wstring DefaultAssetsDir() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    for (int i = 0; i < 4; ++i) {                    // exe -> out -> proj -> src -> repo
        size_t s = p.find_last_of(L"\\/");
        if (s != std::wstring::npos) p = p.substr(0, s);
    }
    return p + L"\\assets\\lottie";
}

void BuildFileList(const std::wstring& folder, const wchar_t* preferred, int* startIdx) {
    g_files.clear();
    std::wstring glob = folder + L"\\*.json";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(glob.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                g_files.push_back(folder + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(g_files.begin(), g_files.end());
    *startIdx = g_files.empty() ? -1 : 0;
    if (preferred) {
        for (int i = 0; i < (int)g_files.size(); ++i)
            if (_wcsicmp(BaseName(g_files[i]).c_str(), preferred) == 0) { *startIdx = i; break; }
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR cmdLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    tvg::Initializer::init(0);

    // Render target + buffers for the icon-sized canvas.
    g_tvg.assign((size_t)kIconSize * kIconSize, 0);
    g_compose.assign((size_t)kIconSize * kIconSize, 0);
    g_canvas = tvg::SwCanvas::gen();
    g_canvas->target(g_tvg.data(), kIconSize, kIconSize, kIconSize, tvg::ColorSpace::ARGB8888);

    BuildBase();
    g_baseIcon = MakeIconFromArgb(g_base.data(), kIconSize);

    // Pick the animation folder: arg (file or folder) else bundled assets/lottie.
    std::wstring folder = DefaultAssetsDir();
    const wchar_t* preferred = L"confetti.json";     // the "carnival" default
    static std::wstring pick;
    if (cmdLine && *cmdLine) {
        std::wstring a = cmdLine;
        if (a.size() >= 2 && a.front() == L'"' && a.back() == L'"') a = a.substr(1, a.size() - 2);
        DWORD attr = GetFileAttributesW(a.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            folder = a; preferred = nullptr;
        } else {
            size_t s = a.find_last_of(L"\\/");
            folder = (s == std::wstring::npos) ? L"." : a.substr(0, s);
            pick = BaseName(a);
            preferred = pick.c_str();
        }
    }
    int startIdx = -1;
    BuildFileList(folder, preferred, &startIdx);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"TrayLottieIconWnd";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"TrayLottieIcon", 0,
                                0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);
    if (!hwnd) return 1;

    g_reduceMotion = SystemReduceMotion();
    if (startIdx >= 0) { g_index = startIdx; LoadLottie(g_files[g_index]); }

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_baseIcon;
    std::wstring tip = L"TrayLottieIcon — " + CurrentName();
    wcsncpy_s(g_nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);

    SetTimer(hwnd, kAmbientTimer, kAmbientMs, nullptr);
    StartBurst(hwnd);                                // greet with the carnival on launch

    MontageHook();                                   // DEBUG strip (no-op unless env set)

    // Headless dump: render a mid-burst composed icon to PNG, once.
    bool wantDump = GetEnvironmentVariableW(L"TRAYMOTION_DUMP", nullptr, 0) > 0;
    ULONGLONG t0 = GetTickCount64();

    MSG m;
    bool running = true;
    while (running) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!running) break;
        if (wantDump && !g_dumpedOnce && g_anim &&
            (GetTickCount64() - t0) > (ULONGLONG)(g_burstSec * 500)) {   // ~mid-burst
            RenderFrameIcon(g_totalFrames * 0.5f);   // refresh g_compose at midpoint
            DumpHook();
            g_dumpedOnce = true;
        }
        Sleep(5);
    }

    DestroyAnim();
    delete g_canvas;
    tvg::Initializer::term();
    CoUninitialize();
    return 0;
}
