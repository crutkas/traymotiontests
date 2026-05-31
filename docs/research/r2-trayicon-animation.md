# R2 research: animating a Windows notification-area icon

## Bottom line

Windows has no native animated/vector notification-area icon API. A tray animation is a timer-driven sequence of ordinary icon replacements: keep one `NOTIFYICONDATA` identity (`hWnd`+`uID`, or preferably `guidItem` on Windows 7+) and repeatedly call `Shell_NotifyIcon(NIM_MODIFY, &nid)` with `NIF_ICON` and a different `HICON` for each frame. `Shell_NotifyIcon` is the API that “sends a message to the taskbar's status area”; `NIM_ADD` adds an icon, `NIM_MODIFY` modifies an existing one identified by the original add, and `NIM_SETVERSION` should be called after each add to request `NOTIFYICON_VERSION_4` behavior ([Shell_NotifyIcon](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicona), [NOTIFYICONDATA](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-notifyicondataa), [Notifications and the Notification Area](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area)).

## API mechanics

| Step | Required details |
| --- | --- |
| Add | Fill `NOTIFYICONDATA.cbSize`, `hWnd`, `uID` or `guidItem`, `uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP` as needed, `hIcon = firstFrame`, then call `Shell_NotifyIcon(NIM_ADD, &nid)` ([Shell_NotifyIcon](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicona)). |
| Version | Set `nid.uVersion = NOTIFYICON_VERSION_4` and call `Shell_NotifyIcon(NIM_SETVERSION, &nid)` every time the icon is added; Microsoft notes this is not persisted and does not need to be repeated for `NIM_MODIFY` ([Shell_NotifyIcon](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicona), [notification area walkthrough](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area)). |
| Animate | On each timer tick, set `nid.uFlags = NIF_ICON`, set `nid.hIcon = frames[next]`, and call `Shell_NotifyIcon(NIM_MODIFY, &nid)`. `NOTIFYICONDATA.hIcon` is explicitly the handle to the icon being added/modified/deleted, and Windows XP+ supports up to 32 bpp icons ([NOTIFYICONDATA](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-notifyicondataa)). |
| Geometry | Use `Shell_NotifyIconGetRect` when you need the notification icon bounding rectangle for popup placement or to reason about its current anchor; it returns screen coordinates for the identified icon ([Shell_NotifyIconGetRect](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicongetrect)). |
| Delete | On shutdown, call `Shell_NotifyIcon(NIM_DELETE, &nid)` before freeing cached icon handles ([Shell_NotifyIcon](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shell_notifyicona)). |

Pseudo-code:

```cpp
// Startup
NOTIFYICONDATA nid = { sizeof(nid) };
nid.hWnd = hwnd;
nid.uID = 1;
nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
nid.uCallbackMessage = WM_APP_TRAY;
nid.hIcon = frames[0];
Shell_NotifyIcon(NIM_ADD, &nid);
nid.uVersion = NOTIFYICON_VERSION_4;
Shell_NotifyIcon(NIM_SETVERSION, &nid);

// Timer, e.g. 100 ms
nid.uFlags = NIF_ICON;
nid.hIcon = frames[(++frame) % frameCount];
Shell_NotifyIcon(NIM_MODIFY, &nid);
```

## Building an `HICON` per frame from pixels

### Native Win32 workflow

1. Render the frame into a 32-bit premultiplied or straight ARGB pixel buffer at the target icon size.
2. Create a 32-bit DIB with `CreateDIBSection`; Microsoft describes it as creating a DIB that applications can write to directly and returning a pointer to the bitmap bits ([CreateDIBSection](https://learn.microsoft.com/en-us/windows/win32/api/wingdi/nf-wingdi-createdibsection)).
3. Copy pixels into the DIB. Use a top-down DIB (`biHeight` negative) to avoid manual vertical flipping.
4. Create a monochrome mask `HBITMAP`. For full-alpha icons, the mask is normally all zero/opaque; the ARGB alpha channel carries transparency.
5. Fill `ICONINFO`: `fIcon = TRUE`, `hbmColor = colorBitmap`, `hbmMask = maskBitmap`, `xHotspot = yHotspot = 0`.
6. Call `CreateIconIndirect(&iconInfo)`, which creates an icon from an `ICONINFO` structure. Microsoft says the system copies the bitmaps, the application must manage/delete the original bitmaps, and the created icon must later be destroyed with `DestroyIcon` ([CreateIconIndirect](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-createiconindirect), [About Icons](https://learn.microsoft.com/en-us/windows/win32/menurc/about-icons)).
7. Delete the temporary `HBITMAP`s with `DeleteObject` after `CreateIconIndirect` succeeds; keep the returned `HICON` in the frame cache.

`CreateIconIndirect` creates one concrete icon image/size. If the art is dynamic and DPI-aware, pre-render and cache frames for the small set of sizes you expect to need (for example 16, 20, 24, 32). If art is static, prefer multi-image `.ico` resources and use `LoadIconMetric` so Windows chooses an exact or best scaled small icon; Microsoft specifically recommends 16x16 and 32x32 resources for notification area icons and `LoadIconMetric` for high-DPI quality ([NOTIFYICONDATA](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-notifyicondataa), [Notifications and the Notification Area](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area), [LoadIconMetric](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-loadiconmetric)).

### Managed equivalents and leak caveat

`Bitmap.GetHicon()` returns a Windows `HICON` handle with the same image as the bitmap, and `Icon.FromHandle(IntPtr)` creates a managed `Icon` wrapper from an `HICON` ([Bitmap.GetHicon](https://learn.microsoft.com/en-us/dotnet/api/system.drawing.bitmap.gethicon), [Icon.FromHandle](https://learn.microsoft.com/en-us/dotnet/api/system.drawing.icon.fromhandle)). These APIs do **not** remove the native ownership problem. The .NET examples P/Invoke `DestroyIcon` after use, and Microsoft documents that `DestroyIcon` frees icon memory; it is required for icons created by `CreateIconIndirect`, `CreateIconFromResourceEx` without `LR_SHARED`, and `CopyIcon` ([DestroyIcon](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-destroyicon), [Icon.FromHandle](https://learn.microsoft.com/en-us/dotnet/api/system.drawing.icon.fromhandle)).

For TrayMotion, avoid `Bitmap.GetHicon()` on every timer tick. That creates native handles at animation cadence and is easy to leak. Prefer: render all frames once at startup/DPI-change, cache `HICON`s, pass cached handles to `Shell_NotifyIcon(NIM_MODIFY)`, and `DestroyIcon` every cached handle exactly once after `NIM_DELETE` or cache replacement.

## Resource lifetime rules

| Resource | Owner | Cleanup |
| --- | --- | --- |
| `HICON` created by `CreateIconIndirect`, `Bitmap.GetHicon`, `CopyIcon`, or non-shared `CreateIconFromResourceEx` | App | `DestroyIcon(hicon)` when no longer in use; do not destroy while currently assigned to the tray icon ([DestroyIcon](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-destroyicon)). |
| Temporary `HBITMAP` color/mask passed into `CreateIconIndirect` | App | `DeleteObject` after `CreateIconIndirect`; the system copied them ([CreateIconIndirect](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-createiconindirect)). |
| Shared icon loaded with `LoadIcon` or `LoadImage(..., LR_SHARED)` | System/module | Do not `DestroyIcon`; shared icons remain valid while the module is loaded ([DestroyIcon](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-destroyicon)). |
| `HICON` from `LoadIconMetric` | App | `DestroyIcon`; Microsoft states the caller is responsible for destroying it ([LoadIconMetric](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-loadiconmetric)). |

## Frame-rate ceiling

There is no documented Win32 contract that says “tray icons support N FPS.” The notification area is a shared shell UI, not a game/rendering surface. Community examples and historical guidance converge on a coarse timer and icon-frame cycling, usually around 100 ms (10 FPS), using `Shell_NotifyIcon(NIM_MODIFY)` rather than drawing directly into the tray. Examples discussed in Stack Overflow threads such as [“Animated tray icon in Windows”](https://stackoverflow.com/questions/892873/animated-tray-icon-in-windows) and related answers commonly use a timer plus `NIM_MODIFY`; Microsoft’s own notification-area guidance stresses that the area should provide useful status without being annoying or distracting and that icons are often hidden by default ([Notification Area UX guide](https://learn.microsoft.com/en-us/windows/win32/uxguide/winenv-notification), [Notifications and the Notification Area](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area)).

Practical guidance:

| Cadence | Assessment |
| --- | --- |
| 250-500 ms (2-4 FPS) | Good for calm progress/activity pulses; lowest power and least distracting. |
| 100 ms (10 FPS) | Practical safe ceiling for a smooth small-loop tray animation. Recommended default if animation is needed. |
| 66-83 ms (12-15 FPS) | Usually acceptable for short bursts on modern machines if frames are cached and the icon is visible. |
| 50 ms (20 FPS) | Upper edge; use only for short, meaningful transitions. Test on Windows 10/11, mixed DPI, Remote Desktop, and battery. |
| <50 ms (>20 FPS) | Avoid. Risks include wasted CPU, GDI churn if handles are created per tick, shell/taskbar repaint cost, visible flicker/stutter, missed frames, or icon dropout on some configurations. |

The small physical size makes high FPS mostly wasted: a 16-24 px icon cannot communicate detailed motion. The goal should be “alive/status changed,” not smooth cinematic animation.

## DPI and sizing

Microsoft documents `GetSystemMetrics` as returning dimensions in pixels and lists `SM_CXSMICON`/`SM_CYSMICON` as the way to retrieve the system small icon size ([GetSystemMetrics](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getsystemmetrics), [About Icons](https://learn.microsoft.com/en-us/windows/win32/menurc/about-icons)). `NOTIFYICONDATA` warns that if only 16x16 is provided on high DPI, it may be scaled up unattractively; provide both 16x16 and 32x32 and use `LoadIconMetric` for correct loading/scaling ([NOTIFYICONDATA](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/ns-shellapi-notifyicondataa), [LoadIconMetric](https://learn.microsoft.com/en-us/windows/win32/api/commctrl/nf-commctrl-loadiconmetric)).

Recommended TrayMotion frame assets/cache:

| Effective scale | Common tray pixel target | Notes |
| --- | --- | --- |
| 100% | 16x16 | Critical design size; must be hand-tuned. |
| 125% | 20x20 | Often needed on laptops; avoid relying on bilinear scaling from 16. |
| 150% | 24x24 | Common high-DPI plateau. |
| 200% | 32x32 | Also useful as the larger source for downscaling. |

For a dynamic renderer, use the current small-icon metric (`SM_CXSMICON`, `SM_CYSMICON`) and rebuild or switch frame caches when DPI/theme changes. For Win32 windows, per-monitor DPI-aware apps receive `WM_DPICHANGED`; Microsoft recommends per-monitor v2 for crisp desktop UI and no bitmap stretching ([High DPI Desktop Application Development](https://learn.microsoft.com/en-us/windows/win32/hidpi/high-dpi-desktop-application-development-on-windows)).

## Windows 10 vs Windows 11 notification-area reality

The shell API surface is substantially the same: `Shell_NotifyIcon`, `NOTIFYICONDATA`, and `Shell_NotifyIconGetRect` are still the documented route. The visible shell UI differs:

- Windows 7+ introduced the overflow area. Microsoft states icons are added to overflow by default and only the user can promote an icon to the main notification area, with temporary system promotion in limited cases ([Notifications and the Notification Area](https://learn.microsoft.com/en-us/windows/win32/shell/notification-area), [Notification Area UX guide](https://learn.microsoft.com/en-us/windows/win32/uxguide/winenv-notification)).
- Windows 10 and 11 both have visible vs hidden/overflow notification icons, but Windows 11’s taskbar/overflow flyout is redesigned. There is still no supported API for an app to force permanent promotion.
- If the icon is hidden in overflow, the animation may technically continue because the app keeps calling `NIM_MODIFY`, but the user generally cannot see it while the overflow flyout is closed. Therefore, continuous animation while hidden is wasted work.
- Use `Shell_NotifyIconGetRect` for the icon anchor when placing UI, but treat visibility as a policy/state problem: animate only during a meaningful active state, and preferably only when the tray icon is likely visible or when a short animation accompanies a user-visible notification.

## Accessibility and good-citizen behavior

Microsoft’s notification-area UX guidance says well-designed programs use the notification area appropriately “without being annoying or distracting,” keep users in control, and allow optional background features to be suspended to improve performance or reduce power consumption ([Notification Area UX guide](https://learn.microsoft.com/en-us/windows/win32/uxguide/winenv-notification)). For animation specifically:

- Honor reduced-motion/accessibility: call `SystemParametersInfo(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0)`. Microsoft documents this flag as returning `TRUE` if animations are enabled and `FALSE` otherwise, and explicitly notes that flashing/blinking/flickering/moving content can cause seizures in users with photo-sensitive epilepsy ([SystemParametersInfo / SPI_GETCLIENTAREAANIMATION](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-systemparametersinfoa)).
- If animations are disabled, show a static status icon or update only on discrete state changes.
- Stop timers when idle, when no active status needs communication, when the icon is hidden, and on battery/power-saver unless animation is essential.
- Avoid infinite attention-seeking loops. A calm tray icon should be ambient status, not an advertisement.
- Provide an app setting such as “Animate tray icon for activity” with default aligned to system reduced-motion.

## Legibility constraint at 16 px

At 16x16, every pixel matters. Design implications:

- Use a bold silhouette that remains recognizable as a static icon.
- Animate one or two large elements, not many fine details.
- Prefer phase/position/opacity changes over tiny rotations or text.
- Maintain high contrast in light, dark, and high-contrast themes.
- Test at 16, 20, 24, and 32 px on actual taskbars; do not judge from a zoomed design canvas.
- Avoid color-only status changes; combine color with shape or motion phase for accessibility.

## Real-world patterns

Common tray animations are subtle and status-bound:

| App category | Typical tray animation | Design lesson |
| --- | --- | --- |
| Sync clients (OneDrive, Dropbox, Google Drive-style) | Rotating/sync arrows or small overlay badges during file transfer. | Short, meaningful activity indication; returns to static check/error state. |
| Network/VPN clients | Pulsing/connecting dots, spinner, or lock transition during connect/disconnect. | Burst animation during state transition, then static connected/disconnected icon. |
| Backup/security tools | Scan/progress sweep or badge while work is active. | Low frame rate is acceptable because the icon is only a status hint. |
| Messaging/collaboration | Badge changes or brief attention pulse for unread/activity. | Prefer badges/notifications over continuous motion. |

These examples reinforce the same constraint: tray animation is most successful when it is small, slow, and temporary.

## Recommended approach for a calm tray-icon animation

1. **Pre-render a small loop**: 8-12 frames, hand-tuned at 16/20/24/32 px.
2. **Cache `HICON`s**: create all frame handles at startup or on DPI/theme change; never allocate `HICON`s on the animation tick.
3. **Cycle with `NIM_MODIFY`**: use one notification icon identity and update only `NIF_ICON`/`hIcon` per frame.
4. **Use ~10-12 FPS**: default to 100 ms; consider 83 ms only for short bursts after testing.
5. **Honor reduced motion**: if `SPI_GETCLIENTAREAANIMATION` says animations are disabled, use static state icons.
6. **Stop when not useful**: pause when idle, hidden/overflowed, on battery-saver, or after the active status ends.
7. **Clean up deterministically**: `NIM_DELETE`, then `DestroyIcon` cached non-shared `HICON`s.
