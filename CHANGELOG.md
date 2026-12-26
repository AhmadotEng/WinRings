# Changelog

All notable changes to **WinRings** are documented in this file.

## [v5.0] - 2026-12-26 (Release 5.0 — Zero-Injection Standalone Architecture, One-Click GitHub Updater, Instant On-Demand Settings, Performance Overhaul & Unified Typography)

### Major Architecture Changes
- **Zero-Injection Standalone Engine (`src/host/WinRingsHost.cpp`, `src/shell/ShellController.h/.cpp`, `src/shell/DllMain.cpp`, `src/shared/WinRingsApi.h`):**
  - Replaced `explorer.exe` DLL injection (`CreateRemoteThread`) with direct in-process hosting via `WinRingsApi::StartStandalone(hostWindow)` on a dedicated `THREAD_PRIORITY_ABOVE_NORMAL` UI/hook thread.
  - 100% compatible with both stock Windows `explorer.exe` and custom replacement shells such as **WinRust** — survives shell restarts and updates cleanly with zero Explorer restart.
  - Deleted legacy injection/safety-lock code (`src/shared/CrashGuard.h`, `WINRINGS_CMD_REATTACH`, `WINRINGS_HOST_CTRL_RESET_SAFETY`, `WINRINGS_HOST_STATUS_INJECTING`, `WINRINGS_HOST_STATUS_SAFETY_DISABLED`, and `--reset-safety`).
  - Updated Tray menu (`Reload Config`), version strings, and `Test-WinRingsLifecycle.ps1` to verify zero injection into `explorer.exe`.

### Features Added
- **One-Click GitHub Releases Updater (`src/shared/UpdateCheckMath.h`, `src/host/SettingsWindow.cpp`, `tools/Build-WinRings.ps1`):**
  - Clickable **`Check for updates • v5.0`** footer link (plus **`Check for Updates`** in the tray menu) that performs strictly click-only asynchronous checks against `https://api.github.com/repos/AhmadotEng/WinRings/releases/latest` — zero background polling, zero timers, zero resident updater thread, and `/DELAYLOAD:winhttp.dll`.
  - Normalizes SemVer tags (`v5.0 == 5.0.0.0`), rejects untrusted HTTPS hosts/redirects (allows only `github.com` / `*.githubusercontent.com`), validates byte length and `MZ` PE header signature, streams **`Downloading XX%…`** progress to `%TEMP%\WinRingsUpdate\WinRingsSetup.exe`, and launches `WinRingsSetup.exe --install --silent` preserving current Startup and Desktop shortcut preferences.
  - Cancels in-flight checks/downloads safely via an atomic generation token if Settings closes mid-request.
- **Live Open-Ring Window Sync & Settings Ring Visibility (`src/shared/RuntimePerfMath.h`, `src/shell/WindowTracker.h/.cpp`, `src/shell/RingOverlay.h/.cpp`, `src/shell/ShellController.cpp`):**
  - Replaced `RegisterShellHookWindow` with kernel-native `SetWinEventHook`: always-on lightweight `EVENT_SYSTEM_FOREGROUND` plus on-demand lifecycle hooks (`MINIMIZE`, `DESTROY..HIDE`, `NAMECHANGE`, `CLOAKED..UNCLOAKED`) armed strictly while the Ring is open or during the `3.5 s` post-launch foreground promotion window (`~0%` idle CPU).
  - Debounced `90 ms` `RingOverlay::SyncLiveSlots` updates open/closed apps live without interrupting drags, reorders, Orbital Mini-Menu, or context popups (`ShouldRunLiveSlotRefresh`).
  - `IsIgnoredShellWindowClass` filters Windows shell chrome, internal WinRings overlays, and `WinRust*` replacement shells while explicitly keeping `WinRings.SettingsWindow.v1` visible and switchable on the Ring.

### Performance Improvements
- **Dedicated `TIME_CRITICAL` Input Hook Thread + EcoQoS Opt-Out (`src/shell/ShellController.cpp`, `src/host/WinRingsHost.cpp`, `src/shell/RingOverlay.h/.cpp`):**
  - Isolated `WH_MOUSE_LL` / `WH_KEYBOARD_LL` onto a dedicated `THREAD_PRIORITY_TIME_CRITICAL` thread reading an `SRWLOCK`-guarded `RingOverlay::InputStateSnapshot` (`Is*Fast()`), with zero D3D/D2D/DWM/COM/disk work on the hook thread.
  - Opted out of Windows 11 `ProcessPowerThrottling` (EcoQoS / E-core background throttling) and elevated `WinRingsHost.exe` to `ABOVE_NORMAL_PRIORITY_CLASS`, eliminating hook freezes completely.
- **Instant App Switching (`src/shell/WindowTracker.cpp`):**
  - Removed blocking `AttachThreadInput` and synchronous `SetWindowPos(HWND_TOP)` from `ActivateWindow`, using `SetForegroundWindow` with a lightweight `0xE8` unlock tap when needed (`chrome`: `43.76 ms → 0.28 ms`, `yapfast`: `4.79 ms → 0.12 ms`).
- **Async Non-Blocking `Downloads` & Recycle Bin (`src/shell/SlotModel.h/.cpp`):**
  - Added `PrefetchPinnedFoldersAsync` with thread-local WIC `WICBitmapCacheOnLoad` icons and stale-while-revalidate refresh (`Downloads` first hover: `58.07 ms → 4.96 ms`, warm `2.37 ms`).
- **Pooled `DwmThumbPool` Reuse (`src/shell/DwmThumbPool.h/.cpp`):**
  - Reuses hidden tool HWNDs (`Prewarm(3)`) across hover transitions while immediately unregistering `HTHUMBNAIL` and hiding on `HideCard`/`HideAll` (`running-app hover: 4.4–9.2 ms → 2.97–3.77 ms`, zero background DWM compositing).
- **Display-Matched Smooth Animations (`src/shared/RuntimePerfMath.h`, `src/shell/RingOverlay.cpp`, `tools/Build-WinRings.ps1`):**
  - Added `ComputeAnimTimerIntervalMs` (`6 ms` on 165 Hz displays) + dt-normalized `ComputeExpSmoothingAlpha` + scoped `timeBeginPeriod(1)` active strictly during animation (`winmm.lib`).
- **Instant On-Demand Software Direct2D Settings Window (`src/host/SettingsWindow.cpp`, `tools/Build-WinRings.ps1`):**
  - Replaced `D3D11CreateDevice` / DXGI swap chain with on-demand software `ID2D1HwndRenderTarget` (`D2D1_PRESENT_OPTIONS_IMMEDIATELY`), painted Frame 0 before `ShowWindow()`, dropped `d3d11.lib` / `dxgi.lib`, and added `/DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll /DELAYLOAD:comdlg32.dll /DELAYLOAD:winhttp.dll` (`cold open: 183.4 ms → 17.10 ms`, `warm open: 36.69 ms → 11.50 ms`, `0%` GPU and destroyed when closed).
- **20×–40× Faster Settings Tab Switching & Live Toggle Response (`src/shared/WinRingsDeltaIpc.h`, `src/host/WinRingsHost.cpp`, `src/shell/ShellController.cpp`, `src/host/SettingsWindow.cpp`):**
  - Added non-blocking in-process `PostMessageW(WINRINGS_MSG_DELTA_ASYNC)` with batch coalescing (`CoalesceDeltaPacket`, preserving `ReloadFromDisk` / `FlushSaveToDisk` barriers).
  - Reused a single `ID2D1SolidColorBrush` across Settings paints, cached footer `IDWriteTextLayout` widths across `WM_MOUSEMOVE`, and flushed UI changes immediately with `InvalidateNow()`.
  - Verified live: `General → Appearance` **`539.9 ms → 25.1 ms` (21×)**, `SMenu` profile click **`522.1 ms → 24.1 ms` (22×)**, `Paused → Active` **`1037.1 ms → 24.8 ms` (42×)**.

### Bug Fixes
- **Fixed Cross-Thread `WM_COPYDATA` ↔ `GetWindowTextW` Deadlock & Lingering Ring Preview (`src/shell/WindowTracker.cpp`, `src/shared/SettingsLayoutMath.h`, `src/host/SettingsWindow.cpp`, `src/shell/ShellController.cpp`):**
  - Replaced `GetWindowTextLengthW`/`GetWindowTextW` with `InternalGetWindowText` and skipped `WM_GETICON` for same-process windows so enumerating Settings never deadlocks the host thread during `PreviewLiveRing`.
  - Added `previewMayBeOpen` / `ShouldSendLivePreviewHide` and blocked `PreviewLiveRing` show while paused, eliminating stuck ring overlays after rapid tab switches (`0/10` stuck on stress test).
- **Unified Settings Typography, Sentence Case & Text-Only Footer (`src/host/SettingsWindow.cpp`):**
  - Removed rounded button boxes/borders from footer controls (`Active`/`Paused`, `Check for updates`) so all footer items match `v5.0` intensity (`#848490`) with clean text-only hover highlight (`#ECECF4`).
  - Pixel-leveled top-left tab headers (**`Shortcuts`**, **`Surface texture`**, **`Default` / `SMenu`**) to the exact same font (`12pt` SemiBold), color (`#B8BAC6`), and rect (`x = 180, y = 14..36`) and right-stage headers (**`PIP window preview`**, **`Live ring · <Profile>`**) to `x = 494, y = 22..42`, with consistent sentence case and right-aligned slider percentages across all tabs.

### Tests
- Added `TestRuntimePerfAndStandaloneMath()` and `TestUpdateCheckMath()` (including `CoalesceDeltaPacket` ordering/barriers and `ShouldSendLivePreviewHide`) to `tests/WinRingsTests.cpp`.

---

## [v4.2] - 2026-12-20 (Release 4.2 — Orbital Mini-Ring Context Menu, Click-to-Hide, PIP Hover Zoom, MSIX AUMID Pinning, Fast Installer & Single-HWND Glass Cleanup)

### Issues & Bug Fixes
- **MSIX / Microsoft Store App Pinning & Missing Icons After Auto-Updates (`src/shell/WindowTracker.h/.cpp`, `src/shell/SlotModel.cpp`, `src/shared/SlotMatching.h`, `src/shell/AppIndex.h/.cpp`):**
  - *Before:* Pinning a running MSIX/Store app (such as Codex or Snipping Tool) saved its versioned `WindowsApps\<Pkg>_<Version>\...\.exe` path, turning the icon into a single-letter fallback (`C`) and breaking launch whenever Windows updated the app.
  - *After:* Extracts stable AUMIDs via `GetApplicationUserModelId` (`TryGetProcessAumid`) and saves pins as `shell:AppsFolder\<AUMID>` (`PreferredPinTargetForRunningApp`), auto-matches legacy `WindowsApps\` paths by PackageFamilyName (`ExtractWindowsAppsPackageFamilyFromPath`, `ResolveAumidForPackageFamily`, `DoesPinnedMsixMatchRunningAumid`), loads crisp icons directly from `shell:AppsFolder`, and resolves friendly names via `AppIndex::FindFriendlyNameForAumid`.
- **Profile & Pin Sync Between Ring and Settings (`src/shared/WinRingsApi.h`, `src/shared/WinRingsDeltaIpc.h`, `src/shell/ShellController.cpp`, `src/host/WinRingsHost.cpp`, `src/host/SettingsWindow.h/.cpp`):**
  - Fixed pins added, unpinned, or hidden on the Ring failing to persist across restarts or appear in an open Settings window by broadcasting `WINRINGS_DLL_STATUS_CONFIG_CHANGED` and merging on-disk updates cleanly via `SyncFromDisk()` / `MergeExternalConfigIntoSettings()`.
- **Clicking WinRings Icon Failed to Open Settings & Startup Lag (`src/host/WinRingsHost.cpp`, `src/host/WinRingsHost.rc`, `src/host/winrings_app.ico`, `src/shared/SettingsLayoutMath.h`, `src/shell/AppIndex.cpp`, `src/shell/WindowTracker.cpp`):**
  - Duplicate non-headless `WinRingsHost.exe` launches now forward straight to Settings (`ShouldForwardDuplicateHostLaunchToSettings`).
  - Embedded a native `winrings_app.ico` application icon resource into `WinRingsHost.exe`.
  - Eliminated UI stalls with executable friendly-name caching (`s_verNameCache`), bounded icon caches (`256` entries), and a `10 s` icon-miss TTL (`m_iconMissUntil`).
- **First-Launch & Settings Windows Opening Behind Foreground Apps (`src/shared/WindowVisibilityMath.h`, `src/shell/SlotModel.cpp`, `src/shell/WindowTracker.h/.cpp`):**
  - Added `AllowSetForegroundWindow` on launched PIDs and a 3.5-second `ArmLaunchForegroundPromotion()` / `ShouldPromoteNewlyCreatedWindowToForeground()` guard on `EVENT_OBJECT_SHOW` so newly opened windows always surface to the front.
- **PIP Hover Scaling & Z-Order Glitches (`src/shared/PipLayoutMath.h`, `src/shell/DwmThumbPool.h/.cpp`, `src/shell/RingOverlay.cpp`):**
  - Fixed hovered PIP thumbnails scaling smaller than their base preview or clipping behind neighboring cards (`ComputePipHoverExpandedRects`, `DwmThumbPool::ShowCard(..., bringToTop)`).
- **Inner-Ring Sector Clicking & Missing Center Idle Dot (`src/shared/MouseSafetyMath.h`, `src/shell/RingOverlay.cpp`):**
  - Restored full-interior ring disk clicking (`dist <= outerRadius + 2 DIP`) so clicking highlighted inner sector wedges activates the highlighted slot and center clicks work reliably, while keeping everything outside `outerRadius` strictly click-through.
  - Restored the minimal `3.0 DIP` center idle dot (`tc.idleDotColor`) when no label or search pill is shown.
- **Downloads / Folder Arc Icon Sizing, Framed `.zip` Icons & Scroll Order (`src/shared/IconScaleMath.h`, `src/shared/RadialMath.h`, `src/shell/SlotModel.cpp`, `src/shell/WindowTracker.cpp`, `src/shell/RingOverlay.cpp`):**
  - Added `DetectFramedCenteredIconCrop()` / `DetectPaddedOrFramedIconCrop()` to strip Windows' framed legacy-icon moat around `.zip` and legacy file icons.
  - Matched arc icon sizing to the main ring (`geom.iconSize * 0.92 * kIdleSlotScale`), mixed folders sequentially with files (newest to oldest), anchored a 6-icon arc directly adjacent to the cursor (`startAtBaseAngle = true`), and added mouse-wheel scrolling up to 64 items with lazy icon loading.
- **Installer 20-Second Freeze During Silent Updates (`src/setup/WinRingsSetup.cpp`):**
  - Replaced blocking `SendMessageTimeoutW` / redundant `--exit` child spawns with non-blocking `PostMessageW` and renamed locked `WinRingsShell.dll` to `.old` while Explorer remains alive so extraction, registry updates, and shortcuts finish before a single fast Explorer refresh.

### Features Added
- **Native In-Overlay Orbital Mini-Ring Context Menu (`src/shared/OrbitalMenuMath.h`, `src/shell/RingOverlay.h/.cpp`, `src/shell/ContextFlyout.h/.cpp`):**
  - Right-clicking any ring icon opens a radial **Orbital Mini-Ring** directly around that icon for minimal mouse travel, shrinking the icon into a gapless inner halo, smoothly shifting neighboring icons aside, masking underlying ring lines with a high-opacity theme-matched ring, supporting directional proximity hover and instant right-click switching between icons, and using radial ring-avoiding placement (`ComputeContextFlyoutOriginPx`) for the center-menu flyout.
- **Click Top App to Hide (`src/shared/WindowVisibilityMath.h`, `src/shell/WindowTracker.h/.cpp`, `src/shell/RingOverlay.cpp`):**
  - Clicking an already-unobstructed top-layer app (`IsWindowUnobstructedOnTopLayer`, `ResolveRunningWindowClickAction`) toggles it minimized/hidden (`Shift+Click` still forces activation).
- **Configurable PIP Expand-on-Hover (`src/shared/PipLayoutMath.h`, `src/shell/RingOverlay.cpp`):**
  - Hovering any PIP window preview card smoothly expands it by the configured hover zoom multiplier (`105%–150%`, default `125%`) and raises it above neighboring thumbnails.

### Settings & UI
- **General Tab → Options (`src/host/SettingsWindow.cpp`, `src/shared/WinRingsConfig.h/.cpp`, `src/shared/WinRingsDeltaIpc.h`):** Added **`Click Top App to Hide`** (`clickActiveAppToMinimize`, default on).
- **General Tab → PIP Window Size Stage:** Added **`Expand on Hover`** toggle (`pipHoverZoomEnabled`, default on) and **`105%–150%` Hover Zoom slider** (`pipHoverZoomScale`, default `125%`) with a live 1:1 hover-size preview badge (`Hover 125% · 240×160`).
- **Appearance Tab → Surface Texture:** Streamlined from 3 cards to **2 wider, balanced cards** — **`Taskbar Glass`** (`Host Blur`, new default) and **`Matte Tint`** (`Zero Blur`).

### Removed & Architecture Cleanup
- **Removed `A4S Acrylic` Texture, Dual-HWND WCA Backdrop & Desktop Edge-Sampling Engine:**
  - Deleted `src/shared/RingOutlineMath.h` (411 lines) and `TestRingOutlineMath()`.
  - Removed `SurfaceTexture::A4SAcrylic`, `RingTheme::A4S` (renamed to `RingTheme::Default`), `WcaDualHwnd`, `WinRings.WcaBackdrop.v1`, `WcaBackdropWndProc`, `CreateWcaBackdropWindow`, `DestroyWcaBackdropWindow`, `UpdateWcaMaterial`, `UpdateWcaRegion`, the 20 Hz `BitBlt` background-sampling timer (`kBgSampleTimerId`, `RefreshOutlineBackgroundSamples`), all 6 polar/arc outline & bridge bitmap brushes, `edgeBridgeColor`, and `sealWcaRoundedRect` — removing `>1,800` lines of code and shrinking `WinRingsShell.dll` from `973,312` B to `928,256` B (`−45 KB`) and `WinRingsSetup.exe` from `1,147,904` B to `1,127,936` B (`−20 KB`).
  - Legacy `config.json` files specifying `"surfaceTexture": "A4SAcrylic"` or `"A4S"` auto-migrate cleanly to `TaskbarGlass` on load.
- **Removed Top Open-Windows List on Slot Right-Click:** Replaced by streamlined per-icon actions in the Orbital Mini-Ring.

---

## [v4.1.0] - 2026-12-02 (Release 4.1 — Curved PIP Previews, Crisp High-DPI Icons, Redesigned General Tab & Native LZMS Installer)

### Added
- **Concentric Curved Multi-Window PIP Previews (`src/shared/PipLayoutMath.h`, `src/shell/DwmThumbPool.h/.cpp`):** On-demand `DwmThumbPool` (zero idle HWNDs), exact radial center-line alignment (`Ring Center -> Hovered Icon -> PIP Center`), symmetric curved fan for 2–9 windows at `14 DIP` clearance, and a top-right close (`×`) button on every preview card.
- **Crisp High-DPI Icon Pipeline (`src/shared/IconScaleMath.h`, `src/shell/WindowTracker.cpp`, `src/shell/RingOverlay.cpp`):** `128×128` `IShellItemImageFactory` / `256×256` `SHIL_JUMBO` extraction, top-left legacy icon crop detection, multi-frame `.ico` best-resolution selection, Direct2D `HIGH_QUALITY_CUBIC` rendering, and physical pixel snapping.
- **Redesigned General Tab (`src/host/SettingsWindow.cpp`):** Two-column layout with Shortcuts + hover conflict badges, Active Behavior `Hold | Toggle` switch, Options card, and live 1:1 DIP PIP Window Size preview (`70%–150%` slider).
- **Modern Native Windows Installer (`src/setup/WinRingsSetup.cpp`, `src/shared/SetupPlanMath.h`):** Per-Monitor V2 Direct2D dark Fluent UI, native LZMS payload compression with SHA-256 verification, standard `%LOCALAPPDATA%\Programs\WinRings` install path, legacy `v1.0.0.0` cleanup, and self-deleting uninstaller.

### Bug Fixes
- Fixed off-ring mouse stealing across Windows builds with hardware `VK_RBUTTON` chord verification, strict geometric hit-testing (`src/shared/MouseSafetyMath.h`), and resolved the `WM_LBUTTONUP` / `WM_CAPTURECHANGED` capture race that dropped icon clicks.
- Fixed stale/blank PIP previews, hover-zoom self-clipping, bottom-of-screen clipping, and sliced icons during drag-to-reorder.

---

## [v4.0.0] - 2026-11-26 (Release 4.0 — Unified Native App, Rebuilt Handy-Style Settings UI & Cross-Process Hit-Region Engine)

### Added & Redesigned
- **Single Combined `WinRingsHost.exe` Architecture (Zero Separate Helper App):** Merged the resident Tray icon and Settings UI directly into `WinRingsHost.exe` (`src/host/SettingsWindow.h/.cpp`, `src/host/WinRingsHost.cpp`), deleting `src/tools/` (`WinRingsTools.exe`, `TrayApp.h/.cpp`) and simplifying `WinRingsSetup.exe` to embed and verify just **2 runtime binaries** (`WinRingsHost.exe` + `WinRingsShell.dll`) while automatically cleaning up legacy `WinRingsTools.exe` / `WinRingsTray` Startup entries.
- **Rebuilt Handy-Style Native Direct2D Settings Window (`src/host/SettingsWindow.cpp`, `src/shared/SettingsLayoutMath.h`):**
  - **Custom WinRings Sticker Logo & Blue Twin-Ring Tray Icon:** Replaced the old single-dot tray icon with interlocking gradient-blue twin rings (`CreateWinRingsTrayIcon`) and embedded the crisp vector-style `winrings_logo.png` sticker wordmark (`RT_RCDATA 201`, loaded via WIC into Direct2D on open and released on close).
  - **Clean 3-Tab Sidebar (`General`, `Appearance`, `Profiles`):** Neutral dark-gray selection pills, standard artist-palette icon on **Appearance**, and a **unified expandable `Profiles` sidebar container** that stays hidden at rest, highlights cleanly on hover without flicker (`hoverProfilesCard`), wraps `default`, `SMenu`, and newly created profiles dynamically in one card (`ComputeUnifiedProfilesCardBottomDip`), and reveals dull-until-near **`+`** (create profile) and **box-and-pen** (inline rename profile) icons (`ResolveSidebarIconHoverAlpha`).
  - **Streamlined Profiles Tab & Universal Reset:** Cleaned up the Profiles column with the active profile header, **`Config`** button, red-on-hover **Reset** icon available on **every** profile (`default`, `SMenu`, and custom profiles), red-on-hover **Delete** trash icon for custom profiles (`ShouldShowProfileDeleteAction`), an `Include Running Apps` card, and a spacious `PINNED ITEMS` card containing `+ App / File`, `+ Folder`, and `+ Link / Cmd` above a taller scrollable pin list.
  - **One-Click Corner Pause & Zero-GPU Idle:** Removed the separate footer Pause button and made the bottom-left **`● Active` / `● Paused`** status pill directly clickable (`ShouldFooterStatusClickTogglePause`). Closing (`X`) the Settings window destroys the `HWND`, releases all D3D11/D2D1/WIC GPU objects, and trims working-set memory (`0%` GPU idle).
  - **Direct Live Ring Over Reserved Stage (`RepositionTo`):** Opening **Appearance** or **Profiles** displays the real `RingOverlay` (`HWND_TOPMOST`) aligned directly over the Settings window's reserved preview stage, smoothly tracking window moves, DPI changes, minimization, and focus via single-hop `WM_COPYDATA` delta IPC (`WINRINGS_HOST_CTRL_OPEN_UI`).
- **Pure Layout & Hit-Region Unit Tests (`src/shared/SettingsLayoutMath.h`, `tests/WinRingsTests.cpp`):** Added `TestSettingsStageAndPreviewMath` covering stage visibility, physical center calculation, monitor clamping, active overlay hit-region radius & gating, outer-radius slot-press bounds, sidebar hover alphas, unified profile container growth, footer pause toggle, and delete-action gating.

### Bug Fixes
- **Fixed Unable to Drag Settings Window While Live Ring Preview Was Visible (`src/shell/RingOverlay.h/.cpp`, `src/shared/SettingsLayoutMath.h`):** Replaced ineffective cross-process `WM_NCHITTEST` (`HTTRANSPARENT`) / non-layered `WS_EX_TRANSPARENT` passthrough on `WS_EX_NOREDIRECTIONBITMAP` with kernel-enforced `SetWindowRgn` clipping (`RingOverlay::UpdateOverlayHitRegion()`) fitted around the active Ring (`outerRadius + 28 DIP`) plus any open submenu/search rects (`+ 24 DIP`), freeing the Settings title bar, window buttons, and left controls cross-process while preserving live Ring tracking during window drags.
- **Fixed Partial-Overlap Re-Trigger Freeze & Unbounded `WM_LBUTTONDOWN` Capture (`src/shell/RingOverlay.cpp`, `src/shared/SettingsLayoutMath.h`):**
  - Enabled active `SetWindowRgn` clipping whenever the Ring is open and not actively dragging/reordering (`ShouldClipOverlayToActiveRegion`), preventing manually re-triggering the Ring partially over the Settings window from reopening an unclipped `760 × 760 DIP` blocking surface.
  - Guarded `WM_LBUTTONDOWN` slot capture with `IsRingSlotPressWithinOuterRadius(dist, deadzoneDip, outerRadius)` so clicks in transparent padding outside the Ring can never hijack `SetCapture(m_hwnd)` or freeze hover/drag interactions.
- **Eliminated Sidebar Profiles Hover Flicker (`src/host/SettingsWindow.cpp`):** Unified hover detection across `lo.sidebarProfilesCard` so crossing inter-row gaps between `Profiles`, `default`, and `SMenu` never drops hover or flashes individual icons off/on.
- **Prevented Ring Keyboard/Scroll Hijacking While Editing in Settings (`src/shell/InputEngine.h/.cpp`, `src/shell/ShellController.cpp`):** Added `isTrayPreviewOpen` gating in `InputEngine` so typing inside Settings inline forms (`New Profile`, `Rename`, `Add Link`, `Edit Pin`) and scrolling Settings lists never get swallowed by the live Ring preview.

---

## [v3.1.0] - 2026-11-25 (Release 3.1 — Multi-Profile Rings, Tray Control Flyout, Hidden Search Pins & Win-Chord Recovery)

### Added
- **Independent Direct2D Tray Control Flyout (`WinRingsTools.exe`, `src/tools/TrayApp.h/.cpp`):** Replaced the legacy multi-page `SettingsDialog` with an on-demand `376x544 DIP` Direct2D Tray Flyout (`Triggers`, `Profiles`, `Look`) positioned cleanly above the taskbar with zero-handle idle close, instant pause/resume toggle, real side-by-side `RingOverlay` preview, and surgical `WM_COPYDATA` live delta streaming (`src/shared/WinRingsDeltaIpc.h`).
- **Multi-Profile Rings & Built-In `SMenu` (`src/shared/WinRingsConfig.h/.cpp`, `src/shell/SlotModel.cpp`):** Added config v6 schema with standalone per-profile JSON files under `%APPDATA%\WinRings\profiles\<id>.json`, a built-in **`SMenu`** Windows utility/power profile (Win+X tools arc, elevated CMD/PowerShell, Power arc, Settings & Control Panel), trigger-to-profile binding, and inline profile creation/editing.
- **Unified Trigger Model & Live Shortcut Recorder (`src/shared/TriggerModel.h`, `src/shell/InputEngine.h/.cpp`):** Supports up to 8 configurable triggers (`MouseButton`, `RightLeftChord`, `KeyChord`, `SoloModifier` such as solo `Win` / `Alt` tap) with inline live shortcut capture and Windows conflict advisories.
- **Honest Multi-Texture Engine & Free Color Tinting (`src/shared/RingThemeEngine.h`, `src/shell/RingOverlay.cpp`, `src/shell/AcrylicBackdrop.cpp`):** Runtime switching across `A4SAcrylic` (native WCA), `TaskbarGlass` (HostBackdrop `dwmcore`), and `PureMatte`, plus arbitrary `#RRGGBB` surface/accent tinting and `Auto System` light/dark & Windows accent sync.
- **Inline Profile Customization & Unified Hidden Search Pins (`src/tools/TrayApp.cpp`, `src/shared/WinRingsConfig.h/.cpp`, `src/shell/SlotModel.h/.cpp`):** Added inline Direct2D forms inside **Profiles** for `+ Link / Cmd`, `+ New` profile, and pin **Edit** (**Display Name**, **Custom Icon** `Browse...`/`Reset`, **Hide from Ring (Search Only)** toggle, and **Run as Administrator**), keeping hidden pins searchable without taking visible Ring slots (with one-time migration of legacy `search.json`).
- **Taskbar-Style Direct2D Right-Click Context Flyout (`src/shell/ContextFlyout.h/.cpp`, `src/shell/RingOverlay.cpp`, `src/shell/WindowTracker.cpp`):** Single-instance Direct2D popup menu with `End task` (safe non-OS process termination), `Close window`, `Run as administrator`, `Hide from ring (search only)`, and `Show on ring (unhide)` — moving rename/custom-icon UI off the Ring into `WinRingsTools.exe` for cleaner runtime performance.

### Bug Fixes
- **Windows `Win+<Key>` Shortcut Recovery While Ring Is Open (`src/shell/InputEngine.cpp`):** Pressing `Win+I`, `Win+R`, `Win+E`, `Win+Shift+S`, `Win+D`, `Win+L`, `Win+V`, `Win+X`, `Win+Tab`, `Win+Arrows`, `Win+1..9`, etc., while a `Win`-key profile Ring is open now dismisses the Ring and lets Windows execute the system shortcut cleanly instead of swallowing it.
- **Single-Instance Context Flyout Repositioning (`src/shell/ContextFlyout.cpp`, `src/shell/RingOverlay.cpp`):** Repeatedly clicking/opening a pinned app menu now closes the previous popup cleanly and re-opens at the new cursor position instead of stacking multiple popups.
- **Type-to-Search Auto-Selection & Ranking (`src/shared/SearchMatch.h`, `src/shell/SlotModel.h/.cpp`, `src/shell/RingOverlay.cpp`, `src/shared/SlotMatching.h`):** Separated primary identity aliases (`tiers 0..3`) from contextual secondary aliases (`tiers 4..7`: `Downloads` files, open window titles, parent folders) via `ScoreSlotAliases`, preventing `Downloads` files or open window titles from stealing auto-selection from hidden pins like `Handy` or polluting `excludeNames`; anchored pointer unlock to real cursor coordinates (`GetCursorPos`), preserved selection across deadzones (`ShouldKeepSearchSelectionOnPointer`), enabled search navigation with zero visible Ring slots, and refined the selected search-arc halo + rim.
- **Safe Drag-to-Reorder Around Hidden Pins (`src/shared/SlotMatching.h`, `src/shell/RingOverlay.cpp`):** Mapped visible pinned slot indices via `MapVisiblePinnedIndexToConfigIndex` / `MapVisiblePinnedInsertPosToConfigIndex` so reordering visible Ring icons preserves hidden pins cleanly in `profiles\<id>.json`.
- **Multi-DPI Pointer Glide & Previous-App Switching (`src/shell/WindowTracker.cpp`, `src/shared/RadialMath.h`):** Validated window bounds across multi-DPI monitors (`ResolveRestoredWindowRect`, `ComputeSafePointerGlideTarget`, `DWMWA_EXTENDED_FRAME_BOUNDS`) with immediate cancellation on manual pointer movement (`OnUserMouseMove` / `IsUserPointerOverride`), and improved double-tap previous window resolution (`ResolvePreviousSwitchTarget`).

---

## [v3.0.0] - 2026-11-22 (Release 3.0 — Pure Radial Switcher & Interactive Drag-and-Drop)

### Added
- **Spring-Loaded Hover-to-Open During Drag (`src/shared/SlotMatching.h`, `src/shell/RingOverlay.cpp`):** Holding a dragged file over any `App` or `Folder` slot for `500 ms` plays a `420 ms` **double-heartbeat scale animation** (`EvaluateSpringHover`) and brings that window forward (`pointerFollow = false`) while keeping your drag active so you can drop straight into the target window.
- **Live Drag-to-Reorder Ring Icons (`src/shell/RingOverlay.cpp`, `src/shared/SlotMatching.h`):** In Sticky Mode, press and drag any pinned icon (`>= 6 DIP`) around the ring to reorder pinned slots interactively with an accent placeholder, floating cursor icon, `"Move: <Label>"` center pill, and automatic persistence to `%APPDATA%\WinRings\config.json` (`ComputeReorderTargetSlotIndex` / `ReorderVectorElement`).
- **Folder Drop Copy (`src/shell/SlotModel.cpp`, `src/shell/RingOverlay.cpp`):** Dropping files onto any pinned `Folder` slot (such as `Downloads`) copies them into that folder via `SlotModel::CopyFilesToFolder` (`FO_COPY` with collision rename & undo).
- **Full Inner-Hole `"Pin to Ring"` Center Drop Zone (`src/shell/RingOverlay.cpp`):** Expanded the center pinning drop radius cleanly across the open inner hole (`holeRadius - 4 DIP`) with an accent ring highlight for dropping files, folders, `.exe` apps, and `http(s)://` URLs.
- **Slot Matching, Spring-Load & Reorder Math (`src/shared/SlotMatching.h`, `tests/WinRingsTests.cpp`):** Extracted pure testable helpers (`IsExplorerExecutablePath`, `ShouldShowSlotWindowPreview`, `ExplorerWindowMatchesFolder`, `ExplorerWindowMatchesRecycleBin`, `EvaluateSpringHover`, `ComputeReorderTargetSlotIndex`, `ReorderVectorElement`) and added unit tests (`TestSlotMatchingAndPreviews`, `TestDragSpringAndReorder`).

### Removed
- **Complete Taskbar Decoupling (`ClearTaskbar` Independence):** Removed all Windows taskbar hooks (`TopBarHook.h/.cpp`), XAML visual diagnostics (`XamlTaskbarCtrl.h/.cpp`), clock formatting (`ClockFormat.h`), `Inspect-TaskbarBuild.ps1`, COM exports (`DllGetClassObject`/`DllCanUnloadNow`), `--toggle-topbar`, the `Top Bar & Clock` Settings page, the `Top-Bar Ring Toggle Pill` option, and `ClearTaskbar.exe` Setup handoff logic. WinRings is now purely a Radial Switcher and runs cleanly alongside **A4S-Menu** and standalone **ClearTaskbar** (existing `config.json` files with legacy `topBar*` keys continue to load untouched).
- **Floating Convert & Floating Actions Pills Removed Internally & Visually:** Deleted `DropNaming.h`, `DropActions.h/.cpp`, `CompressTrimDlg.h/.cpp`, and `RedactEditor.h/.cpp`; removed `ffmpegPath` from config & the `Advanced` Settings page; and removed `--convert`, `--compress`, `--trim`, `--redact`, and `--zip` from `WinRingsTools.exe` (`WinRingsTools.exe` reduced to `~396 KB`, `WinRingsSetup.exe` to `~1.42 MB`).

### Bug Fixes
- **Click-vs-Drag Differentiation (`src/shell/InputEngine.cpp`, `src/shell/RingOverlay.cpp`, `src/shell/DropTarget.cpp`):**
  - Outside clicks now dismiss the ring only on a clean click-release (`WM_LBUTTONUP` without crossing `SM_CXDRAG`/`SM_CYDRAG`), preventing accidental dismissal when clicking-and-holding files outside the ring to drag them in.
  - Summoning the ring while already holding `VK_LBUTTON` automatically locks it open for dropping.
  - Added `WM_NCHITTEST` (`HTTRANSPARENT` outside active bounds) so transparent corners of the overlay never block dragging nearby desktop/Explorer files.
  - Dragging items out of the `Downloads` fan-out arc now keeps the ring open behind the active OLE drag (`StartFileDragOut(nullptr, dragPath)`).
- **File Explorer Icon & Label Corruption (`src/shell/WindowTracker.cpp`, `src/shell/AppIndex.cpp`, `src/shell/SlotModel.cpp`):** `explorer.exe` now always keeps its native File Explorer yellow folder icon and `"File Explorer"` label rather than caching folder-specific `WM_GETICON` icons (such as Downloads' green arrow) or Start Menu `.lnk` shortcut names (such as `"Windows Software..."`).
- **Downloads & Recycle Bin Running Dots & Switching (`src/shell/SlotModel.cpp`, `src/shell/RingOverlay.cpp`):** Open Explorer windows for `Downloads` and `Recycle Bin` now illuminate their respective inner-rim running/frontmost dots and switch to the matching window when clicked, while restricting DWM PiP previews and numeric count badges strictly to `SlotKind::App` so `File Explorer` keeps all Explorer PiP previews and `Downloads`/`Recycle Bin` never show window previews.

---

## [v2.5.0] - 2026-11-21 (Release 2.5 — Approved A4S Look)

### Visual & Material Architecture (Approved Default Look)

- **Native Windows 11 WCA Acrylic Backdrop Matching A4S-Menu (`src/shell/RingOverlay.h`, `src/shell/RingOverlay.cpp`):**
  - Added a dedicated synchronized backdrop window (`WinRings.WcaBackdrop.v1`) immediately behind `WinRings.Overlay.v1` calling the exact same Windows 11 DWM backdrop pipeline as **A4S-Menu**:
    - `DwmSetWindowAttribute(20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */)`
    - `SetWindowCompositionAttribute(15 /* WCA_FORCE_ACTIVEWINDOW_APPEARANCE */, TRUE)`
    - `SetWindowCompositionAttribute(19 /* WCA_ACCENT_POLICY */, { state = 4 /* ACCENT_ENABLE_ACRYLICBLURBEHIND */, flags = 0x13, gradientColor = 0x80202020 })` at default **A4S Menu** (`glassLevel = 50`, `lightDarkMode = 0`), dynamically tracking `Glass Level`, `Light / Dark Mode`, `Blue`, and `Dark Wood`.
    - `BeginBufferedPaint(..., BPBF_TOPDOWNDIB, BPPF_ERASE)` transparent 32-bit surface so Windows 11 DWM renders its native acrylic blur, luminosity, glow, and micro-texture directly with zero synthetic noise painted over the live ring.
  - Clipped `WinRings.WcaBackdrop.v1` via `SetWindowRgn` (`CombineRgn` `RGN_DIFF` hollow ring, `CreatePolygonRgn` curved outer arcs, and `CreateRoundRectRgn` for window cards and search/center pills) inset by `1.0 px` with hash-based change gating.

- **Smooth Antialiased 3D Glass Bevel Edges (`src/shell/RingOverlay.cpp`, `src/tools/SettingsDialog.cpp`):**
  - Kept the native A4S-Menu WCA interior texture 100% untouched while bridging the `1.0 px` `SetWindowRgn` perimeter with a `2.0 DIP` antialiased Direct2D edge-bridge, a subtle top-lit 3D outer glass bezel gradient, an optically recessed 3D inner hole bevel gradient, and a soft elevation shadow lip.
  - Mirrored the same 3D glass bezel gradients and elevation lip in the persistent 1:1 Settings preview (`WinRingsTools.exe --settings`).

- **Calibrated `dwmcore` / Direct2D 1.1 Parity (`src/shell/AcrylicBackdrop.cpp`, `src/shared/RingThemeEngine.h`, `tests/WinRingsTests.cpp`):**
  - Fixed `CLSID_D2D1Flood` straight-RGBA handling and `D2D1_BLEND_MODE_COLOR` input semantics in `AcrylicBackdrop.cpp` (fallback path) so `dwmcore` and Direct2D 1.1 (`SettingsDialog.cpp` 1:1 preview) match within `±1/255` across dark, purple/blue wallpaper, and bright white backgrounds (`luminosity RGB(38,38,38) @ 0.90`, `tint RGB(32,32,32) @ 128/255`, `blurSigma = 30.0` DPI-scaled, triangular fine grain at `0.012`).

---

## [v2.0.0] - 2026-11-21 (Release 2)

### Added & Improved

- **A4S Menu Environment-Reactive Frosted Acrylic Engine (`src/shared/RingThemeEngine.h`, `src/shell/AcrylicBackdrop.cpp`):**
  - Unified material and frosted-grain specification (`RingMaterialSpec`, `ComputeRingMaterial`, `GenerateAcrylicNoiseBgra256`) shared across `WinRingsShell.dll`, `WinRingsTools.exe`, and `WinRingsTests.exe`.
  - Live Windows 11 desktop backdrop composition (`Windows::UI::Composition::Compositor::CreateHostBackdropBrush`) with `DWMWA_USE_HOSTBACKDROPBRUSH` (`17`), `DwmExtendFrameIntoClientArea({-1, -1, -1, -1})`, `WCA_FORCE_ACTIVEWINDOW_APPEARANCE` (`15`), and a strict-tree `GaussianBlur (30 px) -> Saturation -> Blend(D2D1_BLEND_MODE_LUMINOSITY) -> Composite(SOURCE_OVER)` effect pipeline paired with a tiled `256x256` frosted noise grain texture (`m_noiseBrush`).
  - Authoritative **A4S Menu** material profile (`RGB(32,32,32)` base tint, `128/255` alpha at `glassLevel = 50`, `RGB(62,62,62)` / `#3E3E3E` razor-thin outer & inner hairline borders `<= 0.85 DIP`, `#34638D` radial pointer reveal, `#515151` search border) alongside **Dark Wood** (matte `#202020`) and **Blue** (`#3186FF` sapphire glass) visual presets.
  - Continuous **Glass Level (`0–100%`)** and **Light / Dark Mode (`0–100%`)** sliders for real-time control over acrylic translucency, luminosity blend, and surface tone.

- **True Annulus Ring Geometry, Curved Submenu Arcs & Refined Hit-Testing (`src/shell/RingOverlay.cpp`, `src/shared/RadialMath.h`):**
  - Dual-swap-chain composition (`m_acrylicSwapChain` clipped to the ring annulus, curved outer-arc bands, window cards, and floating pills + `m_fgSwapChain` for icons, typography, and hairline rims) with a completely transparent center opening (`holeRadius = 60 DIP`, `outerRadius = 148 DIP`, `ringRadius = 112 DIP`, `iconSize = 42 DIP`) and no shaded inner disc or blue wedge fill.
  - Strictly bounded main-ring hover band (`dist >= ringDeadzoneDip && dist <= outerRadius + 14 DIP`) so moving into empty outer space never accidentally selects an unexpanded slot, while active outer-arc submenus remain reachable through their angular hover corridor.
  - **Curved Half-Ring Outer Submenus:** `Downloads`, `Folder`, and `Collection` submenus now render inside a continuous curved frosted acrylic arc band (`ComputeIconArcLayout`) rather than isolated circles.

- **System-Wide App Search & Top Half-Ring (`src/shell/AppIndex.cpp`, `src/shared/SearchMatch.h`, `src/shell/RingOverlay.cpp`):**
  - Asynchronous Start Menu (`.lnk`) and `shell:AppsFolder` application indexer (`AppIndex`) with word-boundary and subsequence fuzzy ranking (`ScoreSearchCandidate`).
  - Dedicated floating search pill above the ring with magnifying-glass icon (`#515151` border).
  - Typing highlights matching pinned or open apps directly on the main ring (including pinned apps that are not currently running) and renders a curved top half-ring (`m_appSearchHits`, up to 6 system apps) to launch unpinned installed apps immediately.

- **Redesigned 5-Page Settings Suite with Persistent 1:1 GPU Preview (`src/tools/SettingsDialog.cpp`):**
  - `1040x660` native dark-mode Win32 + Direct2D 1.1 (`ID2D1DeviceContext` + `IDXGISwapChain1`) Settings window with 5 navigation pages: **Appearance**, **Triggers & Input**, **Top Bar & Clock**, **Pins & Folders**, and **Advanced**.
  - **True 1:1 Live GPU Preview** persisted across **Appearance**, **Pins & Folders**, and **Advanced**, running the exact same Direct2D effect graph (`BuildPreviewAcrylicEffectImage`), `ComputeRingMaterial`, `GenerateAcrylicNoiseBgra256` frosted texture, `RadialMath.h` slot layout, real extracted shell icons, and running-app indicators, with instant toggle between **Split Test** and **Live Desktop** backdrops.
  - Offscreen `ID2D1DCRenderTarget` + DIB double-buffered panel rendering (`WM_PAINT` + `WM_PRINTCLIENT`) for zero-flicker dark UI rendering.

- **Tray Menu & Tool Dialog Refinements (`src/host/WinRingsHost.cpp`, `src/tools/CompressTrimDlg.cpp`, `src/tools/RedactEditor.cpp`):**
  - Both left-click and right-click on the promoted system tray icon now open the WinRings tray context menu.
  - Dark DWM title bar and owner-drawn dark controls across the Compress/Trim and Redact tools.

---

## [v1.0.0] - 2026-11-20

### Added

- **Pure Native C++17 Explorer-Integrated Architecture (`x64`, static `/MT` CRT, zero `.NET`/CLR dependencies):**
  - **`WinRingsHost.exe`** — Lightweight out-of-process supervisor and tray host managing `explorer.exe` injection (`CreateRemoteThread` + `LoadLibraryW`), cryptographic attempt-cookie handshake, rolling crash-loop circuit breaker (3 abnormal Explorer exits within 180 seconds), WTS session lock/RDP/UAC suppression, and CLI control (`--toggle`, `--toggle-topbar`, `--reload`, `--settings`, `--preview`, `--status`, `--reset-safety`, `--exit`, `--version`).
  - **`WinRingsShell.dll`** — In-process Windows 11 Explorer shell extension hosting the Direct2D + DirectComposition Radial Switcher, DWM live window thumbnail pool, zero-WinRT `Taskbar.dll` / `SystemTray.dll` top-bar hooks, and live XAML Visual Diagnostics controller.
  - **`WinRingsTools.exe`** — Native dark-mode Win32/Direct2D/WIC utility hosting the 4-tab Settings & Pins editor (with live Direct2D Ring preview and live clock format preview), WIC/ffmpeg image & media conversion, media compression/trimming dialog, native `.zip` archiver, and interactive Solid/Blur/Pixelate image Redact editor.
  - **`WinRingsSetup.exe`** — Single-file per-user installer embedding SHA-256-verified payloads (`BCrypt`), configuring `%LOCALAPPDATA%\WinRings\v1.0.0.0\`, `HKCU\...\Run`, `HKCU\...\Uninstall\WinRings`, Start Menu shortcut, and opt-in `ClearTaskbar.exe` Startup migration/restore.

- **Radial Switcher & Gesture Engine:**
  - Direct2D + DirectComposition (`WS_EX_NOREDIRECTIONBITMAP`) radial overlay with 6 built-in themes (`LiquidGlass`, `Glass`, `Kiwi`, `Aura`, `Orbit`, `Outline`) and custom hex accent color.
  - Frame-0 instant opening mode (`disableOpeningAnimation = true`, honors `SPI_GETCLIENTAREAANIMATION`).
  - Decoupled `18 DIP` inner deadzone (`ringDeadzoneDip = 18.0`) with generous visual center hub.
  - Up to 9 pooled non-layered rounded (`DWMWCP_ROUND`) `DwmRegisterThumbnail` preview windows for multi-window apps, plus `TitleColumn` list view mode.
  - Multi-trigger input engine: mouse buttons (`SideBack` / `XButton1`, `SideForward` / `XButton2`, `Middle`, `Right+Left Chord`), quick-tap sticky mode vs hold-flick-release mode, double-tap last app switching, background-suppressed scroll-wheel cycling, configurable keyboard hotkey (default `Alt + Space`), Menu key (`VK_APPS`), optional `Win + Tab` / `Alt + Tab` interception, and optional Top-Bar Ring Toggle pill.
  - Outer-arc submenus for multi-window apps, Pinned Collections, newest-9 `Downloads` folder fan-out with OLE file drag-out, and COM `IDropTarget` drag-and-drop onto Ring slots (`App`, `Folder`, `Collection`, `RecycleBin`, `Convert`, `Actions`).
  - Submenu hover-corridor persistence with smooth angular switch-over when moving directly from an expanded outer submenu to a neighboring main ring slot.

- **Unified Minimal Top Bar (Windows 11 25H2 Build 26200.8875):**
  - 4 zero-WinRT `Taskbar.dll` detours (`TrayUI::GetMinSize` primary & secondary, `TrayUI::GetDockedRect`, `GetAutoHideFlags`) paired with `ITrayUI::VerifySize` (`vtable[0x68]`) to dock the native Windows 11 taskbar to the top monitor edge (`ABE_TOP = 1`), compact height to `28–40 DIP` (default `30 DIP`), and reserve the desktop work area (`rcWork.top = 30`).
  - `SystemTray.dll` detour on `OverflowXamlIslandManager::PositionWindow` (`0x0B9EB0`) plus an in-process `WINEVENT_INCONTEXT` hook so the system tray overflow popup (`TopLevelWindowForOverflowXamlIsland` / `NotifyIconOverflowWindow`) and tray context menu always open directly **below** the top taskbar (`Y = topBarBottomPx + 4 DIP`).
  - Automatic promotion of the WinRings tray icon in `HKCU\Control Panel\NotifyIconSettings` (`IsPromoted = 1`) with custom 32×32 cyan ring icon and UIPI message filter support.
  - Live XAML Visual Diagnostics (`InitializeXamlDiagnosticsEx` + `IVisualTreeServiceCallback2`) controller with full original `DependencyProperty` snapshotting and restoration:
    - Single-line custom clock (`ddd d MMM  h:mm tt`) with `CompactLower` casing (`Fri 20 Nov  4:02 pm` — TitleCase weekday/month + lowercase `am`/`pm`), preserving native taskbar `FontSize`.
    - Configurable hiding of taskbar app buttons, Start button, Search box, Task View, and Widgets while compacting and vertically centering all System Tray icon stacks (`NotifyIconStack`, `SystemTray.ChevronIconView`, `SystemTray.NotifyIconView`, `ControlCenterButton`, `ClockButton`, `NotificationCenterButton`).
    - Configurable `Clear` (100% transparent), `Frosted` (translucent acrylic dark tint), and `Native` backdrop modes.
