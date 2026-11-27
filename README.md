# SmoothZoom

<p align="center">
  <strong>Ultra-lightweight, 60–144Hz GPU-Sharpened &amp; Lossless Desktop Zoom for Windows 10/11</strong><br/>
  Built specifically for crisp, buttery-smooth zooming in AI coding workspaces like <strong>OpenAI Codex</strong>, <strong>Google Antigravity</strong>, <strong>VS Code</strong>, <strong>Cursor</strong>, Electron apps, and browsers.
</p>

<p align="center">
  <strong>English</strong> | <a href="./README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <img alt="Platform" src="https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0ea5e9?style=flat-square"/>
  <img alt="Stack" src="https://img.shields.io/badge/C%2B%2B20-Win32%20%2B%20DXGI%20%2B%20D3D11-38bdf8?style=flat-square"/>
  <img alt="Idle CPU" src="https://img.shields.io/badge/Idle%20CPU-0.0%25-22c55e?style=flat-square"/>
  <img alt="Binary Size" src="https://img.shields.io/badge/Portable%20EXE-~1.8%20MB-64748b?style=flat-square"/>
  <img alt="License" src="https://img.shields.io/badge/License-MIT-blue?style=flat-square"/>
</p>

---

## Why SmoothZoom?

Modern AI coding and agent workspaces — such as **OpenAI Codex**, **Google Antigravity (反重力)**, **VS Code**, **Cursor**, and other Electron / Chromium desktop apps — disable native touchpad/pinch visual zoom, while their built-in `Ctrl + = / -` zoom triggers heavy 5–10 FPS DOM reflows. Meanwhile, standard Windows Magnifier either looks blurry (bilinear) or shows jagged pixel stairs (nearest-neighbor).

**SmoothZoom** solves this with a pure **C++20 + native Win32 + DXGI/D3D11** hybrid zoom engine:
- **In Codex, Antigravity, VS Code, Cursor & desktop apps**: Smooth 60–144Hz sub-pixel zoom powered by a **DXGI Desktop Duplication + D3D11 GPU Sharpening** pipeline (16-tap Anti-Ringing Catmull-Rom Bicubic + **AMD FidelityFX CAS**), delivering sharp, readable code and UI text without frame drops.
- **In Chrome, Edge, Firefox, PDF readers & Figma**: True **100% lossless native resolution** via Windows Synthetic Two-Finger Touch Pinch (`PT_TOUCH`) at 60–144Hz with automatic boundary ratcheting and zero top-left drift.
- **Zero-overhead & anti-cheat friendly**: ~1.8 MB single static `.exe`, **0.0% idle CPU/GPU**, no global keyboard hook, and automatic suspend/restore when games like **Apex Legends** are running (even in the background).

---

## Zoom Engine Tiers

| Mode / Backend | Target Apps | Frame Rate | Text Clarity | Notes |
| --- | --- | --- | --- | --- |
| **Lossless Touch Pinch (`PT_TOUCH`)** | Chrome, Edge, Firefox, Photos, PDF, Figma, Office | **60–144Hz** | **100% Native Vector** | Zero resolution loss; auto cursor restore after lift |
| **DXGI + D3D11 GPU Sharpening** *(Default Global)* | **Codex**, **Antigravity**, VS Code, Cursor, Desktop, Any App | **60–144Hz** | **Anti-Ringing Bicubic + FidelityFX CAS** | Sub-pixel smooth, zero cursor jitter, 1-click toggle off to free all VRAM |
| **Windows Magnification API** *(Lightweight Fallback)* | Any App / Desktop | **60–144Hz** | Crisp / Bilinear | Ultra-low VRAM, native OS cursor hit-testing, least-squares cursor stabilization |
| **In-App Stepped Vector Zoom** *(Opt-in)* | Electron / IDEs / JetBrains / WeChat | Stepped | **100% Native Vector** | Optional tray toggle (`Ctrl+=/−` & `Ctrl+Wheel`), off by default for smoothness |

---

## Key Features

- **One-Click DXGI + D3D11 GPU Sharpening Toggle**:
  - Two-pass HLSL shader (`16-tap Anti-Ringing Catmull-Rom` + `AMD FidelityFX CAS`) with 4 sharpening presets (`Off 0.00`, `Soft 0.45`, `Balanced 0.75`, `Strong 1.00`).
  - Uses `DirectComposition` + `WDA_EXCLUDEFROMCAPTURE` click-through overlay (zero mirror feedback).
  - Uncheck **Enable DXGI + D3D11 GPU Sharpening Backend** in the tray menu anytime to tear down D3D11/VRAM resources immediately and use native Magnification API.
- **Customizable Trigger Keys (Including Mouse Side Buttons)**:
  - Presets: `Ctrl + Alt + Wheel` (default), `Mouse Side 1 (Back) + Wheel`, `Mouse Side 2 (Forward) + Wheel`, `Alt`, `Win`, `Ctrl + Win`, `Ctrl + Shift`.
  - Built-in **Custom Trigger Key Recorder** supporting any keyboard combo or mouse side button. Smart tap-vs-hold replays normal Back/Forward clicks when tapped without scrolling.
- **4 Viewport Follow Modes**:
  - `Proportional` (cursor-anchored macOS style), `Centered`, `Edge Push`, and **`Fixed` (Disable Follow — stationary viewport anchored at wheel position)**.
- **Full-Chain Anti-Jitter & Stability**:
  - Mechanical wheel switch bounce & reverse-glitch debouncer (`Off` / `Balanced` / `Strong`), optical mouse deadzone, and zero synthetic keyboard spam during `Ctrl + Alt + Wheel`.
- **Anti-Cheat-Safe Game/App Auto-Disable (Foreground & Background)**:
  - Pre-configured for **Apex Legends** (`r5apex.exe`, `r5apex_dx12.exe`), CS2, Valorant, PUBG, Overwatch, Genshin Impact, and more — fully customizable via a native Win32 manager dialog (pick running apps, type process names, or browse `.exe`).
  - Uses `CreateToolhelp32Snapshot` only (**never calls `OpenProcess`** on game processes). Completely unloads `WH_MOUSE_LL` and hotkeys while listed games run (even minimized/background), then auto-restores within 2s after exit.
- **Bilingual UI (English Default / 简体中文)**:
  - Switch live between `English` and `简体中文` directly from the tray menu without restarting.

---

## Quick Start

1. Download **`SmoothZoom-v1.6.0-win64-portable.zip`** from the [Releases](../../releases) page and extract it anywhere.
2. Double-click **`SmoothZoom.exe`** (a sky-blue magnifier icon appears in the system tray; `config.ini` is auto-generated on first launch).
3. **Default Controls**:
   - `Ctrl + Alt + Mouse Wheel`: Smoothly zoom in/out anchored at the cursor.
   - `Ctrl + Alt + 0` (or left-click the green tray icon): Smoothly reset to `1.0x`.
   - `Ctrl + Alt + =` / `Ctrl + Alt + -`: Keyboard zoom in/out.
   - Right-click the tray icon to switch backends, follow modes, triggers, sharpening strength, auto-disable game list, or language (`Language` -> `English` / `简体中文`).

> **Note on Windows SmartScreen / Antivirus**: SmoothZoom is unsigned open-source software and installs a low-level mouse hook (`WH_MOUSE_LL`) for wheel capture. Windows SmartScreen may show a warning on first run. All official release binaries are built transparently from this repository's source via **GitHub Actions** with matching `SHA256SUMS.txt` checksums, or you can compile it locally in under 15 seconds.

---

## Build from Source (Windows + MinGW-w64 + CMake + Ninja)

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure -V
```

---

## Project Structure

```text
SmoothZoom/
├── CMakeLists.txt
├── config.ini.example
├── LICENSE
├── resources/
│   ├── app.ico                          # Multi-size (16/32/48/256px) Explorer & Taskbar icon
│   ├── app.manifest                     # Per-Monitor V2 DPI Awareness manifest
│   └── app.rc                           # Embedded icon, manifest, and version metadata
├── src/
│   ├── main.cpp                         # Entry point, DPI awareness, single-instance guard, crash reset
│   ├── core/
│   │   ├── types.hpp                    # Shared geometry, trigger bindings, and enums
│   │   ├── config.hpp / .cpp            # Atomic UTF-8 INI config store & validation
│   │   ├── logger.hpp / .cpp            # Thread-safe rotating file logger
│   │   └── process_watcher.hpp / .cpp   # Anti-cheat-safe Toolhelp32 process watcher
│   ├── zoom/
│   │   ├── zoom_controller.hpp / .cpp   # Pure log-zoom kinematics & Mag API cursor stabilizer
│   │   ├── pinch_controller.hpp / .cpp  # Lossless two-finger touch pinch state machine & ratcheting
│   │   ├── app_zoom_controller.hpp/.cpp # Optional stepped vector zoom rate limiter
│   │   ├── window_target.hpp / .cpp     # Cursor target inspection & hybrid routing resolver
│   │   ├── display_info.hpp / .cpp      # Multi-monitor virtual desktop metrics
│   │   ├── dxgi_gpu_backend.hpp / .cpp  # DXGI Duplication + DirectComposition + D3D11 Bicubic/CAS
│   │   ├── magnification_backend.hpp/.cpp # Dynamic Magnification.dll backend
│   │   ├── touch_pinch_backend.hpp/.cpp # Synthetic PT_TOUCH pointer injection backend
│   │   ├── app_zoom_backend.hpp / .cpp  # Atomic modifier-isolated in-app zoom dispatcher
│   │   └── zoom_engine.hpp / .cpp       # Single VSync render thread & 0% CPU idle sleep
│   ├── input/
│   │   ├── wheel_debouncer.hpp / .cpp   # Arrival-time mechanical wheel & glitch debouncer
│   │   └── input_hook.hpp / .cpp        # Lightweight WH_MOUSE_LL hook with side-button tap/hold
│   └── app/
│       ├── single_instance.hpp          # Named mutex single-instance guard
│       └── tray_app.hpp / .cpp          # Native Win32 bilingual tray UI & modal manager dialogs
└── tests/
    └── test_core.cpp                    # Automated CTest core suite
```

---

## Keywords / Use Cases

`Codex` · `OpenAI Codex` · `Antigravity` · `Google Antigravity` · `反重力` · `VS Code` · `Cursor` · `Electron Zoom` · `Windows Smooth Zoom` · `DXGI Desktop Duplication` · `D3D11` · `FidelityFX CAS` · `Catmull-Rom` · `Win32 Magnifier` · `Lossless Pinch`

## License

[MIT License](./LICENSE)
