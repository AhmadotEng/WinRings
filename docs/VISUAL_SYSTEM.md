# WinRings — Visual System & Material Reference

WinRings renders a **hollow annulus ring** on a single GPU-antialiased HWND (`WinRings.Overlay.v1`) with two decoupled surface textures — **`TaskbarGlass`** (`HostBackdrop` acrylic) and **`PureMatte`** (clean zero-blur tint) — framed by flush `1 px` **3D glass bevel gradients** around both the inner hole and outer rim.

---

## 1. Single-HWND Rendering Architecture (`RingOverlay.cpp`)

Both active backends render full-precision GPU-antialiased edges directly via Direct2D 1.1 (`FillGeometry` / `DrawEllipse` / `DrawGeometry`), with zero secondary backdrop window and zero background screen capture:

| Texture | Window Class & ExStyles | Runtime Backend (`SyncBackdropBackend`) |
| :--- | :--- | :--- |
| **`TaskbarGlass`** (Default) | `WinRings.Overlay.v1`<br/>`WS_EX_NOREDIRECTIONBITMAP \| WS_EX_TOOLWINDOW \| WS_EX_NOACTIVATE \| WS_EX_TOPMOST` | `TaskbarComposition`: `AcrylicBackdrop` (`Windows::UI::Composition` `HostBackdropBrush` + `dwmcore` effect graph clipped by an antialiased DXGI alpha-mask swap chain). Falls back automatically to `MatteDComp` if `HostBackdrop` is unavailable. |
| **`PureMatte`** | `WinRings.Overlay.v1`<br/>`WS_EX_NOREDIRECTIONBITMAP \| WS_EX_TOOLWINDOW \| WS_EX_NOACTIVATE \| WS_EX_TOPMOST` | `MatteDComp`: Direct2D solid/translucent fill + DirectComposition foreground (zero blur, zero noise). |

---

## 2. 3D Glass Bezels & Foreground (`RingOverlay::Render`)

Perimeter lighting wraps the exact antialiased geometry using `RingMaterialSpec` tokens from `RingThemeEngine.h` for both neutral and custom surface colors (`onePx = 1.0f / max(0.5f, dpiScale)`):

1. **Top-Lit 3D Outer Glass Bezel** (`onePx` width centered flush on `outerR`, vertical linear gradient stops `0.0 / 0.52 / 1.0` from `tc.outerBezelTop/Mid/Bot`).
2. **Optically Recessed 3D Inner Bevel** (`onePx` width centered flush on `holeR`, inverted catch-light stops `0.0 / 0.52 / 1.0` from `tc.innerBezelTop/Mid/Bot`).
3. **Curved Arc Bevel (`DrawCurvedArcTrack`)** (`onePx` vertical gradient centered directly on the exact arc capsule boundary).
4. **Anti-Banding Frosted Grain (`useNoise`)** — Applied only when `m_noiseBrush != nullptr && tc.noiseOpacity > 0.002f` (`TaskbarGlass` uses a subtle `0.005–0.010` velvety grain; `PureMatte` uses `0.0`).

---

## 3. Multi-Texture Engine & Decoupled Color (`src/shared/RingThemeEngine.h`)

`ComputeRingMaterial(cfg, dpiScale)` decouples **Surface Texture** (`SurfaceTexture`) from **Surface Color** (`useCustomSurfaceColor`, `surfaceColor`, `lightDarkMode`, `autoLightDark`) and **Highlight Accent** (`accentColor`, `autoWindowsAccent`):

| Surface Texture | Runtime Backend | Optical Recipe (`g = glassLevel / 100.0f`) |
| :--- | :--- | :--- |
| **`TaskbarGlass`** (Default) | `TaskbarComposition` (`AcrylicBackdrop`) | Wide silky diffusion (`blurSigma`: `28 -> 54 -> 0`), rich color bleed (`saturation`: `1.38 -> 1.12`), deep luminosity wash (`0.35 -> 0.84 -> 0`), `tintAlpha`: `0.12 + 0.76*g`, subtle `0.010` anti-banding frost |
| **`PureMatte`** | `MatteDComp` (Direct2D + DComp) | Zero blur (`blurSigma = 0`), zero grain (`noiseOpacity = 0`), clean `tintAlpha = 0.14 + 0.84*g` |

Either texture can be combined freely with neutral Dark/Light, `Auto System` Light/Dark (`AppsUseLightTheme`), or any custom `#RRGGBB` surface color (`surfaceColor`), while `isLightText` adapts automatically via relative luminance (`0.2126*R + 0.7152*G + 0.0722*B < 142`).

Legacy configs specifying `"surfaceTexture": "A4SAcrylic"` or `"A4S"` migrate automatically to `TaskbarGlass` on load.

---

## 4. `dwmcore` `TaskbarGlass` Pipeline Details (`AcrylicBackdrop.cpp`)

`AcrylicBackdrop.cpp` runs `GaussianBlur(blurSigma) -> Saturation -> Blend(luminosity) -> Composite(SOURCE_OVER, tint)` inside `Windows::UI::Composition`:
- **Active Appearance on `WS_EX_NOACTIVATE`:** Uses `SetWindowCompositionAttribute(..., WCA_FORCE_ACTIVEWINDOW_APPEARANCE)` so the unfocused overlay retains live `HostBackdropBrush` blur.
- **Strict Tree Graph:** Zero shared parent DAG nodes inside `dwmcore`.
- **`CLSID_D2D1Flood` `Color`:** Pass **STRAIGHT RGBA** `{ r, g, b, a }` (`dwmcore` premultiplies internally).
- **`CLSID_D2D1Blend` `Mode`:** Pass **`D2D1_BLEND_MODE_COLOR`** with `{ backdropStage, lumFlood }` to preserve wallpaper hue/saturation while applying `luminosityAlpha`.
- **Clean Backend Switching:** Switching from `TaskbarGlass` to `PureMatte` calls `m_impl->target.Close()` and resets `DWMWA_USE_HOSTBACKDROPBRUSH` + `DwmExtendFrameIntoClientArea({0,0,0,0})` before attaching `IDCompositionTarget`.
