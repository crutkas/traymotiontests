# TrayMotion

An exploration of **motion for Windows system-tray apps** — what you can actually
do with animation in and around the notification area, and two small runnable
proofs-of-concept.

Design north star (borrowed from [DesktopGrass](https://github.com/crutkas/DesktopGrass)):
**passive, calm, ambient** motion — a gentle *nudge*, never an engagement loop —
and **drop-and-run** binaries where practical.

## Two directions

1. **Animated tray icon** — animating the notification-area icon itself by
   swapping `HICON` frames via `Shell_NotifyIcon(NIM_MODIFY)`. Includes whether a
   Lottie-style vector runtime can drive those frames.
2. **Tray "nudge"** — a DesktopGrass-style small, click-through, topmost overlay
   that pops up *where the system tray is* and plays a brief calm animation, as an
   alternative to (or companion of) animating the 16×16 icon.

## Layout

| Path | What |
| --- | --- |
| [`docs/report.md`](docs/report.md) | The full written report + recommendations |
| [`docs/research/`](docs/research) | Raw research notes feeding the report |
| [`src/TrayIconAnim/`](src/TrayIconAnim) | POC 1 — animated tray icon |
| [`src/TrayNudge/`](src/TrayNudge) | POC 2 — tray-anchored nudge overlay |
| [`src/TrayPeek/`](src/TrayPeek) | POC 3 — playful character that peeks over the taskbar |
| [`src/LottieView/`](src/LottieView) | Lottie viewer — render real `.json` Lotties via ThorVG (drag-drop / cycle) |
| [`src/TrayLottiePeek/`](src/TrayLottiePeek) | Lottie "peek" — a Lottie sliced at the taskbar fold so its top half peeks over |
| [`src/TrayLottieIcon/`](src/TrayLottieIcon) | Lottie **state-transition tray icon** — plays a Lottie once on a state change, then rests (PowerToys-style) |
| [`assets/lottie/`](assets/lottie) | Sample Lottie JSONs for testing (from Samsung/rlottie) |

> The two ThorVG apps (`LottieView`, `TrayLottiePeek`) need the **ThorVG** static
> lib, vendored via vcpkg (`vcpkg install thorvg:x64-windows-static`). Each has a
> `build.ps1` that locates vcpkg + MSVC and produces a self-contained `/MT` exe.

See [`docs/report.md`](docs/report.md) for findings, the Lottie-runtime
comparison, the icon-vs-nudge trade-off, and how to run each POC.
