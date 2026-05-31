// TrayMotion — POC 4: TrayLottiePeek (native C++ / Win32 + ThorVG, drop-and-run).
//
// Marries the "peek over the taskbar" idea (POC 3) with a real Lottie runtime
// (ThorVG). A Lottie animation — confetti by default — is rasterized by ThorVG
// into a premultiplied-ARGB buffer, then a layered, click-through, topmost window
// presents it **sliced at the taskbar's top edge**: the animation peeks up so its
// TOP half is visible above the taskbar while its BOTTOM half stays below the fold
// (occluded by the real taskbar). It slides up, plays, and ducks back down.
//
// Why this shape: per docs/report.md, ThorVG hands us a CPU ARGB buffer directly,
// which is exactly what UpdateLayeredWindow(ULW_ALPHA) wants (premultiplied BGRA).
// No DirectComposition swap-chain bookkeeping needed for a short-lived popup.
//
// Anchoring: we own a tray icon, so Shell_NotifyIconGetRect gives the icon rect for
// horizontal placement; SHAppBarMessage(ABM_GETTASKBARPOS) gives the taskbar edge
// (the "fold"). Bottom and top taskbars are supported; click-through + reduce-motion.
//
// Controls (right-click the tray icon): Peek now · Next animation · Ambient peeks · Quit
// Left-click the icon to peek. Pass a .json path as an argument to override the default.

#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define TVG_STATIC
#include <windows.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <thorvg.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT WM_TRAY = WM_APP + 1;
constexpr UINT kTrayId = 1;
constexpr UINT kAnimTimer = 1;
constexpr UINT kIdleTimer = 2;
constexpr int  kPeekDip = 184;          // logical square size of the Lottie canvas
constexpr double kFold = 0.5;           // fraction of the canvas that sits at the fold
constexpr UINT kMenuPeek = 100;
constexpr UINT kMenuNext = 101;
constexpr UINT kMenuAmbient = 102;
constexpr UINT kMenuQuit = 103;

// Peek choreography (ms): slide up, hold (Lottie loops), duck back down.
constexpr double kRise = 360.0;
constexpr double kHoldEnd = 2700.0;
constexpr double kDuckEnd = 3060.0;

enum class Edge { Bottom, Top, Left, Right };

HINSTANCE g_inst = nullptr;
HWND g_msgWnd = nullptr;                 // hidden owner of tray icon + timers
HWND g_peekWnd = nullptr;                // the layered popup
NOTIFYICONDATAW g_nid = {};
bool g_ambient = true;
bool g_reduceMotion = false;

// ThorVG
tvg::SwCanvas*  g_canvas = nullptr;
tvg::Animation* g_anim = nullptr;
std::vector<uint32_t> g_tvg;             // W*H premultiplied ARGB render target
int g_pxSize = kPeekDip;                 // device-pixel canvas size (square)
float g_totalFrames = 0.0f;
float g_durationSec = 0.0f;

// Files
std::vector<std::wstring> g_files;
int g_index = -1;

// Anchor
Edge g_edge = Edge::Bottom;
int  g_foldY = 0;                        // screen Y of the taskbar fold line
int  g_anchorX = 0;                      // screen X of the window's left edge

LARGE_INTEGER g_qpf = {};
LARGE_INTEGER g_peekStart = {};
LARGE_INTEGER g_animStart = {};

double Clamp01(double v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
double EaseOutBack(double t) {
    t = Clamp01(t);
    const double c1 = 1.70158, c3 = c1 + 1.0;
    double u = t - 1.0;
    return 1.0 + c3 * u * u * u + c1 * u * u;
}
double EaseInCubic(double t) { t = Clamp01(t); return t * t * t; }

bool SystemReduceMotion() {
    BOOL on = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0);
    return on == FALSE;
}

std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

std::wstring DefaultAssetsDir() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    for (int i = 0; i < 4; ++i) {        // exe -> out -> TrayLottiePeek -> src -> repo
        size_t s = p.find_last_of(L"\\/");
        if (s != std::wstring::npos) p = p.substr(0, s);
    }
    return p + L"\\assets\\lottie";
}

void BuildFileList(const std::wstring& pathArg, std::wstring* pick) {
    g_files.clear();
    std::wstring folder = pathArg, sel;
    DWORD attr = GetFileAttributesW(pathArg.c_str());
    bool isDir = (attr != INVALID_FILE_ATTRIBUTES) && (attr & FILE_ATTRIBUTE_DIRECTORY);
    if (!isDir) {
        size_t s = pathArg.find_last_of(L"\\/");
        folder = (s == std::wstring::npos) ? L"." : pathArg.substr(0, s);
        sel = pathArg;
    }
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"\\*.json").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                g_files.push_back(folder + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(g_files.begin(), g_files.end());
    if (pick) *pick = sel;
}

void DestroyAnim() {
    if (g_anim) {
        if (g_canvas) g_canvas->remove();
        delete g_anim;
        g_anim = nullptr;
    }
}

void FitPicture() {
    if (!g_anim) return;
    tvg::Picture* pic = g_anim->picture();
    if (!pic) return;
    float fw = 0, fh = 0;
    pic->size(&fw, &fh);
    if (fw <= 0 || fh <= 0) return;
    float s = std::min((float)g_pxSize / fw, (float)g_pxSize / fh);
    float rw = fw * s, rh = fh * s;
    pic->size(rw, rh);
    pic->translate((g_pxSize - rw) * 0.5f, (g_pxSize - rh) * 0.5f);
}

bool LoadFile(const std::wstring& path) {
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
    g_durationSec = g_anim->duration();
    if (g_durationSec <= 0.0f) g_durationSec = std::max(1.0f, g_totalFrames / 30.0f);
    if (g_canvas) g_canvas->add(pic);
    FitPicture();
    return true;
}

// Prefer confetti.json on first load; otherwise the first file in the folder.
void LoadInitial(const std::wstring& startPath) {
    std::wstring pick;
    BuildFileList(startPath, &pick);
    if (g_files.empty()) return;
    if (!pick.empty()) {
        for (int i = 0; i < (int)g_files.size(); ++i)
            if (_wcsicmp(g_files[i].c_str(), pick.c_str()) == 0) { g_index = i; break; }
    }
    if (g_index < 0)
        for (int i = 0; i < (int)g_files.size(); ++i)
            if (_wcsicmp(BaseName(g_files[i]).c_str(), L"confetti.json") == 0) { g_index = i; break; }
    if (g_index < 0) g_index = 0;
    LoadFile(g_files[g_index]);
}

void EnsureCanvas() {
    g_tvg.assign((size_t)g_pxSize * g_pxSize, 0);
    if (!g_canvas) g_canvas = tvg::SwCanvas::gen();
    g_canvas->target(g_tvg.data(), g_pxSize, g_pxSize, g_pxSize, tvg::ColorSpace::ARGB8888);
    if (g_anim) {
        g_canvas->remove();
        g_canvas->add(g_anim->picture());
        FitPicture();
    }
}

// Find the taskbar fold line + horizontal anchor near our tray icon.
void ComputeAnchor() {
    UINT dpi = GetDpiForWindow(g_msgWnd ? g_msgWnd : GetDesktopWindow());
    if (dpi == 0) dpi = 96;
    int newSize = MulDiv(kPeekDip, (int)dpi, 96);
    if (newSize != g_pxSize) { g_pxSize = newSize; EnsureCanvas(); }

    RECT icon = {};
    bool haveIcon = false;
    NOTIFYICONIDENTIFIER id = { sizeof(id) };
    id.hWnd = g_msgWnd;
    id.uID = kTrayId;
    if (SUCCEEDED(Shell_NotifyIconGetRect(&id, &icon)) && (icon.right - icon.left) > 0)
        haveIcon = true;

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

    POINT c;
    if (haveIcon) { c.x = (icon.left + icon.right) / 2; c.y = (icon.top + icon.bottom) / 2; }
    else { c.x = abd.rc.right - 40; c.y = (abd.rc.top + abd.rc.bottom) / 2; }

    // Vertical fold = the taskbar edge nearest the content; left/right taskbars
    // fall back to a bottom-style peek above the icon.
    if (g_edge == Edge::Top) g_foldY = abd.rc.bottom;
    else if (g_edge == Edge::Bottom) g_foldY = abd.rc.top;
    else g_foldY = (haveIcon ? icon.top : abd.rc.top);   // left/right -> peek upward

    int x = c.x - g_pxSize / 2;
    HMONITOR mon = MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    if (GetMonitorInfoW(mon, &mi)) {
        const int m = MulDiv(8, (int)dpi, 96);
        x = std::max((int)mi.rcMonitor.left + m,
                     std::min(x, (int)mi.rcMonitor.right - g_pxSize - m));
    }
    g_anchorX = x;
}

// Render the current Lottie frame (looping) into g_tvg.
void RenderLottie() {
    if (!g_anim || !g_canvas) return;
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double sec = (now.QuadPart - g_animStart.QuadPart) / (double)g_qpf.QuadPart;
    float prog = g_durationSec > 0 ? (float)std::fmod(sec, (double)g_durationSec) / g_durationSec : 0.0f;
    float frame = prog * g_totalFrames;
    if (frame >= g_totalFrames) frame = g_totalFrames - 1;
    if (frame < 0) frame = 0;
    g_anim->frame(frame);
    g_canvas->update();
    g_canvas->draw(true);
    g_canvas->sync();
}

// Present the visible slice as a layered window, clipped at the fold.
// `peek` in [0,1] drives how far the animation has emerged from behind the fold.
void Present(double peek) {
    const int H = g_pxSize, W = g_pxSize;
    const int foldRow = (int)(H * kFold);
    const bool down = (g_edge == Edge::Top);   // top taskbar -> emerge downward

    int visibleH, srcTop, winTop;
    if (down) {
        int span = H - foldRow;                // lower half emerges below the fold
        visibleH = (int)(span * peek);
        srcTop = foldRow;
        winTop = g_foldY;
    } else {
        visibleH = (int)(foldRow * peek);      // upper half emerges above the fold
        srcTop = foldRow - visibleH;
        winTop = g_foldY - visibleH;
    }
    if (visibleH <= 0) { ShowWindow(g_peekWnd, SW_HIDE); return; }

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -visibleH;         // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib && bits) {
        // Copy the visible rows [srcTop, srcTop+visibleH) of the ThorVG buffer.
        for (int row = 0; row < visibleH; ++row) {
            const uint32_t* src = g_tvg.data() + (size_t)(srcTop + row) * W;
            memcpy((uint8_t*)bits + (size_t)row * W * 4, src, (size_t)W * 4);
        }
        HDC mem = CreateCompatibleDC(screen);
        HGDIOBJ old = SelectObject(mem, dib);
        POINT srcPt = { 0, 0 };
        SIZE size = { W, visibleH };
        POINT pos = { g_anchorX, winTop };
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_peekWnd, screen, &pos, &size, mem, &srcPt, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
        DeleteDC(mem);
    }
    if (dib) DeleteObject(dib);
    ReleaseDC(nullptr, screen);
}

void MaybeDump(double ms) {
    static bool dumped = false;
    if (dumped || ms < 1000.0) return;     // wait for the burst, fully risen
    wchar_t path[MAX_PATH];
    if (GetEnvironmentVariableW(L"TRAYMOTION_DUMP", path, MAX_PATH) == 0) return;
    // Dump the full top-half slice (peek == 1) so the fold split is obvious.
    const int H = g_pxSize, W = g_pxSize;
    const int foldRow = (int)(H * kFold);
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
    frame->SetSize(W, foldRow);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
    frame->SetPixelFormat(&fmt);
    frame->WritePixels(foldRow, W * 4, (UINT)foldRow * W * 4, (BYTE*)g_tvg.data());
    frame->Commit();
    enc->Commit();
    dumped = true;
}

void Tick() {
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    double ms = (now.QuadPart - g_peekStart.QuadPart) * 1000.0 / g_qpf.QuadPart;

    if (ms >= kDuckEnd) {
        KillTimer(g_msgWnd, kAnimTimer);
        ShowWindow(g_peekWnd, SW_HIDE);
        return;
    }

    RenderLottie();
    MaybeDump(ms);

    double peek;
    if (g_reduceMotion) {
        peek = (ms < kHoldEnd) ? 1.0 : 1.0 - Clamp01((ms - kHoldEnd) / (kDuckEnd - kHoldEnd));
    } else if (ms < kRise) {
        peek = EaseOutBack(ms / kRise);
    } else if (ms < kHoldEnd) {
        peek = 1.0;
    } else {
        peek = 1.0 - EaseInCubic((ms - kHoldEnd) / (kDuckEnd - kHoldEnd));
    }
    Present(Clamp01(peek));
}

void StartPeek() {
    if (!g_peekWnd || !g_anim) return;
    g_reduceMotion = SystemReduceMotion();
    ComputeAnchor();
    QueryPerformanceCounter(&g_peekStart);
    QueryPerformanceCounter(&g_animStart);
    ShowWindow(g_peekWnd, SW_SHOWNOACTIVATE);
    SetWindowPos(g_peekWnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    Tick();
    SetTimer(g_msgWnd, kAnimTimer, 16, nullptr);
}

void NextAnimation() {
    if (g_files.empty()) return;
    g_index = (g_index + 1) % (int)g_files.size();
    LoadFile(g_files[g_index]);
    StartPeek();
}

LRESULT CALLBACK PeekProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCHITTEST) return HTTRANSPARENT;
    return DefWindowProcW(h, m, w, l);
}

void ShowMenu() {
    POINT pt; GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kMenuPeek, L"Peek now");
    std::wstring next = L"Next animation";
    if (g_index >= 0 && g_index < (int)g_files.size())
        next += L"  (" + BaseName(g_files[g_index]) + L")";
    AppendMenuW(menu, MF_STRING, kMenuNext, next.c_str());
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
        switch (LOWORD(w)) {
        case kMenuPeek: StartPeek(); break;
        case kMenuNext: NextAnimation(); break;
        case kMenuAmbient: g_ambient = !g_ambient; break;
        case kMenuQuit: DestroyWindow(h); break;
        }
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        KillTimer(h, kIdleTimer);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmdLine, int show) {
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    QueryPerformanceFrequency(&g_qpf);
    tvg::Initializer::init(0);

    std::wstring start;
    if (cmdLine && *cmdLine) {
        start = cmdLine;
        if (start.size() >= 2 && start.front() == L'"' && start.back() == L'"')
            start = start.substr(1, start.size() - 2);
    } else {
        start = DefaultAssetsDir();
    }

    EnsureCanvas();
    LoadInitial(start);

    WNDCLASSEXW mc = { sizeof(mc) };
    mc.lpfnWndProc = MsgProc;
    mc.hInstance = inst;
    mc.lpszClassName = L"TrayMotionLottiePeekMsg";
    RegisterClassExW(&mc);
    g_msgWnd = CreateWindowExW(0, mc.lpszClassName, L"", 0, 0, 0, 0, 0,
                               HWND_MESSAGE, nullptr, inst, nullptr);

    WNDCLASSEXW pc = { sizeof(pc) };
    pc.lpfnWndProc = PeekProc;
    pc.hInstance = inst;
    pc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    pc.lpszClassName = L"TrayMotionLottiePeekWnd";
    RegisterClassExW(&pc);
    g_peekWnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        pc.lpszClassName, L"", WS_POPUP, 0, 0, g_pxSize, g_pxSize,
        nullptr, nullptr, inst, nullptr);

    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_msgWnd;
    g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"TrayLottiePeek — left-click to peek");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    SetTimer(g_msgWnd, kIdleTimer, 30000, nullptr);   // ambient peek every 30s
    StartPeek();                                       // peek once on launch

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyAnim();
    delete g_canvas;
    tvg::Initializer::term();
    CoUninitialize();
    (void)show;
    return 0;
}
