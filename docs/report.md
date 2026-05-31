# TrayMotion — Motion for Windows System-Tray Apps

*A lead-dev + motion-design report, with two working proofs-of-concept.*

This report answers two questions you posed:

1. What are the current Lottie-style animation systems, and **could one drive a
   system-tray icon**? What is actually possible animating a tray icon at all?
2. Could we instead do a **DesktopGrass-style "nudge"** — a small animated thing
   that pops up where the system tray is?

Short answer: **do the nudge.** The tray icon *can* be animated and a Lottie
runtime *can* technically feed it, but the 16-pixel canvas and ~10 FPS ceiling
cap how good it can ever look. The nudge has none of those limits — full vector
fidelity, 60 FPS, any size/color — and it matches the calm, ambient DesktopGrass
philosophy. Both are prototyped here and both run.

Backing research notes: [`research/r1-vector-runtimes.md`](research/r1-vector-runtimes.md),
[`research/r2-trayicon-animation.md`](research/r2-trayicon-animation.md),
[`research/r3-tray-nudge.md`](research/r3-tray-nudge.md).

---

## 1. Can you animate a system-tray icon? Yes — by frame-swapping

There is **no native vector/animation API** for the notification area. The only
mechanism is: keep one notification-icon identity and repeatedly call
`Shell_NotifyIcon(NIM_MODIFY)` with a different `HICON` each frame. You build
each `HICON` from a pixel buffer via `CreateIconIndirect`, and you must
`DestroyIcon` them (GDI handle leaks happen fast at animation cadence — so
**pre-render the loop and cache the handles**, never allocate per tick).

**The hard ceilings:**

| Constraint | Reality |
| --- | --- |
| Frame rate | ~**10 FPS (100 ms)** is the safe ceiling; 12–15 FPS in short bursts; >20 FPS risks flicker, CPU/GDI churn, taskbar repaint cost, and icon dropout on some configs. |
| Size | **16 px** at 100% DPI (20/24/32 at higher DPI). Thin strokes, gradients, and multi-part motion just disappear or shimmer. |
| Visibility | New icons land in the **overflow flyout** by default; only the user can promote them. Animating while hidden is wasted work. |
| Good citizenship | Must honor `SPI_GETCLIENTAREAANIMATION` (reduce-motion), stop when idle/on battery, and never become an attention-seeking loop. |

So a tray-icon animation should communicate **"alive / status changed,"** not
play a cinematic. Think OneDrive's sync arrows: small, slow, meaningful, then
back to a static state.

## 2. The Lottie / vector-runtime landscape — and the tray-icon question

"Lottie on native Windows" means a **render-to-bitmap** runtime: parse the Lottie
JSON, render a frame into an RGBA buffer, and then *you* decide what to do with
those pixels (→ `HICON` for the tray, or → a layered/DComp surface for a nudge).

| Runtime | Format | License | Footprint | Tiny tray icon | Larger nudge |
| --- | --- | --- | --- | --- | --- |
| **ThorVG** | Lottie/SVG | **MIT** | Smallest serious native option | **Best candidate** | **Best lightweight candidate** |
| rlottie | Lottie | MIT* (verify fork) | sub-MB–low-MB | Good (CPU buffer) | Good for simple loops |
| Skottie (Skia) | Lottie | BSD-3 | Many MB–tens of MB | Poor unless Skia already in-process | High fidelity but heavy |
| Rive | `.riv` (not Lottie) | MIT | Backend-dependent | Poor default | Good only if you adopt Rive assets |
| WinUI `AnimatedVisualPlayer` / LottieGen | Lottie → Composition | MIT | WinUI/Win2D stack | Poor (no clean RGBA frame) | Good *inside* a WinUI surface |
| dotLottie / lottie-web | package / web | MIT | WebView/Electron | Poor | Only if already using WebView |

**Can a Lottie runtime drive a tray icon?** *Technically yes:*
`Lottie JSON → render frame to RGBA → DIB/HBITMAP → CreateIconIndirect → NIM_MODIFY`.
The pragmatic version pre-renders ~24 frames once and cycles cached `HICON`s
(raw pixels for 24 frames at 24×24 is ~55 KB). But the **legibility problem is
visual, not technical** — a Lottie authored for 200 px collapses at 16 px. So
even if you ship a runtime, you'd often hand-author the tray frames anyway.

**Recommendation for the icon:** for a 16 px loop, the most pragmatic baseline is
**no third-party runtime** — pre-render PNG/ICO frames (or generate them
procedurally) and cache `HICON`s. *If* you want one runtime spanning both icon
and nudge, choose **ThorVG** (MIT, tiny, vcpkg, direct `SwCanvas::target()` ARGB
buffer that drops straight into both pipelines).

## 3. The "nudge" alternative (recommended)

A nudge is a tiny, **click-through, topmost, non-activating, per-pixel-alpha**
overlay anchored to the notification area that plays a brief calm animation and
fades — exactly DesktopGrass's overlay shape, shrunk and parked by the tray.

**Locating the tray** (most reliable → fallback):
1. `Shell_NotifyIconGetRect` for *your own* icon — tracks taskbar side, DPI, alignment.
2. `FindWindow("Shell_TrayWnd")` → `FindWindowEx(..,"TrayNotifyWnd")` → `GetWindowRect`.
3. `SHAppBarMessage(ABM_GETTASKBARPOS)` for the taskbar edge + `MonitorFromRect` for the monitor.

**Rendering — two paths:**

| Path | When |
| --- | --- |
| **`UpdateLayeredWindow`** (per-pixel-alpha DIB) | Simplest & robust for a small, <2 s popup. No swap-chain/device-loss bookkeeping. **Used by the POC.** |
| **DirectComposition + Direct2D** | Smoother GPU compositing; matches DesktopGrass; worth it for long-lived or effect-heavy overlays. |

Click-through is layered defense: `WS_EX_LAYERED | WS_EX_TRANSPARENT |
WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE`, plus returning
`HTTRANSPARENT` from `WM_NCHITTEST`.

### Why the nudge wins for this product

| | Animated tray icon | Tray nudge |
| --- | --- | --- |
| Canvas | 16 px | Any size (POC uses 116 dip) |
| Frame rate | ~10 FPS ceiling | 60 FPS |
| Fidelity | Bold silhouette only | Full vector, color, easing |
| Intrusiveness | Lowest (ambient status) | Low but visible (a "peek") |
| Positioning | Free (it *is* the icon) | Must locate tray across Win10/11/edges |
| Fit with DesktopGrass | OK | **Native fit** — same overlay tech & calm philosophy |

A polished product can **combine** them: an animated icon for persistent ambient
status, and a nudge for rare moments of emphasis.

---

## 4. Motion design notes

The nudge should feel like *an object breathing into view*, not an alert toast.
The POC implements this edge-aware choreography (rises from whichever side the
taskbar is on), and snaps/skips it under reduce-motion:

| Phase | Duration | Transform / opacity | Easing |
| --- | ---: | --- | --- |
| Pop / peek | 320 ms | opacity 0→1, scale 0.96→1.0, slide ~10 px toward rest | cubic-out |
| Settle | 150 ms | barely-perceptible 1–2 px overshoot → rest | soft damped |
| Hold | ~1.0 s | stable, ≤1 px breathing | sine |
| Fade | 550 ms | opacity 1→0, drift a few px back toward the tray | ease-in-out |

Principles: keep total travel small (6–12 px), favor **opacity + shape morph over
translation** (calmer at high DPI), cap lifetime ~2 s, avoid saturated red/orange
unless signalling urgency, and never animate during full-screen/presenting.

For the **tray icon**, the same restraint at 16 px: animate 1–2 large elements,
high contrast in light/dark/high-contrast, phase/pulse over fine rotation.

---

## 5. The proofs-of-concept

Both are native C++/Win32, statically linked (`/MT`) — **single-exe, drop-and-run,
no runtime install.** Each has a `build.ps1` (locates MSVC via `vswhere`).

### POC 1 — Animated tray icon · [`src/TrayIconAnim`](../src/TrayIconAnim)

- A calm "breathing ring" with a slowly orbiting accent dot, **generated
  procedurally** into 32-bit ARGB buffers → 24 cached `HICON`s, cycled at ~11 FPS
  via `NIM_MODIFY`.
- Honors reduce-motion (`SPI_GETCLIENTAREAANIMATION`) → static frame, no timer.
  Tray menu pauses/resumes; `DestroyIcon` cleanup on exit.
- The `GenerateProceduralFrame()` function is the **seam**: swap it for a
  `ThorVG`/`rlottie` Lottie→RGBA renderer and nothing else changes.
- **Measured: ~113 KB exe**, zero dependencies.

```powershell
pwsh src\TrayIconAnim\build.ps1
.\src\TrayIconAnim\out\TrayIconAnim.exe   # right-click tray icon for menu
```

### POC 2 — Tray "nudge" · [`src/TrayNudge`](../src/TrayNudge)

- An on-theme **sprout** (DesktopGrass nod) grows and unfurls in a soft rounded
  card, then settles and fades. Drawn with **Direct2D** into a premultiplied-BGRA
  WIC bitmap, presented via `UpdateLayeredWindow(ULW_ALPHA)`.
- Click-through, topmost, non-activating; anchored above the tray via
  `Shell_NotifyIconGetRect` with `ABM_GETTASKBARPOS` edge-awareness; per-monitor-v2
  DPI; reduce-motion fallback; ambient nudge ~every 45 s + on left-click.
- A verified render frame (env `TRAYMOTION_DUMP=<path>` dumps one to PNG):

  ![nudge frame](../assets/nudge-frame.png)

- **Measured: ~141 KB exe**, only system libs (`d2d1`, `windowscodecs`).

```powershell
pwsh src\TrayNudge\build.ps1
.\src\TrayNudge\out\TrayNudge.exe   # nudges on launch, on click, and ambiently
```

> Capture caveat: `Graphics.CopyFromScreen` does **not** reliably grab a
> DWM-composited layered window, so screenshots of the live nudge can look empty
> even when it's on screen. Verify the render with the `TRAYMOTION_DUMP` hook (as
> above) rather than a screen grab.

### POC 3 — Playful "peek" character · [`src/TrayPeek`](../src/TrayPeek)

A more playful, PowerToys-flavored take: a little mascot that pops up from
*behind* the taskbar and **peeks over the top edge** near the tray — rising with
a bouncy overshoot, glancing left and right (pupils track), blinking, then
ducking back down.

- The "peeking over the edge" illusion comes from anchoring the window's **bottom
  edge to the taskbar's top line** (`ABM_GETTASKBARPOS`), so the body is clipped
  away and only the head clears the bar.
- Same overlay tech as POC 2 (Direct2D → premultiplied WIC → `UpdateLayeredWindow`),
  click-through, topmost, non-activating, per-monitor-v2 DPI, reduce-motion aware.
- Peeks on launch, on left-click, and ambiently ~every 30 s. Right-click the icon
  for "Peek now", an "Ambient peeks" toggle, and Quit.
- **Measured: ~125 KB exe**, only system libs.

  ![peek character](../assets/peek-frame.png)

```powershell
pwsh src\TrayPeek\build.ps1
.\src\TrayPeek\out\TrayPeek.exe
```

This is the direction to reach for if you want **personality** (a mascot,
seasonal costumes, reactions to events) rather than the calm utility of the
nudge — closer to a desk-buddy than a status hint.

---

## 5½. ThorVG validation — real Lottie, end-to-end

The recommendation to use **ThorVG** for a native Lottie pipeline is no longer
theoretical — it's wired up and verified here against real `.json` Lotties.

ThorVG 1.0.5 is vendored via vcpkg (`thorvg:x64-windows-static`, MIT, ~hundreds KB
of code in a `/MT` exe). The render loop is tiny: `Animation::frame(f)` →
`SwCanvas::draw/sync` → a premultiplied **ARGB8888** buffer that maps **byte-for-byte**
onto both a Windows 32bpp DIB *and* `UpdateLayeredWindow`'s premultiplied BGRA —
no channel swizzle, no intermediate copy. Two apps prove the two surfaces:

### LottieView — a viewer to *see* the animations

A standalone window that renders any Lottie over a checkerboard/white/dark
backdrop, with cycle (`←/→/Space`), open (`O`), reload (`R`), background toggle
(`B`), and drag-drop. Useful for auditing assets before you ship them. **~899 KB exe.**

![LottieView rendering gears.json](../assets/lottie-frame.png)

```powershell
pwsh src\LottieView\build.ps1
.\src\LottieView\out\LottieView.exe assets\lottie\gears.json
```

### TrayLottiePeek — the nudge, now Lottie-driven

POC 2's fold trick (§4) fused with a real Lottie runtime: the square ThorVG canvas
is **sliced at the taskbar's top edge** (`ABM_GETTASKBARPOS`), and only the rows
above the fold are pushed through `UpdateLayeredWindow`, so the animation's **top
half peeks over the bar while its bottom half stays below the fold**. An
EaseOutBack rise → hold → EaseInCubic duck envelope drives the peek; the Lottie
loops on its own clock underneath. Click-through, topmost, reduce-motion aware.
**~890 KB exe.** Below is the actual top-half slice captured at mid-burst —
`confetti.json` bursting up over the fold, particles clipped at the fold line:

![TrayLottiePeek — confetti sliced at the fold](../assets/peek-split-frame.png)

```powershell
pwsh src\TrayLottiePeek\build.ps1
.\src\TrayLottiePeek\out\TrayLottiePeek.exe   # peeks on launch / left-click / ~30s ambient
```

Right-click the tray icon for **Peek now**, **Next animation** (cycles all 9
sample JSONs in `assets/lottie/`), an **Ambient** toggle, and **Quit**.

**Takeaway:** the same ThorVG ARGB frame feeds the viewer's GDI blit and the
overlay's layered present unchanged — exactly the shared pipeline §6 recommends.
For a tray *icon* you'd add the one remaining adapter (ARGB → `HICON` via
`CreateIconIndirect`) at ~10 FPS; the render half is identical.

### TrayLottieIcon — the Lottie *state-transition* tray icon

This closes the loop: the last adapter (`ARGB → HICON`) is wired up, so a Lottie
now drives the **actual notification-area icon**. The model is the PowerToys one —
**not a constant loop**. The icon rests on a static base; on a *state change*
(scan done, update ready, module toggled) it plays a short Lottie **once** as the
transition, then settles back. Each frame is ThorVG → composite-over-base →
`CreateIconIndirect` → `Shell_NotifyIcon(NIM_MODIFY)` at ~30 FPS for the ~1–2 s
the transition lasts (then the timer stops — zero idle cost). Old `HICON`s are
destroyed on every swap. Honors reduce-motion (skips straight to the end state).
**~893 KB exe.**

The decisive lesson is about **design, not tech** — at 16–32 px the animation
*content* makes or breaks it:

`done.json` — a clean **blue-idle → green-checkmark** morph. This is the ideal
"icon 1 → icon 2" transition and reads perfectly at icon size:

![TrayLottieIcon — done.json blue→green check, 12 frames @ 32px](../assets/trayicon-done-strip.png)

`confetti.json` (the "carnival") — mechanically identical, but **fine particle
systems turn to sub-pixel specks** at tray size; you mostly see the base dot.
Great for the *nudge* overlay above, wrong tool for a 32 px icon:

![TrayLottieIcon — confetti.json, 12 frames @ 32px (specks)](../assets/trayicon-confetti-strip.png)

```powershell
pwsh src\TrayLottieIcon\build.ps1
.\src\TrayLottieIcon\out\TrayLottieIcon.exe          # default: confetti ("carnival")
.\src\TrayLottieIcon\out\TrayLottieIcon.exe assets\lottie\done.json   # the standout
```

Left-click = simulate an event; right-click for **Trigger state change**,
**Next animation** (cycle all 9), an **Ambient demo** toggle, and **Quit**.

**Rule of thumb for tray icons:** bold, high-contrast, single-shape morphs with a
clear start/end state (check, toggle, badge, fill). Avoid scenes, particles, and
fine detail — save those for the nudge/peek surfaces where you have real pixels.

---

## 6. Recommendation &amp; next steps

1. **Lead with the nudge.** It's the high-fidelity, on-brand, low-effort win and
   matches DesktopGrass's calm-ambient design. POC 2 is the seed.
2. **Keep the animated icon as ambient status**, not the headline feature —
   pixel-author its frames; reach for **ThorVG** only if you want one Lottie
   runtime feeding both surfaces.
3. **If you adopt Lottie:** ✅ done here — `ThorVG SwCanvas → ARGB` feeds all
   three surfaces unchanged: LottieView (GDI blit), TrayLottiePeek
   (`UpdateLayeredWindow`), and TrayLottieIcon (`CreateIconIndirect → HICON`).
   The tray-icon path works; the gating factor is **animation design at 16–32 px**,
   not the runtime — favor bold single-shape morphs (e.g. `done.json`) and play
   them only on real state changes, never as a constant loop.
4. **Harden the nudge** across Win10/Win11 taskbar positions, multi-monitor,
   mixed DPI, and the overflow-hidden-icon case; consider the DComp path if it
   ever needs effects or a longer life.
5. **Always** gate motion on reduce-motion and suppress during full-screen/focus.
