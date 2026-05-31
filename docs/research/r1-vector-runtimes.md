# R1: Lottie / vector-animation runtimes for TrayMotion

TrayMotion has two very different animation targets:

1. **Tiny tray icon**: 16x16 / 20x20 / 24x24 px, ultimately an `HICON` passed to `Shell_NotifyIcon(NIM_MODIFY)`.
2. **Larger nudge surface**: roughly 100-300 px near the tray, where an alpha-blended Win32/DirectComposition window can show far more detail.

The key distinction: a runtime that is good at drawing vectors into a window is not automatically good at producing dozens of tiny `HICON`s per second.

## Sources and caveats

Binary size numbers below are **order-of-magnitude estimates**. They depend heavily on static vs dynamic linking, CRT choice, debug symbols, LTO, optional image/text/font/GPU features, and whether dependencies are already present in the app. Exact numbers should be measured from a TrayMotion release build.

Licenses and APIs were checked against upstream source where possible: Samsung rlottie [`COPYING`](https://github.com/Samsung/rlottie/blob/master/COPYING) and [`README.md`](https://github.com/Samsung/rlottie/blob/master/README.md), ThorVG [`LICENSE`](https://github.com/thorvg/thorvg/blob/master/LICENSE), [`README.md`](https://github.com/thorvg/thorvg/blob/master/README.md), [`meson_options.txt`](https://github.com/thorvg/thorvg/blob/master/meson_options.txt), and [`inc/thorvg.h`](https://github.com/thorvg/thorvg/blob/master/inc/thorvg.h), Skia [`LICENSE`](https://github.com/google/skia/blob/main/LICENSE), Skottie [`Skottie.h`](https://github.com/google/skia/blob/main/modules/skottie/include/Skottie.h) and [`BUILD.gn`](https://github.com/google/skia/blob/main/modules/skottie/BUILD.gn), Rive runtime [`LICENSE`](https://github.com/rive-app/rive-runtime/blob/main/LICENSE), [`README.md`](https://github.com/rive-app/rive-runtime/blob/main/README.md), and [`renderer.hpp`](https://github.com/rive-app/rive-runtime/blob/main/include/rive/renderer.hpp), CommunityToolkit Lottie-Windows [`README.md`](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/README.md) and [`LICENSE.md`](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/LICENSE.md), vcpkg ports for [rlottie](https://github.com/microsoft/vcpkg/blob/master/ports/rlottie/vcpkg.json), [ThorVG](https://github.com/microsoft/vcpkg/blob/master/ports/thorvg/vcpkg.json), and [Skia](https://github.com/microsoft/vcpkg/blob/master/ports/skia/vcpkg.json), and Win32 docs for [`Shell_NotifyIcon`](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicona), [`CreateIconIndirect`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-createiconindirect), [`UpdateLayeredWindow`](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-updatelayeredwindow), and [DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal).

## Runtime notes

### rlottie (Samsung)

- **Format / API / language**: Native C++14 library for Bodymovin/Lottie JSON. Public API loads from file/data and exposes `frameRate()`, `totalFrame()`, `duration()`, and frame rendering via `rlottie::Surface` plus `animation->renderSync(frameNo, surface)` or async `render()`; the upstream README shows rendering into a caller-provided surface buffer [README](https://github.com/Samsung/rlottie/blob/master/README.md#quick-start).
- **License**: Upstream `COPYING` currently says rlottie “basically comes with MIT license” and lists bundled component licenses: MIT/Skia code, FreeType FTL, pixman, stb, and rapidjson [COPYING](https://github.com/Samsung/rlottie/blob/master/COPYING). Some secondary summaries claim LGPL; I could not verify LGPL in the current Samsung repo. **Action**: verify the exact package/fork TrayMotion would vendor. If a package is LGPL, prefer dynamic linking or avoid it.
- **Binary size / dependencies**: Usually small-to-medium for native Lottie: roughly sub-MB to low-MB for a release DLL/static lib, but must measure. Core bundles/uses vector code and rapidjson-like parsing; vcpkg declares a `rapidjson` dependency and CMake helper dependencies [vcpkg rlottie](https://github.com/microsoft/vcpkg/blob/master/ports/rlottie/vcpkg.json).
- **Windows build**: CMake and Meson upstream; README documents `cmake ..` and `-DBUILD_SHARED_LIBS=OFF` for static build [README](https://github.com/Samsung/rlottie/blob/master/README.md#cmake-build). vcpkg has an `rlottie` port with a 2024-08-26 version-date [vcpkg rlottie](https://github.com/microsoft/vcpkg/blob/master/ports/rlottie/vcpkg.json).
- **Render-to-bitmap**: Direct fit for TrayMotion: allocate `uint32_t buffer[w*h]`, wrap as `rlottie::Surface(buffer, width, height, stride)`, call `renderSync(frameNo, surface)`; examples render all frames into a GIF by looping frames and a surface [example](https://github.com/Samsung/rlottie/blob/master/example/lottie2gif.cpp).
- **GPU vs CPU**: CPU rasterizer.
- **Maintenance / activity**: Mature but not the most active modern Lottie implementation; vcpkg freshness suggests it is still packageable. Check open issues/commit cadence before betting on new Lottie feature support.
- **Tiny tray icon verdict**: Technically good because it returns a CPU buffer directly. Still likely overkill for 16 px; pre-render frames and cache `HICON`s rather than live-rendering every tick.
- **Nudge surface verdict**: Good if the animation is simple and Lottie feature coverage is sufficient. CPU raster at 100-300 px is probably fine at modest FPS, but complex masks/effects may cost CPU.

### ThorVG

- **Format / API / language**: C/C++ vector engine supporting SVG and Lottie loaders. The README describes vector images “including formats like SVG and Lottie” [README](https://github.com/thorvg/thorvg/blob/master/README.md). `meson_options.txt` enables loaders such as `svg`, `png`, `jpg`, `lottie`, `ttf`, `otf`, and `webp`, with default `svg`, `lottie`, `ttf` [meson_options](https://github.com/thorvg/thorvg/blob/master/meson_options.txt). Animation APIs include `tvg::Animation::gen()`, `animation->picture()`, and `animation->frame(...)` in tests/source [testAnimation](https://github.com/thorvg/thorvg/blob/master/test/testAnimation.cpp), [tvgAnimation.cpp](https://github.com/thorvg/thorvg/blob/master/src/renderer/tvgAnimation.cpp).
- **License**: MIT [LICENSE](https://github.com/thorvg/thorvg/blob/master/LICENSE).
- **Binary size / dependencies**: Designed to be tiny; upstream README displays a binary size badge of `>150kb` [README](https://github.com/thorvg/thorvg/blob/master/README.md). Real Windows builds with Lottie loader, image/font loaders, and static CRT will be larger, but it is still the smallest serious native option here. vcpkg port depends only on Meson tooling by default [vcpkg ThorVG](https://github.com/microsoft/vcpkg/blob/master/ports/thorvg/vcpkg.json).
- **Windows build**: Meson upstream; vcpkg has `thorvg` version 1.0.5, MIT, `supports: !uwp`, with a `tools` feature [vcpkg ThorVG](https://github.com/microsoft/vcpkg/blob/master/ports/thorvg/vcpkg.json). CMake integration can consume the vcpkg package even though the upstream build is Meson.
- **Render-to-bitmap**: Very direct. Create `tvg::SwCanvas`, call `canvas->target(buffer, stride, width, height, tvg::ColorSpace::ARGB8888)`; the README shows a `uint32_t buffer[WIDTH * HEIGHT]` and `SwCanvas::target(...)` [README](https://github.com/thorvg/thorvg/blob/master/README.md). Header documents ARGB/ABGR premultiplied and straight-alpha formats [thorvg.h](https://github.com/thorvg/thorvg/blob/master/inc/thorvg.h).
- **GPU vs CPU**: Software canvas is the straightforward bitmap path. ThorVG also has GL/WG-related backends in tree/tests, but for `HICON` generation the software ARGB target is the relevant path.
- **Maintenance / activity**: Active project; README references Linux Foundation health badges, current versioning, and broad loader/backend support [README](https://github.com/thorvg/thorvg/blob/master/README.md). vcpkg current version is 1.0.5.
- **Tiny tray icon verdict**: Best native Lottie candidate if TrayMotion ships a runtime. Small, MIT, direct ARGB buffer. Pre-render `HICON`s at startup.
- **Nudge surface verdict**: Also a strong fit. Render software ARGB into a layered window or upload/copy into a DirectComposition surface. Prefer this over rlottie if license simplicity and small footprint matter most.

### Skottie (Skia module)

- **Format / API / language**: C++ Skia module for Lottie JSON. `skottie::Animation::Make...` / `Animation::Builder().makeFromFile(...)`, `seekFrame(...)` or `seekFrameTime(...)`, then `render(SkCanvas*, dst, flags)` [Skottie.h](https://github.com/google/skia/blob/main/modules/skottie/include/Skottie.h).
- **License**: BSD-3-Clause via Skia [LICENSE](https://github.com/google/skia/blob/main/LICENSE).
- **Binary size / dependencies**: Heavy relative to TrayMotion needs. vcpkg `skia` depends on abseil, expat, zlib, GN tooling, optional/default image/text/font/GPU libraries, and defaults to png/jpeg/webp/harfbuzz/icu/gl on many platforms [vcpkg Skia](https://github.com/microsoft/vcpkg/blob/master/ports/skia/vcpkg.json). A slim raster-only Skia+Skottie build may still be many MB; a full static Windows build can be tens of MB. Measure exact GN args.
- **Windows build**: Skia upstream uses GN/Ninja. vcpkg has a `skia` port with feature flags, but the port metadata does not expose a simple `skottie` feature in the same way ThorVG exposes loaders; Skottie is controlled by `skia_enable_skottie` in GN and the module `BUILD.gn` [Skottie BUILD.gn](https://github.com/google/skia/blob/main/modules/skottie/BUILD.gn).
- **Render-to-bitmap**: Create a raster `SkSurface` / `SkCanvas`, call `animation->seekFrameTime(t)` or `seekFrame(frame)`, `animation->render(canvas, &dst)`, then read pixels from the surface/image. `Skottie.h` documents render into `SkCanvas`; Skia surfaces provide the bitmap backing [Skottie.h](https://github.com/google/skia/blob/main/modules/skottie/include/Skottie.h).
- **GPU vs CPU**: Both. Raster `SkSurface` is CPU; GPU surfaces available with Ganesh/Graphite/Direct3D/OpenGL/Vulkan depending on build.
- **Maintenance / activity**: Very active as part of Skia/Chrome ecosystem. Likely best Lottie fidelity of native options, especially for advanced text/images/effects, but moving fast and build integration is nontrivial.
- **Tiny tray icon verdict**: Poor fit unless TrayMotion already embeds Skia. It can generate pixels, but the dependency cost is disproportionate to a 16 px icon.
- **Nudge surface verdict**: Excellent technically for quality/fidelity, but heavy. Consider only if TrayMotion already needs Skia for other rendering.

### Rive (`rive-runtime` / `rive-cpp`)

- **Format / API / language**: Native C++ runtime for **Rive `.riv` files**, not Lottie JSON. README explicitly says it loads artboards from `.riv`, queries linear animations/state machines, advances artboards, and supports an abstract renderer interface [README](https://github.com/rive-app/rive-runtime/blob/main/README.md). This is a format/tooling decision: designers must author/export from Rive, not Bodymovin/Lottie.
- **License**: MIT [LICENSE](https://github.com/rive-app/rive-runtime/blob/main/LICENSE).
- **Binary size / dependencies**: Core runtime can be relatively small, but the practical size depends on renderer backend. The official renderer supports Metal, Vulkan, D3D12, D3D11, and OpenGL/WebGL per README [README](https://github.com/rive-app/rive-runtime/blob/main/README.md). Windows renderer builds link Direct3D/OpenGL/GLFW-style dependencies in premake files [renderer premake](https://github.com/rive-app/rive-runtime/blob/main/renderer/premake5.lua). Expect more integration cost than ThorVG for a simple tray app.
- **Windows build**: Uses premake5, not CMake, and the README says the Rive team primarily works on macOS with community Windows/Linux work [README](https://github.com/rive-app/rive-runtime/blob/main/README.md). No obvious vcpkg port was verified.
- **Render-to-bitmap**: The core runtime is renderer-abstract. `rive::Renderer` exposes virtual `drawPath`, `clipPath`, `drawImage`, `drawImageMesh`, etc. [renderer.hpp](https://github.com/rive-app/rive-runtime/blob/main/include/rive/renderer.hpp). To get a CPU RGBA buffer, you need a concrete renderer that targets a bitmap or render with a GPU backend then read back/copy. This is less direct than rlottie/ThorVG.
- **GPU vs CPU**: Official focus is high-performance GPU renderers; abstract renderer allows other implementations.
- **Maintenance / activity**: Active modern runtime, but optimized around Rive's ecosystem and renderer stack.
- **Tiny tray icon verdict**: Not a good default. It is not Lottie, requires `.riv`, and bitmap extraction is not the primary path. Use only if TrayMotion commits to Rive assets anyway.
- **Nudge surface verdict**: Strong if designers want Rive interactivity/state machines and the app can integrate the renderer. Overkill for passive nudge loops.

### Microsoft WinUI `AnimatedVisualPlayer` + LottieGen / Lottie-Windows

- **Format / API / language**: Managed/WinUI path. `CommunityToolkit.WinUI.Lottie` dynamically loads Lottie JSON into `LottieVisualSource`, or `LottieGen` generates C# / C++/WinRT / C++/CX animated visual code. README shows `AnimatedVisualPlayer` with `<lottie:LottieVisualSource UriSource="...json" />` and codegen via `dotnet tool install lottiegen` then `lottiegen -InputFile ... -Language cs -WinUIVersion 3.0` [README](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/README.md).
- **License**: MIT [LICENSE.md](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/LICENSE.md).
- **Binary size / dependencies**: NuGet/WinUI/Win2D stack rather than a small native C++ DLL. README says WinUI projects use `CommunityToolkit.WinUI.Lottie`; C# may also need `Microsoft.Graphics.Win2D` 1.0.5 or below [README](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/README.md). Size is dominated by WinAppSDK/WinUI/Win2D if not already in the app.
- **Windows build**: Best for WinUI/UWP apps. NuGet + .NET tool (`LottieGen`). Not ideal for a lean Win32 tray utility unless TrayMotion is already WinUI/.NET.
- **Render-to-bitmap**: Primary output is a XAML/Composition visual tree, not a simple RGBA buffer. Lottie-Windows uses Windows.UI.Composition APIs for smooth 60 FPS vector animations [README](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/README.md), and codegen outputs animated visual source for `AnimatedVisualPlayer`. You may be able to capture a visual tree through platform-specific composition/render-target techniques, but that is not the normal path and is not a clean `renderFrameToPixels()` API.
- **GPU vs CPU**: Composed/GPU-accelerated Composition/Win2D path.
- **Maintenance / activity**: Microsoft/CommunityToolkit ecosystem; good for supported WinUI scenarios, but tied to WinUI/UWP assumptions and supported SDKs (README says May 2019 Update / 18362+) [README](https://github.com/CommunityToolkit/Lottie-Windows/blob/main/README.md).
- **Tiny tray icon verdict**: Poor. Converting Composition output to per-frame `HICON`s is awkward and likely expensive.
- **Nudge surface verdict**: Good if the nudge is itself a WinUI/XAML island or WinUI window. Not the best fit for a lightweight native layered window.

### dotLottie / `lottie-player` context

- **dotLottie** is primarily a packaging format (`.lottie` zip-like bundle containing manifest/assets/Lottie JSON), not itself a native Win32 renderer. Native runtimes generally need the inner JSON extracted and passed to rlottie/ThorVG/Skottie/Lottie-Windows.
- **`lottie-player` / lottie-web** are web components/JavaScript players. They are useful in Electron/WebView2, but that is a very large dependency for a tray animation and does not naturally produce `HICON`s.
- **Verdict**: useful distribution/viewer context, not the native runtime answer for TrayMotion.

## Comparison table

| Runtime | Format | License | Windows build/package | Approx footprint | Bitmap frame API | Render path | Tiny tray icon | Larger nudge surface |
|---|---|---:|---|---:|---|---|---|---|
| rlottie | Lottie JSON | Current upstream says MIT + bundled licenses; verify fork/package | CMake/Meson; vcpkg `rlottie` | ~sub-MB to low-MB | `rlottie::Surface` + `renderSync(frame)` | CPU | Good technically; cache icons | Good for simple CPU-rendered loops |
| ThorVG | Lottie JSON, SVG, TVG | MIT | Meson; vcpkg `thorvg` | Smallest; upstream badge `>150kb`, real build larger | `SwCanvas::target(... ARGB8888)` + `Animation::frame()` | CPU bitmap path; other backends exist | **Best runtime candidate** | **Best lightweight native candidate** |
| Skottie | Lottie JSON | BSD-3-Clause | GN/Ninja; vcpkg Skia, custom GN for Skottie | Many MB to tens of MB | `Animation::seek...` + `render(SkCanvas*)` + surface pixels | CPU or GPU | Poor unless Skia already present | High quality but heavy |
| Rive | `.riv`, not Lottie | MIT | premake5; community Windows | Core moderate; renderer/backend-dependent | Abstract `Renderer`; bitmap requires concrete backend/readback | Mainly GPU-capable renderer stack | Poor default | Good only if using Rive assets/interactivity |
| Lottie-Windows / LottieGen | Lottie JSON -> Composition/Win2D animated visuals | MIT | NuGet + `dotnet tool lottiegen`; WinUI/UWP | WinUI/Win2D stack | No simple native RGBA frame API | Composition/Win2D | Poor | Good in a WinUI surface |
| dotLottie / lottie-player | `.lottie` package / web player | Usually MIT per project | Web/JS; extract JSON for native | WebView/Electron heavy | Browser canvas/SVG, not native HICON | Web | Poor | Only if already using WebView |

## Can a Lottie runtime realistically drive a system-tray ICON?

Yes, but the pragmatic version is **not** “run a full vector animation engine every 16 ms and mutate the tray icon forever.” The realistic pipeline is:

1. **Load animation**: Lottie JSON -> runtime object.
2. **Render a frame**: runtime -> 32-bit RGBA/ARGB/BGRA buffer at exact icon size and DPI bucket (16/20/24/32 px as needed).
3. **Convert to Win32 bitmaps**: create a 32-bit DIB section / `HBITMAP` for color and an optional mask bitmap. Be careful about channel order and premultiplied alpha; ThorVG can output ARGB premultiplied/straight variants [thorvg.h](https://github.com/thorvg/thorvg/blob/master/inc/thorvg.h), Skia commonly uses premultiplied N32, and Win32 icon creation expects the `ICONINFO` bitmaps to be valid for `CreateIconIndirect`.
4. **Create icon**: `CreateIconIndirect(&ICONINFO)` creates an icon/cursor from `ICONINFO` [CreateIconIndirect](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-createiconindirect).
5. **Update tray**: assign `NOTIFYICONDATA.hIcon` and call `Shell_NotifyIcon(NIM_MODIFY, ...)`; Microsoft documents `Shell_NotifyIcon` as sending messages to the taskbar status area and includes `NIM_MODIFY` among operations [Shell_NotifyIcon](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicona).
6. **Clean up**: destroy old `HICON`s after the shell has its copy/after replacement, and delete temporary `HBITMAP`s. Avoid leaks; animated tray icons can leak quickly.

### Cost model

- **Recreating `HICON` per frame** is expensive relative to 16x16 content: allocation, GDI object creation, shell notification, and taskbar repaint. It can be acceptable at low FPS (e.g., 5-12 FPS) and short bursts, but should not be a continuous 60 FPS loop.
- **Pre-rendering N frames at startup** is usually best. Example: render 24 frames at 16/20/24 px, create `HICON`s once, store them, and cycle through cached handles with `NIM_MODIFY`. Memory is tiny: 24 frames * 24 * 24 * 4 bytes is ~55 KB for raw pixels, plus GDI/icon overhead.
- **Live rendering** is useful only when the animation color/state changes dynamically or startup latency matters. If live, render on a worker/timer, cap FPS, and skip updates when frame index has not changed.
- **DPI and icon size**: Windows tray may display different physical sizes depending on DPI/taskbar. Consider pre-rendering multiple pixel sizes and choosing the closest, or design one animation that survives downsampling.

### Tiny-size legibility problem

The biggest blocker is visual, not technical. Lottie animations designed for 200 px often rely on thin strokes, subtle gradients, masks, and multi-part motion. At 16 px those details disappear or shimmer. Design implications:

- Use 1-2 simple filled shapes, not complex illustrations.
- Prefer bold silhouette changes, rotation, pulse, or 2-3 discrete states.
- Avoid text, fine strokes, particle-like detail, and low-contrast colors.
- Test at 16 px on light/dark taskbars and at common DPI scales.
- Consider hand-authored pixel-perfect frames for the tray even if the nudge uses vector animation.

## Driving a larger nudge surface

A 100-300 px nudge window is much more natural for these runtimes.

### CPU buffer + layered window

Use ThorVG or rlottie to render into a 32-bit ARGB/BGRA buffer, then blit it into a borderless topmost layered window using `UpdateLayeredWindow`, which Microsoft documents as updating the position, size, shape, content, and translucency of a layered window [UpdateLayeredWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-updatelayeredwindow). This is simple and reliable for short overlays.

Recommended loop:

1. Create transparent popup/layered HWND near tray.
2. Allocate pixel buffer sized to nudge bounds.
3. On timer: seek animation frame/time, render into buffer, call `UpdateLayeredWindow` with per-pixel alpha.
4. Stop timer and hide/destroy window at animation end.

ThorVG is especially suitable because `SwCanvas::target()` writes directly into caller memory [README](https://github.com/thorvg/thorvg/blob/master/README.md). rlottie is similar via `rlottie::Surface` [README](https://github.com/Samsung/rlottie/blob/master/README.md#quick-start).

### DirectComposition / GPU path

For smoother composition, render into a D3D texture/surface and present via DirectComposition. Microsoft describes DirectComposition as high-performance bitmap composition with transforms/effects [DirectComposition](https://learn.microsoft.com/en-us/windows/win32/directcomp/directcomposition-portal). Options:

- CPU runtime -> upload/copy buffer to a D3D texture each frame -> DirectComposition visual.
- Skottie -> GPU Skia surface -> DComp-compatible swap chain/texture, if TrayMotion already has Skia/D3D plumbing.
- Rive -> D3D11/D3D12 renderer -> DirectComposition surface, if adopting Rive assets.
- WinUI Lottie -> `AnimatedVisualPlayer` inside a WinUI window/XAML island, if the app is already in that stack.

For a small utility overlay, CPU-to-layered-window is likely easier and good enough. Use DirectComposition only if the rest of the app already has a D3D/Composition rendering path.

## Recommendation

### Baseline recommendation: no third-party runtime for the tray

For the **system tray icon**, the most pragmatic baseline is **no runtime**: hand-roll a tiny state animation or pre-render PNG/ICO frames from design tools. It avoids parser/render dependencies, avoids runtime Lottie feature mismatches, and enables pixel-perfect 16 px design. Cache `HICON`s and call `Shell_NotifyIcon(NIM_MODIFY)` at a capped FPS.

### If shipping one runtime: ThorVG

If TrayMotion needs one native vector runtime for both tray and nudge, choose **ThorVG** first:

- MIT license and small footprint [LICENSE](https://github.com/thorvg/thorvg/blob/master/LICENSE), [README size badge](https://github.com/thorvg/thorvg/blob/master/README.md).
- vcpkg availability and simple dependency story [vcpkg ThorVG](https://github.com/microsoft/vcpkg/blob/master/ports/thorvg/vcpkg.json).
- Direct ARGB software canvas API for `HICON` and layered-window paths [README](https://github.com/thorvg/thorvg/blob/master/README.md).
- Supports Lottie loader by default in upstream Meson options [meson_options](https://github.com/thorvg/thorvg/blob/master/meson_options.txt).

### Alternatives

- **rlottie**: viable direct-buffer renderer, but verify the exact license in the package/fork. Current upstream says MIT + bundled component licenses, not LGPL, but the “rlottie is LGPL” claim appears in some secondary sources and should be resolved before shipping. Good fallback if ThorVG's Lottie coverage fails a real asset.
- **Skottie**: choose only if Lottie fidelity is paramount or Skia is already in-process. Otherwise too large/heavy for a tray utility.
- **Rive**: choose only if the product switches to `.riv` assets and wants Rive-specific interactivity/state machines.
- **WinUI LottieGen / AnimatedVisualPlayer**: good for a WinUI nudge, poor for `HICON`. It composes visuals rather than exposing a clean native frame buffer.

## Next validation steps for TrayMotion

1. Pick 2-3 representative animations: a 16 px tray loop and a 200 px nudge.
2. Build a micro-benchmark for ThorVG and rlottie: load time, render time at 16/20/24/200 px, DLL/static size, memory, and visual correctness.
3. Prototype `RGBA -> HBITMAP -> CreateIconIndirect -> Shell_NotifyIcon(NIM_MODIFY)` with cached frames.
4. Prototype `ARGB buffer -> UpdateLayeredWindow` for the nudge.
5. Decide whether the tray animation should be pixel-authored even if the nudge uses Lottie.
