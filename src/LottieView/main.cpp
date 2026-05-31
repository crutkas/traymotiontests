// TrayMotion — LottieView: a simple native Lottie viewer (Win32 + ThorVG).
//
// Purpose: a drop-and-run window to actually *see* Lottie .json animations play,
// using ThorVG — the same runtime recommended in docs/report.md for driving a
// native tray/nudge surface. This doubles as the end-to-end ThorVG harness:
// ThorVG rasterizes each frame into a premultiplied-ARGB buffer, we composite it
// over a checkerboard (so transparency is visible) and blit it with GDI.
//
// Controls:  Left/Right (or Space) cycle files in the folder · O open · R reload
//            B toggle background (checker / white / dark) · Esc/Q quit
// Drag a .json onto the window to load it. A file or folder can be passed as arg.
//
// Build: see build.ps1 (links the vcpkg static thorvg-1.lib; TVG_STATIC required).

#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define TVG_STATIC               // we link thorvg statically; keep TVG_API empty
#include <windows.h>
#include <shellapi.h>
#include <commdlg.h>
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
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kInfoBar = 32;          // bottom status strip, device px
constexpr UINT kTimer = 1;

HINSTANCE g_inst = nullptr;
HWND      g_hwnd = nullptr;

// ThorVG state
tvg::SwCanvas*   g_canvas = nullptr;
tvg::Animation*  g_anim = nullptr;     // owns the loaded picture
std::vector<uint32_t> g_tvg;           // ThorVG render target (premultiplied ARGB)
std::vector<uint32_t> g_disp;          // composited, opaque, top-down BGRA for GDI
int g_cw = 0, g_ch = 0;                // canvas pixel size (client minus info bar)

// Playback
ULONGLONG g_startTick = 0;
float g_totalFrames = 0.0f;
float g_durationSec = 0.0f;
float g_curFrame = 0.0f;

// File list
std::vector<std::wstring> g_files;
int g_index = -1;
std::wstring g_loadError;

// Background mode
int g_bg = 0;                          // 0 checker, 1 white, 2 dark

std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

void UpdateTitle() {
    std::wstring name = (g_index >= 0 && g_index < (int)g_files.size())
        ? BaseName(g_files[g_index]) : L"(no file)";
    wchar_t buf[512];
    swprintf(buf, 512, L"LottieView — %s   [%d/%d]",
             name.c_str(), g_index + 1, (int)g_files.size());
    SetWindowTextW(g_hwnd, buf);
}

// Collect every *.json sitting next to (or inside) the given path.
void BuildFileList(const std::wstring& pathArg, std::wstring* selected) {
    g_files.clear();
    std::wstring folder = pathArg, pick;
    DWORD attr = GetFileAttributesW(pathArg.c_str());
    bool isDir = (attr != INVALID_FILE_ATTRIBUTES) && (attr & FILE_ATTRIBUTE_DIRECTORY);
    if (!isDir) {
        size_t s = pathArg.find_last_of(L"\\/");
        folder = (s == std::wstring::npos) ? L"." : pathArg.substr(0, s);
        pick = pathArg;
    }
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
    if (!pick.empty() && selected) *selected = pick;
}

void DestroyAnim() {
    if (g_anim) {
        if (g_canvas) g_canvas->remove();      // drop picture ref before delete
        delete g_anim;                         // frees the owned picture
        g_anim = nullptr;
    }
}

// Center + uniformly scale the loaded picture to fit the canvas with padding.
void FitPicture() {
    if (!g_anim || g_cw <= 0 || g_ch <= 0) return;
    tvg::Picture* pic = g_anim->picture();
    if (!pic) return;
    float fw = 0, fh = 0;
    pic->size(&fw, &fh);
    if (fw <= 0 || fh <= 0) return;
    float s = std::min((float)g_cw / fw, (float)g_ch / fh) * 0.9f;
    float rw = fw * s, rh = fh * s;
    pic->size(rw, rh);
    pic->translate((g_cw - rw) * 0.5f, (g_ch - rh) * 0.5f);
}

bool LoadFile(const std::wstring& path) {
    g_loadError.clear();
    DestroyAnim();

    tvg::Animation* anim = tvg::Animation::gen();
    tvg::Picture* pic = anim->picture();
    // ThorVG wants a UTF-8 path.
    int n = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(n > 0 ? n - 1 : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8.data(), n, nullptr, nullptr);

    if (pic->load(utf8.c_str()) != tvg::Result::Success) {
        delete anim;
        g_loadError = L"Failed to load (unsupported or invalid Lottie JSON)";
        return false;
    }
    g_anim = anim;
    g_totalFrames = g_anim->totalFrame();
    g_durationSec = g_anim->duration();
    if (g_durationSec <= 0.0f) g_durationSec = std::max(1.0f, g_totalFrames / 30.0f);
    g_startTick = GetTickCount64();
    if (g_canvas) g_canvas->add(pic);
    FitPicture();
    return true;
}

void LoadIndex(int i) {
    if (g_files.empty()) return;
    g_index = (i % (int)g_files.size() + (int)g_files.size()) % (int)g_files.size();
    LoadFile(g_files[g_index]);
    UpdateTitle();
}

// (Re)create the ThorVG software canvas + buffers for the current canvas size.
void ResizeCanvas(int cw, int ch) {
    g_cw = std::max(1, cw);
    g_ch = std::max(1, ch);
    g_tvg.assign((size_t)g_cw * g_ch, 0);
    g_disp.assign((size_t)g_cw * g_ch, 0xFF000000);
    if (!g_canvas) g_canvas = tvg::SwCanvas::gen();
    g_canvas->target(g_tvg.data(), g_cw, g_cw, g_ch, tvg::ColorSpace::ARGB8888);
    if (g_anim) {
        // re-add (target reset can drop the scene) and refit
        g_canvas->remove();
        g_canvas->add(g_anim->picture());
        FitPicture();
    }
}

inline uint32_t CheckerAt(int x, int y) {
    bool c = ((x >> 3) ^ (y >> 3)) & 1;
    return c ? 0xFFE8E8E8 : 0xFFCFCFCF;
}

// Composite ThorVG's premultiplied ARGB over the chosen background -> opaque BGRA.
void Composite() {
    for (int y = 0; y < g_ch; ++y) {
        for (int x = 0; x < g_cw; ++x) {
            size_t i = (size_t)y * g_cw + x;
            uint32_t s = g_tvg[i];                 // 0xAARRGGBB, premultiplied
            uint8_t a = (uint8_t)(s >> 24);
            uint8_t r = (uint8_t)(s >> 16);
            uint8_t g = (uint8_t)(s >> 8);
            uint8_t b = (uint8_t)(s);
            uint32_t bg = g_bg == 1 ? 0xFFFFFFFF : g_bg == 2 ? 0xFF1E1E1E : CheckerAt(x, y);
            uint8_t br = (uint8_t)(bg >> 16), bgc = (uint8_t)(bg >> 8), bb = (uint8_t)bg;
            uint8_t inv = (uint8_t)(255 - a);
            uint8_t or_ = (uint8_t)(r + br * inv / 255);
            uint8_t og = (uint8_t)(g + bgc * inv / 255);
            uint8_t ob = (uint8_t)(b + bb * inv / 255);
            g_disp[i] = 0xFF000000u | (or_ << 16) | (og << 8) | ob;
        }
    }
}

void RenderTick() {
    if (g_anim && g_canvas) {
        float prog = 0.0f;
        if (g_durationSec > 0.0f) {
            double el = (GetTickCount64() - g_startTick) / 1000.0;
            prog = (float)std::fmod(el, (double)g_durationSec) / g_durationSec;
        }
        float frame = prog * g_totalFrames;
        if (frame >= g_totalFrames) frame = g_totalFrames - 1;
        if (frame < 0) frame = 0;
        g_curFrame = frame;
        g_anim->frame(frame);
        g_canvas->update();
        g_canvas->draw(true);
        g_canvas->sync();
        Composite();
    } else {
        std::fill(g_disp.begin(), g_disp.end(), 0xFF202020u);
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void Blit(HDC dc, int clientW, int clientH) {
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = g_cw;
    bmi.bmiHeader.biHeight = -g_ch;        // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(dc, 0, 0, g_cw, g_ch, 0, 0, 0, g_ch,
                      g_disp.data(), &bmi, DIB_RGB_COLORS);

    // Info bar
    RECT bar{ 0, g_ch, clientW, clientH };
    HBRUSH bg = CreateSolidBrush(RGB(24, 24, 28));
    FillRect(dc, &bar, bg);
    DeleteObject(bg);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 235, 240));
    HFONT font = CreateFontW(-15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ old = SelectObject(dc, font);

    std::wstring name = (g_index >= 0 && g_index < (int)g_files.size())
        ? BaseName(g_files[g_index]) : L"(drop a .json here)";
    wchar_t left[300];
    if (!g_loadError.empty()) {
        SetTextColor(dc, RGB(255, 120, 120));
        swprintf(left, 300, L"%s — %s", name.c_str(), g_loadError.c_str());
    } else {
        swprintf(left, 300, L"%s    frame %.0f / %.0f", name.c_str(),
                 g_curFrame, g_totalFrames);
    }
    RECT lr{ 12, g_ch, clientW - 12, clientH };
    DrawTextW(dc, left, -1, &lr, DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);

    SetTextColor(dc, RGB(150, 150, 158));
    const wchar_t* help = L"← →  switch · O open · B bg · R reload · Esc quit";
    RECT rr{ clientW / 2, g_ch, clientW - 12, clientH };
    DrawTextW(dc, help, -1, &rr, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    SelectObject(dc, old);
    DeleteObject(font);
}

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
    frame->SetSize(g_cw, g_ch);
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    frame->WritePixels(g_ch, g_cw * 4, (UINT)g_disp.size() * 4, (BYTE*)g_disp.data());
    frame->Commit();
    enc->Commit();
}

void OpenDialog() {
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Lottie JSON\0*.json\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"Open Lottie .json";
    if (GetOpenFileNameW(&ofn)) {
        std::wstring sel;
        BuildFileList(file, &sel);
        int idx = 0;
        for (int i = 0; i < (int)g_files.size(); ++i)
            if (_wcsicmp(g_files[i].c_str(), file) == 0) { idx = i; break; }
        LoadIndex(idx);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_SIZE: {
        int cw = LOWORD(lp), ch = HIWORD(lp) - kInfoBar;
        ResizeCanvas(cw, std::max(1, ch));
        RenderTick();
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimer) RenderTick();
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);
        Blit(dc, rc.right, rc.bottom);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;                              // we paint every pixel
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        wchar_t path[MAX_PATH];
        if (DragQueryFileW(drop, 0, path, MAX_PATH)) {
            std::wstring sel;
            BuildFileList(path, &sel);
            int idx = 0;
            for (int i = 0; i < (int)g_files.size(); ++i)
                if (_wcsicmp(g_files[i].c_str(), path) == 0) { idx = i; break; }
            LoadIndex(idx);
        }
        DragFinish(drop);
        return 0;
    }
    case WM_KEYDOWN:
        switch (wp) {
        case VK_RIGHT: case VK_SPACE: case VK_DOWN: LoadIndex(g_index + 1); break;
        case VK_LEFT:  case VK_UP:                  LoadIndex(g_index - 1); break;
        case 'O': OpenDialog(); break;
        case 'R': if (g_index >= 0) LoadIndex(g_index); break;
        case 'B': g_bg = (g_bg + 1) % 3; RenderTick(); break;
        case VK_ESCAPE: case 'Q': DestroyWindow(hwnd); break;
        }
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kTimer);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

std::wstring DefaultAssetsDir() {
    // Resolve <repo>\assets\lottie relative to the exe (…\src\LottieView\out\).
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    for (int i = 0; i < 4; ++i) {            // exe -> out -> LottieView -> src -> repo
        size_t s = p.find_last_of(L"\\/");
        if (s != std::wstring::npos) p = p.substr(0, s);
    }
    return p + L"\\assets\\lottie";
}

} // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR cmdLine, int show) {
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    tvg::Initializer::init(0);

    // Pick a starting path: arg, else the bundled assets/lottie folder.
    std::wstring start;
    if (cmdLine && *cmdLine) {
        start = cmdLine;
        if (start.size() >= 2 && start.front() == L'"' && start.back() == L'"')
            start = start.substr(1, start.size() - 2);
    } else {
        start = DefaultAssetsDir();
    }
    std::wstring sel;
    BuildFileList(start, &sel);
    if (!sel.empty()) {
        for (int i = 0; i < (int)g_files.size(); ++i)
            if (_wcsicmp(g_files[i].c_str(), sel.c_str()) == 0) { g_index = i; break; }
    }
    if (g_index < 0 && !g_files.empty()) g_index = 0;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"TrayMotionLottieView";
    wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(WS_EX_ACCEPTFILES, wc.lpszClassName, L"LottieView",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             520, 560 + kInfoBar, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;

    RECT rc; GetClientRect(g_hwnd, &rc);
    ResizeCanvas(rc.right, std::max(1, (int)rc.bottom - kInfoBar));
    if (g_index >= 0) LoadIndex(g_index);
    UpdateTitle();

    ShowWindow(g_hwnd, show);
    SetTimer(g_hwnd, kTimer, 16, nullptr);     // ~60 FPS

    // One-shot render dump for headless verification.
    bool dumped = false;
    int ticks = 0;

    MSG m;
    bool running = true;
    while (running) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) { running = false; break; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (!running) break;
        if (!dumped && ++ticks > 20) { RenderTick(); DumpHook(); dumped = true; }
        Sleep(5);
    }

    DestroyAnim();
    delete g_canvas;
    tvg::Initializer::term();
    CoUninitialize();
    return 0;
}
