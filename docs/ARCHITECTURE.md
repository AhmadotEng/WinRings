# WinRings — System Architecture & Module Reference (v5.0)

WinRings is a three-binary (two runtime binaries + single-file installer) pure native C++17 (`x64`, static `/MT` CRT, zero `.NET`/CLR) standalone application that runs completely out of `explorer.exe` (zero DLL injection, full compatibility with both stock Windows `explorer.exe` and custom replacement shells such as **WinRust**).

---

## 1. Binary Decomposition & Process Model

```mermaid
flowchart LR
    Setup["WinRingsSetup.exe<br/>(LZMS + BCrypt SHA-256 Installer)"] -->|Extracts & Verifies| Host["WinRingsHost.exe<br/>(Standalone Host, Tray Icon & On-Demand Handy-Style UI)"]
    Setup -->|Extracts & Verifies| Shell["WinRingsShell.dll<br/>(In-Process Dedicated-Thread Switcher Engine)"]

    Host -->|LoadLibraryExW + WinRingsApi::StartStandalone| Shell
    Host <-->|Intra-Process Messages + WM_COPYDATA| Shell
```

### Combined Standalone Host + Dedicated High-Priority Engine Thread
1. **Single Combined `WinRingsHost.exe`:** Owns the resident blue interlocking twin-ring tray icon and the on-demand `840x560 DIP` Handy-style Direct2D Settings window (`SettingsWindow.cpp`) on the main thread, and loads `WinRingsShell.dll` directly in-process via `WinRingsApi::StartStandalone` onto a dedicated `THREAD_PRIORITY_ABOVE_NORMAL` UI/hook thread. Passing `--no-tray` runs headless, while closing (`X`) Settings destroys its `HWND`, releases Settings GPU resources, and trims memory without disturbing the live Ring.
2. **Zero `explorer.exe` Injection & Shell Independence:** Never calls `CreateRemoteThread` or injects into `explorer.exe`, stays alive across shell restarts, works identically on **WinRust** or any replacement Windows shell, and updates cleanly without restarting Explorer.
3. **Async Low-Level Hook Dispatch & Zero-Disk-I/O Open:** `WH_MOUSE_LL` and `WH_KEYBOARD_LL` return in microseconds by posting FIFO hook actions and atomically coalesced pointer moves (`RuntimePerfMath.h`) to `WinRings.Shell.Control.v1`. Folder scans (`Downloads`), Recycle Bin queries, custom WIC icons, annulus geometry, and `HostBackdrop` alpha masks are lazily loaded and hash/TTL-cached.

---

## 2. Standalone In-Process Lifecycle, Delta IPC & ABI Contract

Defined in `src/shared/WinRingsIdentity.h`, `src/shared/WinRingsApi.h`, and `src/shared/WinRingsDeltaIpc.h`:

- **In-Process Engine Hosting (`WinRingsHost.cpp`):** Loads sibling `WinRingsShell.dll` via `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)`, verifies `WinRingsApi` ABI/product version, and invokes `StartStandalone(hostWindow)` to run `ShellController` on a dedicated `THREAD_PRIORITY_ABOVE_NORMAL` UI/hook thread.
- **Lock / RDP / Power Suspension:** `WinRingsHost.cpp` uses `WTSRegisterSessionNotification` and `WM_POWERBROADCAST` to send `WINRINGS_CMD_SUSPEND_INPUT` on lock/RDP/suspend and `WINRINGS_CMD_REFRESH_INPUT` on unlock/resume (preserving user pause state).
- **Live Shell-Agnostic Window Tracking (`WindowTracker.cpp`):** Uses kernel-native `SetWinEventHook` (`EVENT_SYSTEM_FOREGROUND` always-on; `SHOW`/`HIDE`/`DESTROY`/`NAMECHANGE`/`MINIMIZE`/`CLOAK` armed on-demand only while the Ring is open or during post-launch foreground promotion) — zero dependency on `explorer.exe` or `RegisterShellHookWindow`, `~0%` idle CPU, and `~90 ms` debounced live updates (`RingOverlay::SyncLiveSlots`) whenever apps or WinRings Settings open/close while the Ring is visible.
- **Direct Single-Hop `WM_COPYDATA` Delta IPC (`WINRINGS_COPYDATA_DELTA_V1`):** `SettingsWindow.cpp` inside `WinRingsHost.exe` sends `WinRingsDeltaPacket` (`SetLook`, `SetGestures`, `SetTriggers`, `PreviewLiveRing`, `FlushSaveToDisk`, `ReloadFromDisk`, `SetRingPaused`) directly to `ShellController` in memory (or `WinRings.Preview.Control.v1` in `--preview`) — zero intermediate relay and zero `config.json` re-parsing per slider/color/shortcut change; atomic save runs once when the Settings window closes.

### Registered Messages & Commands
- **Host Control (`WinRings.Host.Control.v1`):** `TOGGLE (1)`, `EXIT (2)`, `STATUS (3)`, `RELOAD (4)`, `QUERY_DETAILS (7)`, `SET_PAUSED (8)`, `OPEN_UI (9)`.
- **Shell Command (`WinRings.Shell.Command.v1`):** `TOGGLE_RING (1)`, `EXIT (2)`, `SUSPEND_INPUT (3)`, `REFRESH_INPUT (4)`, `RELOAD_CONFIG (5)`, `QUERY_SHELL_STATE (7)` (`WINRINGS_STATE_RING_READY = 1 << 0`, `WINRINGS_STATE_RING_PAUSED = 1 << 1`).
- **Shell Status (`WinRings.Shell.Status.v1`):** `READY (1)`, `FAILED (2)`, `DISARMED (3)`, `CONFIG_CHANGED (4)`.
- **Exports (`src/shell/WinRingsShell.def`):** Exclusively `WinRings_GetApi` (`WINRINGS_ABI_VERSION = 0x00010000`) and `WinRings_RunPreview` (used by `--preview`). Zero COM class factory exports, zero taskbar/XAML hooks.

---

## 3. Complete Module Inventory

### `src/shared/` — Header-Only Pure Logic & Shared Config
| File | Responsibility |
| :--- | :--- |
| `WinRingsIdentity.h` | Product strings, mutexes (`Host`, `Setup`), window classes, message names, version constants |
| `SettingsLayoutMath.h` | Pure preview-stage visibility gating, stage-center physical coordinate math, preview-clamp bounds, active `SetWindowRgn` hit-region math (`ComputePreviewOverlayHitRadiusDip`, `ShouldClipOverlayToActiveRegion`, `IsRingSlotPressWithinOuterRadius`), sidebar hover & unified card growth (`ResolveSidebarIconHoverAlpha`, `ComputeUnifiedProfilesCardBottomDip`), and footer/profile action predicates (`ShouldFooterStatusClickTogglePause`, `ShouldShowProfileDeleteAction`) |
| `WinRingsApi.h` | Host/Shell command enums, status/pause bits, C ABI (`WinRingsApi`, `WinRings_GetApi`, `WinRings_RunPreview`) |
| `WinRingsDeltaIpc.h` | POD `WinRingsDeltaPacket` (`WM_COPYDATA` + non-blocking in-process `WINRINGS_MSG_DELTA_ASYNC`), `CoalesceDeltaPacket`, `ApplyDeltaToConfig`, registry System Light/Dark & Accent resolvers |
| `TriggerModel.h` | Unified `TriggerBinding` (`MouseButton`, `RightLeftChord`, `KeyChord`, `SoloModifier`, `profileId`), key formatting, conflict analyzer |
| `WinRingsConfig.h` / `.cpp` | Config v6 schema (`SwitcherConfig`, `RingProfileConfig` standalone per-profile files under `%APPDATA%\WinRings\profiles\<id>.json` with `PinnedSlotConfig::hiddenFromRing` for search-only pins, one-time legacy `search.json` migration into `default`, `SMenu` factory, `SurfaceTexture`, `triggers`, `PinnedSlotConfig`), v1–v5 auto-migration, atomic JSON reader/writer (`%APPDATA%\WinRings\config.json`) |
| `RadialMath.h` | Polar sectors (`CalculateSectorIndex`), `ComputeRingGeometry`, `ComputeIconArcLayout`, `ComputeWindowOuterArcRects`, `ComputeTitleColumnRects`, `ResolveRingHover`, `IsPointInOuterSubmenuZone`, `IsPointInHoverCorridor`, safe pointer-glide math (`ResolveRestoredWindowRect`, `ComputeSafePointerGlideTarget`, `IsUserPointerOverride`), clamping/easing |
| `RingThemeEngine.h` | Decoupled `SurfaceTexture` (`TaskbarGlass`, `PureMatte`) + arbitrary surface/accent colors, `glassLevel`/`lightDarkMode` curves, 3D bezel tokens, `GenerateAcrylicNoiseBgra256()` |
| `SlotMatching.h` | Explorer EXE check, window PiP gating (`ShouldShowSlotWindowPreview`), `ExplorerWindowMatchesFolder` / `RecycleBin`, `EvaluateSpringHover`, `ComputeReorderTargetSlotIndex`, `ReorderVectorElement`, `MapVisiblePinnedIndexToConfigIndex`, `MapVisiblePinnedInsertPosToConfigIndex`, `ShouldKeepSearchSelectionOnPointer` |
| `SearchMatch.h` | 4-tier query matcher (`ScoreSearchMatch`, `ScoreAliases`: Prefix/Word/Acronym/Substring), alias extraction (`BuildBasicSearchAliases`), canonical key normalization (`CanonicalSearchKey`), and source-priority ranking (`CompareSearchRankKey`) |
| `RuntimePerfMath.h` | Lock-free pointer coordinate packing, folder `ftLastWriteTime` / TTL cache predicates, stock/WinRust/WinRings shell window filtering (keeping `WinRings.SettingsWindow.v1` switchable), live open-Ring slot digest & selection preservation, and display-matched animation timing |
| `UpdateCheckMath.h` | SemVer normalization/comparison, GitHub Releases JSON parser, trusted HTTPS host/redirect allowlist, `MZ` PE header verification, silent update command builder, and footer label/clickability state machine |

### `src/shell/` — In-Process Standalone Engine (`WinRingsShell.dll`)
| File | Responsibility |
| :--- | :--- |
| `DllMain.cpp` | Exports `WinRings_GetApi` & `WinRings_RunPreview`, routes `StartStandalone` to `ShellController` |
| `ShellController.h/.cpp` | Dedicated `THREAD_PRIORITY_ABOVE_NORMAL` UI/hook thread, message-only control HWND (`WinRings.Shell.Control.v1` / `WinRings.Preview.Control.v1`), async hook action queue + coalesced pointer moves, `90 ms` debounced live slot refresh, `WM_COPYDATA` delta handler, coordinates `WindowTracker`, `AppIndex`, `SlotModel`, `InputEngine`, `RingOverlay` |
| `RingOverlay.h/.cpp` + `ContextFlyout.h/.cpp` | Runtime backdrop switcher (`TaskbarComposition` / `MatteDComp`), Direct3D11/Direct2D1/DirectComposition renderer, live non-flickering `SyncLiveSlots`, native in-overlay Orbital Mini-Ring & Direct2D flyout (`End task`, `Close window`, `Run as administrator`, `Hide from ring`), hit-testing, outer-arc & search submenus, drag-reorder, spring-load pulse, file/URL drop handling |
| `AcrylicBackdrop.h/.cpp` | `Windows::UI::Composition` `HostBackdropBrush` + strict-tree `dwmcore` D2D1 effect graph powering `TaskbarGlass` |
| `DwmThumbPool.h/.cpp` | Pre-allocated pool of 9 non-layered rounded (`DWMWCP_ROUND`) `HWND`s (`WinRings.ThumbCard.v1`) for `DwmRegisterThumbnail` live window previews |
| `InputEngine.h/.cpp` | `WH_MOUSE_LL` + `WH_KEYBOARD_LL` unified `TriggerBinding` evaluator, solo `Win`/`Alt` clean tap with `0xE8` mask tap, `Alt+Tab`/`Win+Tab` chord stepping, gesture toggles, clean click-vs-drag outside-dismiss, wheel interception, type-to-search |
| `DropTarget.h/.cpp` | COM `IDropTarget` for ring drops + `IDropSource`/`SHDoDragDrop` (`StartFileDragOut`) for dragging files out of Downloads/Folder arcs |
| `WindowTracker.h/.cpp` | Shell-agnostic `SetWinEventHook` foreground & on-demand live window lifecycle hooks, MRU list, icon extraction/caching (preserving native `File Explorer` icon), `ActivateWindow` + cancellable 160 ms pointer glide |
| `SlotModel.h/.cpp` | Merges `pinnedSlots` with live `AppWindowGroup`s, custom `iconCacheFile` override loading, lazy `ftLastWriteTime`-cached Downloads/Folder files, launches apps/URLs, `FO_COPY` folder drops, Recycle Bin ops, cookie-free WinHTTP favicon downloader (`%APPDATA%\WinRings\icons\`) |
| `AppIndex.h/.cpp` | Background Start Menu `.lnk` + `shell:AppsFolder` indexer, PE friendly-name lookup, search query executor |

### `src/host/`, `src/setup/`
| File | Responsibility |
| :--- | :--- |
| `src/host/WinRingsHost.cpp` | Single combined standalone app: loads `WinRingsShell.dll` in-process via `StartStandalone`, WTS/power session watch, `WM_COPYDATA` delta bridge, CLI dispatcher (`--open`, `--settings`, `--no-tray`, `--preview`, `--status`, `--toggle`, `--reload`, `--exit`) |
| `src/host/SettingsWindow.h/.cpp` | Resident blue twin-ring tray icon + on-demand `840x560 DIP` software Direct2D Settings window (`General`, `Appearance` with palette icon, unified expandable `Profiles` sidebar with `+`/rename/reset/delete, embedded `winrings_logo.png` RCDATA logo, text-only clickable `Active`/`Paused` & `Check for updates • v5.0` footer links, reserved live-Ring stage, delay-loaded `winhttp.dll` updater, zero-GPU destroy-on-close) |
| `src/setup/WinRingsSetup.cpp` | Single-file LZMS + `BCrypt` SHA-256 installer (`RT_RCDATA` payloads), installs `WinRingsHost.exe` + `WinRingsShell.dll` to `%LOCALAPPDATA%\Programs\WinRings\`, cleans legacy v1–v5.0 installs, registers `WinRings` Run key + Start Menu shortcut (`--open`) + Apps & Features uninstall entry |

---

## 4. Runtime Data Flows & Boundary Guarantee

- **Opening & Slot Assembly:** On trigger (`InputEngine`), `ShellController` asks `SlotModel::BuildRingSlots()` to merge configured `pinnedSlots` with live `WindowTracker::EnumerateGroupedWindows()` up to `maxSlots`.
- **Combined Tray & Stage Sync Flow:** Left-clicking the Tray Icon opens `WinRings.SettingsWindow.v1` directly inside `WinRingsHost.exe` from `%APPDATA%\WinRings\config.json` and `profiles\*.json`. **General** hides the Ring; switching to **Profiles** or **Appearance** sends `DeltaOp::PreviewLiveRing(1)` with `ComputeRingStageCenterPhysical` so the real `RingOverlay` (`HWND_TOPMOST`) aligns cleanly inside the window's reserved stage and follows window moves/minimization/focus automatically. Closing (`X`) the window sends `FlushSaveToDisk` once, destroys the window + D3D/D2D COM objects, and trims working set memory.
- **Independent Companion Boundary:** WinRings never hooks `Taskbar.dll`, `SystemTray.dll`, or XAML visual diagnostics, leaving taskbar and Start Menu customization strictly to separate host processes.
