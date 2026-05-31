# R3 research: tray-area nudge overlay

## Executive takeaways

A TrayMotion "nudge" should be a tiny, non-activating, click-through, topmost overlay HWND anchored to the current notification-area rectangle. The preferred rendering path is the DesktopGrass pattern: a borderless layered/transparent `WS_POPUP` window plus a DirectComposition visual whose content is a premultiplied-alpha DXGI swap chain rendered with Direct2D. Use `Shell_NotifyIconGetRect` when the nudge belongs to TrayMotion's own tray icon; otherwise fall back to Shell window discovery plus taskbar/appbar geometry.

---

## 1. Locating the notification area

### Best case: own the icon, ask Shell for that icon's screen rect

If TrayMotion owns a notification icon, use `Shell_NotifyIconGetRect`. Microsoft documents it as returning "the screen coordinates of the bounding rectangle of a notification icon" and taking a `NOTIFYICONIDENTIFIER` plus output `RECT`; it is supported on Windows 7+ desktop apps and lives in `Shell32.dll`/`Shell32.lib` ([MS Learn: Shell_NotifyIconGetRect](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicongetrect)). This is the most reliable anchor because it tracks taskbar side, DPI, alignment, and whether the icon is in the visible notification area.

```cpp
NOTIFYICONIDENTIFIER id{};
id.cbSize = sizeof(id);
id.hWnd = trayOwnerHwnd;   // same HWND used with Shell_NotifyIcon
id.uID = trayIconId;       // or id.guidItem when using NIF_GUID
RECT iconRect{};
if (SUCCEEDED(Shell_NotifyIconGetRect(&id, &iconRect))) {
    // Anchor the nudge near iconRect in screen coordinates.
}
```

Recommended behavior:
- If `Shell_NotifyIconGetRect` succeeds, position the nudge relative to that rect.
- If it fails because the icon is hidden in the overflow, either nudge the overflow window when open or degrade to the overall tray rectangle.
- Convert desired DIP offsets to pixels using the monitor DPI that contains `iconRect`; set the process/window to Per-Monitor v2 DPI awareness. Microsoft describes `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2` as per-top-level-window DPI behavior available starting Windows 10 1703 ([MS Learn: DPI awareness contexts](https://learn.microsoft.com/en-us/windows/win32/hidpi/dpi-awareness-context)).

### General case: discover the Shell tray windows

The historical Shell hierarchy is not a public contract, but it is still a useful fallback:

```cpp
HWND taskbar = FindWindowW(L"Shell_TrayWnd", nullptr);
HWND tray = FindWindowExW(taskbar, nullptr, L"TrayNotifyWnd", nullptr);
RECT trayRect{};
if (tray && GetWindowRect(tray, &trayRect)) {
    // trayRect is in screen coordinates.
}
```

`FindWindow` retrieves a top-level window by class/title and does not search children ([MS Learn: FindWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-findwindowa)); `FindWindowEx` searches child windows after a given child ([MS Learn: FindWindowEx](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-findwindowexa)); `GetWindowRect` returns a window's bounding rectangle in screen coordinates ([MS Learn: GetWindowRect](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getwindowrect)).

Overflow caveats:
- The classic overflow flyout top-level class is commonly `NotifyIconOverflowWindow`; look for it with `FindWindowW(L"NotifyIconOverflowWindow", nullptr)` only while the overflow is open.
- Windows 11 has reworked taskbar/overflow internals, so class names can change or be wrapped by XAML-hosting windows. Treat class-name probing as best-effort telemetry, not a correctness boundary.
- Never block the animation waiting for the overflow hierarchy. If the target icon rect is unavailable, anchor to the visible `TrayNotifyWnd` or taskbar corner and keep the motion small.

### Taskbar position and monitor selection

Use `SHAppBarMessage(ABM_GETTASKBARPOS, &abd)` to get the system taskbar edge and rectangle. Microsoft documents `SHAppBarMessage` as sending appbar messages; `ABM_GETTASKBARPOS` retrieves the Windows taskbar bounding rectangle, but the doc explicitly says it applies only to the system taskbar and that other appbar-like objects may not be recognized ([MS Learn: SHAppBarMessage](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shappbarmessage)). `APPBARDATA` contains `uEdge` and `rc`, and the edge constants include `ABE_LEFT`, `ABE_TOP`, `ABE_RIGHT`, and `ABE_BOTTOM` ([MS Learn: APPBARDATA](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-appbardata)).

```cpp
APPBARDATA abd{ sizeof(abd) };
if (SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) {
    // abd.uEdge: ABE_BOTTOM/TOP/LEFT/RIGHT
    // abd.rc: taskbar rect in screen coordinates
}
```

Recommended monitor logic:
1. Prefer `Shell_NotifyIconGetRect` for TrayMotion's icon.
2. Else use `TrayNotifyWnd`'s rect and call `MonitorFromRect`/`MonitorFromWindow` to identify the monitor containing the notification area.
3. Use `ABM_GETTASKBARPOS` to infer the edge and fallback anchor direction.
4. Do not assume every secondary taskbar has a notification area. On Windows 10/11, secondary taskbar behavior varies by OS and user settings; the notification area is generally tied to the primary/system taskbar. If the tray rect is on one monitor, create the nudge on that monitor only.

### Anchor geometry

Let `anchorRect` be the owned icon rect or the tray rect, in physical screen pixels. Let `nudgeSizeDip` be 80x80 or smaller. Convert to pixels for the anchor monitor.

Suggested placement by taskbar edge:

| Taskbar edge | Initial anchor | Nudge appears from | Notes |
| --- | --- | --- | --- |
| Bottom | centered above `anchorRect` | +8 px below final, then up | Common case; keep above taskbar glass/line. |
| Top | centered below `anchorRect` | -8 px above final, then down | Avoid covering clock/date. |
| Right | left of `anchorRect` | +8 px right of final, then left | Good for vertical taskbars on Windows 10. |
| Left | right of `anchorRect` | -8 px left of final, then right | Mirror of right. |

Clamp the final rect to the monitor work area with a small margin (8-12 px). Use Per-Monitor v2 and handle `WM_DPICHANGED` for long-lived nudge windows; for short-lived popups, compute DPI immediately before showing.

---

## 2. Rendering the overlay

### Reusable DesktopGrass pattern

DesktopGrass already demonstrates the right native and managed shape for this kind of overlay:

- Native `src/DesktopGrass.Native/src/GrassWindow.cpp` creates a bottom-edge `WS_POPUP` with `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`, then shows with `SW_SHOWNOACTIVATE` ([DesktopGrass GrassWindow.cpp](https://github.com/crutkas/DesktopGrass/blob/main/src/DesktopGrass.Native/src/GrassWindow.cpp)).
- Native `src/DesktopGrass.Native/src/Renderer.cpp` creates a composition swap chain, creates a DComp device, calls `CreateTargetForHwnd(hwnd, TRUE, ...)`, creates a visual, sets the swap chain as content, sets it as the target root, and commits ([DesktopGrass Renderer.cpp](https://github.com/crutkas/DesktopGrass/blob/main/src/DesktopGrass.Native/src/Renderer.cpp)).
- Managed `src/DesktopGrass.Win2D/App.cs` mirrors the window styles in C# and additionally uses `WS_EX_NOREDIRECTIONBITMAP`; its window proc returns `HTTRANSPARENT` for `WM_NCHITTEST` as a defensive click-through invariant ([DesktopGrass App.cs](https://github.com/crutkas/DesktopGrass/blob/main/src/DesktopGrass.Win2D/App.cs)).
- Managed `src/DesktopGrass.Win2D/GrassWindow.cs` uses Vortice Direct2D/DXGI/DComp, `CreateSwapChainForComposition`, `DCompositionCreateDevice3`, `CreateTargetForHwnd`, `CreateVisual`, `SetContent`, `SetRoot`, and `Commit` ([DesktopGrass GrassWindow.cs](https://github.com/crutkas/DesktopGrass/blob/main/src/DesktopGrass.Win2D/GrassWindow.cs)).
- Managed `src/DesktopGrass.Win2D/Interop/User32.cs` defines the relevant style constants, `SetProcessDpiAwarenessContext`, `CreateWindowExW`, monitor APIs, `GetDpiForWindow`, and `SetWindowPos` ([DesktopGrass User32.cs](https://github.com/crutkas/DesktopGrass/blob/main/src/DesktopGrass.Win2D/Interop/User32.cs)).

Microsoft's DirectComposition docs line up with that pattern: `DCompositionCreateDevice` creates the device/factory and controls transactional composition through `Commit` ([MS Learn: DCompositionCreateDevice](https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-dcompositioncreatedevice)); `IDCompositionDevice::CreateTargetForHwnd` binds a composition target to an HWND and can place the visual tree above the window's child content via the `topmost` parameter ([MS Learn: CreateTargetForHwnd](https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositiondevice-createtargetforhwnd)).

Minimal native skeleton:

```cpp
DWORD ex = WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST |
           WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
HWND hwnd = CreateWindowExW(ex, kClass, L"TrayMotion.Nudge", WS_POPUP,
                            x, y, w, h, nullptr, nullptr, hinst, nullptr);
ShowWindow(hwnd, SW_SHOWNOACTIVATE);

// D3D11 BGRA device -> IDXGIDevice -> IDXGIFactory2
// IDXGIFactory2::CreateSwapChainForComposition(... AlphaMode = premultiplied ...)
// DCompositionCreateDevice(dxgiDevice, IID_PPV_ARGS(&dcomp));
// dcomp->CreateTargetForHwnd(hwnd, TRUE, &target);
// dcomp->CreateVisual(&visual);
// visual->SetContent(swapChain.Get()); target->SetRoot(visual.Get()); dcomp->Commit();
```

### Layered-window `UpdateLayeredWindow` approach

`UpdateLayeredWindow` updates the position, size, shape, content, and translucency of a layered window; the HWND must be created with `WS_EX_LAYERED` ([MS Learn: UpdateLayeredWindow](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-updatelayeredwindow)). For a nudge, render each frame into a 32-bit premultiplied ARGB DIB section and call `UpdateLayeredWindow(..., ULW_ALPHA)`.

Pros:
- Smallest implementation: Win32 + GDI/D2D software target is enough.
- Excellent for a tiny 80x80 popup at 60 fps for less than two seconds.
- True per-pixel alpha with no DComp setup.

Cons:
- Per-frame CPU memory upload/blit.
- More manual lifetime and invalidation code.
- Less aligned with DesktopGrass and less flexible for GPU effects.

### DirectComposition + Direct2D approach (preferred)

Pros:
- Matches DesktopGrass and keeps animation/compositing on the GPU.
- Clean model for opacity, transform, and scale animation on the visual.
- Good path for vector fidelity, glow/blur-ish effects, and smooth subpixel motion.

Cons:
- More COM/DXGI setup, device-loss handling, and swap-chain management.
- Requires careful alpha mode: use premultiplied alpha consistently.
- Need to keep the HWND small and reposition it rather than creating full-screen overlays.

### Click-through and non-activation

Use multiple layers of defense:
- `WS_EX_NOACTIVATE`: top-level window does not become the foreground window when clicked; Microsoft also notes it does not appear on the taskbar by default ([MS Learn: Extended Window Styles](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles)).
- `WS_EX_TOOLWINDOW`: keeps it out of Alt+Tab/taskbar-style surfaces ([same source](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles)).
- `WS_EX_TOPMOST`: keeps it above non-topmost windows ([same source](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles)).
- `WS_EX_LAYERED`: enables layered/per-pixel-alpha behavior ([same source](https://learn.microsoft.com/en-us/windows/win32/winmsg/extended-window-styles)).
- `WS_EX_TRANSPARENT` plus `WM_NCHITTEST -> HTTRANSPARENT`: DesktopGrass uses the style and the managed implementation explicitly returns `HTTRANSPARENT` defensively, which is the right practical invariant for "input passes through." Test by clicking buttons/icons underneath while the nudge is visible.

---

## 3. Motion design: calm tray nudge choreography

Design goal: a peripheral, reassuring "peek" that acknowledges something without stealing attention. It should feel like an object breathing into view, not an alert toast.

### Default choreography

| Phase | Duration | Transform/opacity | Easing | Designer notes |
| --- | ---: | --- | --- | --- |
| Pre-roll | 0-50 ms | opacity 0, scale 0.96, offset 6-10 px toward taskbar | none | Start offscreen/near-edge, no flash. |
| Gentle pop/peek | 250-400 ms | opacity 0 -> 1, scale 0.96 -> 1.00, translate to final | cubic out, e.g. `cubic-bezier(.16,1,.3,1)` | Make it visible but not bouncy. |
| Secondary settle | 120-180 ms | 1-3 px overshoot returns to 0; scale 1.00 -> 0.995 -> 1.00 | critically damped / soft back-out | Overshoot must be barely perceptible. |
| Hold | 600-1200 ms | stable or tiny 1 px breathing at <= 0.5 Hz | linear/sine | No attention-seeking wiggle. |
| Fade/ease out | 400-600 ms | opacity 1 -> 0, translate 2-4 px toward taskbar | cubic in/out | Feels like it settles back into the tray. |

Implementation notes:
- Direction should be edge-aware: bottom taskbar nudges upward, top downward, left/right inward.
- Keep movement small: 6-12 px total travel, 1-3 px settle. Avoid elastic/bounce presets.
- Use opacity and shape morph more than translation for high-DPI calmness.
- Render at the monitor refresh cadence when possible, but cap total lifetime around 1.3-2.2 s.
- Respect light/dark/high-contrast theme if the graphic has color; avoid pure saturated red/orange unless conveying an urgent state.

### Reduced motion

Query `SystemParametersInfo(SPI_GETCLIENTAREAANIMATION, ...)`; the SystemParametersInfo page lists `SPI_GETCLIENTAREAANIMATION` among system parameters ([MS Learn: SystemParametersInfo](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-systemparametersinfoa)). If disabled:
- Do not translate/scale.
- Either snap to final state for 800-1200 ms and fade quickly, or skip ambient nudges entirely.
- Event-triggered nudges may show a static badge/dot near the tray for a short hold.

### Trigger policy

Good triggers:
- Passive/ambient periodic: rare, randomized, and disabled during full-screen/focus assist if TrayMotion tracks that.
- Event-driven: only for user-beneficial events, not every background tick.
- Hover-near-tray: subtle preview only after dwell, and never block the tray/clock.

Bad triggers:
- Repeating attention grabs.
- Motion while the user is gaming/presenting/full-screen.
- Nudges that obscure the clock, quick settings, or notification icon targets.

---

## 4. Trade-offs vs animating the tray icon itself

The nudge and the icon animation solve different UX problems:

| Approach | Strengths | Weaknesses |
| --- | --- | --- |
| Tray nudge overlay | Full vector fidelity, arbitrary color/size, smooth 60 fps+ motion, edge-aware choreography, can use Direct2D effects. | More intrusive, harder to position perfectly across Win10/Win11/taskbar variants, must guarantee click-through, needs topmost HWND policy. |
| Animated tray icon | Unobtrusive, always anchored to the icon, no overlay window, familiar notification-area affordance. | Tiny visual canvas, low frame-rate expectations/practical limits, no true vector composition at display size, constrained by icon sizes and Shell behavior. |

Teaser for the final comparison: the overlay is the right choice when TrayMotion needs a calm, high-fidelity motion moment; the icon is better for persistent low-level state. A polished product can combine them: tray icon for ambient status, overlay nudge for rare moments of emphasis.

---

## Recommended implementation plan for TrayMotion R3

1. Add a small `NudgeAnchor` service:
   - `TryGetOwnedIconRect()` via `Shell_NotifyIconGetRect`.
   - `TryGetTrayNotifyRect()` via `FindWindow(Shell_TrayWnd)` + `FindWindowEx(TrayNotifyWnd)` + `GetWindowRect`.
   - `TryGetTaskbarPos()` via `SHAppBarMessage(ABM_GETTASKBARPOS)`.
2. Add a `NudgeWindow`:
   - Tiny `WS_POPUP` HWND with `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`.
   - Return `HTTRANSPARENT` for `WM_NCHITTEST`.
   - Show with `SW_SHOWNOACTIVATE`/`SetWindowPos(HWND_TOPMOST, ..., SWP_NOACTIVATE | SWP_SHOWWINDOW)`.
3. Render with DirectComposition + Direct2D using the DesktopGrass sequence:
   - D3D11 BGRA device, DXGI composition swap chain, D2D device context.
   - DComp device/target/visual, `SetContent(swapChain)`, `SetRoot`, `Commit`.
4. Build the calm animation as data:
   - Edge-aware direction, 250-400 ms in, 600-1200 ms hold, 400-600 ms fade.
   - Honor `SPI_GETCLIENTAREAANIMATION` by reducing or skipping motion.
5. Validate on:
   - Windows 10 bottom/left/right/top taskbars.
   - Windows 11 centered taskbar and overflow menu.
   - Mixed-DPI dual-monitor setups.
   - Hidden-overflow icon vs visible TrayMotion icon.
   - Click-through over tray, clock, and quick settings targets.
