# AGENTS.md — WinRings Engineering Guide

Pure native C++17 (`x64`, static `/MT` CRT, zero `.NET`/CLR) **Windows 11 Radial Switcher & Gesture Launcher** (`WinRingsHost.exe`, `WinRingsShell.dll`, `WinRingsSetup.exe`).

---

## Core Engineering Methodology & Invariants

1. **Pure logic first, Win32 wiring second:** Put geometry, hit-testing, theme material math, search ranking, slot matching, config parsing, and safety state machines into header-only `src/shared/*.h`. Cover every new algorithm in `tests/WinRingsTests.cpp` before wiring `src/shell/`, `src/host/`, or `src/setup/`.
2. **Single visual source of truth:** All surface textures (`TaskbarGlass`, `PureMatte`), arbitrary surface/accent colors, slider curves (`glassLevel`, `lightDarkMode`), strokes, and 3D glass bezel tokens live in `src/shared/RingThemeEngine.h` and drive the live `RingOverlay` directly (including the real `RingOverlay` aligned over the reserved stage inside `SettingsWindow`).
3. **Preserve native antialiased glass & 3D edges:** `TaskbarGlass` renders via `AcrylicBackdrop` (`Windows::UI::Composition` `HostBackdropBrush` + antialiased DXGI alpha mask) and `PureMatte` renders via Direct2D + DirectComposition (`MatteDComp`) on the single `WinRings.Overlay.v1` HWND, framed with flush `1 px` 3D glass bevel gradients.
4. **Zero-Injection Standalone Architecture (Shell-Agnostic):** `WinRingsHost.exe` hosts `WinRingsShell.dll` directly in-process via `WinRingsApi::StartStandalone` on a dedicated `THREAD_PRIORITY_ABOVE_NORMAL` UI/hook thread — zero `explorer.exe` injection, zero `CreateRemoteThread`, 100% compatible with both stock Windows `explorer.exe` and replacement shells such as **WinRust**. Keep the Tray icon & on-demand Handy-style Settings window (`SettingsWindow.cpp`, created on open and destroyed/trimmed to 0% GPU on close) on the main host thread. Keep `WinRingsShell.dll` scoped strictly to the Radial Switcher (exports only `WinRings_GetApi` and `WinRings_RunPreview`). Validate changes via `Test-WinRingsProduct.ps1` and `Test-WinRingsLifecycle.ps1`.
5. **Compiler & native binary bar:** Compile all targets clean with `/std:c++17 /W4 /WX /MT /guard:cf` and maintain zero `.NET`/CLR imports.

---

## Standard Development & Verification Loop

Execute steps in order; do not report work complete until every required gate prints its pass sentinel:

1. **Pure logic & unit tests:** Update `src/shared/*.h` and add deterministic assertions in `tests/WinRingsTests.cpp`.
2. **Runtime implementation:** Wire shell, host, or setup changes under `src/`.
3. **Build all 4 targets:**
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\tools\Build-WinRings.ps1
   ```
   Done when output ends with `Build-WinRings: SUCCEEDED` (zero `/W4 /WX` warnings/errors).
4. **Non-injecting product gate:**
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\tools\Test-WinRingsProduct.ps1
   ```
   Done when output prints `Test-WinRingsProduct: ALL CHECKS PASSED` (verifies x64 PE headers, zero CLR imports, DLL exports, `--version`, `WinRingsAbiProbe: OK`, and `WinRingsTests: ALL PASSED`).
5. **Safe UI & preview verification (no Explorer injection):**
   - `.\build\stage\WinRings\WinRingsHost.exe --preview`
   - `.\build\stage\WinRings\WinRingsHost.exe --open` (and `--exit` to exit cleanly)
6. **Standalone lifecycle test:**
   - `powershell -ExecutionPolicy Bypass -File .\tools\Test-WinRingsLifecycle.ps1`
   - `.\build\stage\WinRingsSetup\WinRingsSetup.exe --install --silent`

---

## Context Pointers (Read On Demand by Task Domain)

- **`docs/ARCHITECTURE.md`** — Consult when modifying process boundaries, combined standalone `WinRingsHost.exe` (in-process `WinRingsShell.dll` via `StartStandalone` + tray + on-demand `SettingsWindow.cpp`), `WinRingsDeltaIpc.h` / `WinRingsApi.h`, `RuntimePerfMath.h`, `SlotModel`, `WindowTracker`, `AppIndex`, `DwmThumbPool`, or decomposing `RingOverlay.cpp`.
- **`docs/VISUAL_SYSTEM.md`** — Consult when changing `SurfaceTexture` (`TaskbarGlass`, `PureMatte`), `AcrylicBackdrop` (`dwmcore` `HostBackdropBrush`), `MatteDComp`, 3D glass rims, `RingThemeEngine.h`, or frosted noise texture.
- **`docs/INTERACTION_AND_MATH.md`** — Consult when modifying `TriggerModel.h` / `InputEngine` triggers, solo modifier masking, click-vs-drag behavior, `RadialMath.h` geometry/corridors, OLE drag-and-drop (`DropTarget`), spring-loaded hover-to-open, drag-to-reorder, Explorer folder/Recycle Bin matching (`SlotMatching.h`), or 4-tier app search (`SearchMatch.h`).
- **`docs/BUILDING_AND_TESTING.md`** — Consult when changing compiler flags/libraries, adding `.cpp` files to `Build-WinRings.ps1`, changing DLL exports/ABI, updating installer payloads, or reading `%APPDATA%\WinRings\shell_diag.log`.
- **`docs/ROADMAP_AND_IDEAS.md`** — Consult when designing WinRings v4.1+ enhancements, proposing new ring interactions, or planning structural refactors.
