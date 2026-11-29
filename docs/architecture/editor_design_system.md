# ANTERAY Editor Design System Specification

## 1. Design Philosophy

The **ANTERAY Editor Design System** defines a restrained, precise, flat visual language built for technical 3D engine workflows:

- **Clarity & Restraint**: Calm graphite/paper surfaces with minimal visual noise; color is reserved for active focus, selection, and semantic status.
- **Sharp Precision Geometry**: `0 px` window rounding for seamless docking and `2–3 px` corner radius for frames, tabs, and popups—never bubbly or skeuomorphic.
- **Flat, Deliberate Surfaces**: Clear surface layering separated by thin `1 px` borders and subtle `2 px` splitters rather than heavy drop shadows or gradients.
- **8-Point Spacing & Hierarchy**: Consistent alignment, readable information density, and structured typography roles across every panel.
- **Instant Runtime Theming**: Full support for **ANTERAY Dark** (default), **ANTERAY Midnight**, and **ANTERAY Light** sharing identical geometry, spacing, typography, and motion tokens, switchable live without restarting.

---

## 2. Visual Tokens

All design tokens live in [`editor/include/editor/editor_theme.h`](../../editor/include/editor/editor_theme.h) and are applied to Dear ImGui in [`editor/src/editor_theme.cpp`](../../editor/src/editor_theme.cpp).

### 2.1 Color Tokens (`ThemeColors` & `Color4f`)

`Color4f` stores normalized RGBA floats with `toRgba32()`, `withAlpha()`, ITU-R BT.709 `luminance()`, and `isLight()` helpers.

| Category | Tokens | Role |
| :--- | :--- | :--- |
| **Surfaces** | `backgroundDarkest`, `backgroundApp`, `backgroundWorkspace`, `backgroundPanel`, `surfaceHeader`, `surfaceElevated`, `surfacePopup`, `surfaceCard`, `surfaceHighlight`, `surfaceDisabled` | Layered depth from outer shell/status bar to elevated inputs and popups |
| **Typography** | `textPrimary`, `textSecondary`, `textMuted`, `textDisabled`, `textInverse` | High-contrast content, property labels, hints, disabled items, and inverse text on accents |
| **Borders & Splitters** | `borderSubtle`, `borderMedium`, `borderFocus`, `borderActive`, `borderDisabled`, `splitterNormal`, `splitterHovered`, `splitterActive` | Thin `1 px` rules, focus rings, and `2 px` dock splitters |
| **Scrollbars** | `scrollbarTrack`, `scrollbarThumb`, `scrollbarThumbHovered`, `scrollbarThumbActive` | Low-noise scroll tracks and interactive thumbs |
| **Interactive & Accent** | `buttonNormal/Hovered/Active`, `buttonPrimary/Hovered/Active`, `accentPrimary/Hovered/Active/Subtle`, `selectionActive` | Normal, hover, active, focused, and selected control states |
| **Transport & Status** | `transportPlay/Pause/Resume/Step/Stop`, `statusSuccess/Warning/Error/Info`, `colorAxisX/Y/Z/W`, `badge*` | Simulation state, diagnostics, 3D axes, and asset format badges |

### 2.2 Geometry & Spacing Tokens (`ThemeMetrics`)

| Token | Value | Purpose |
| :--- | :--- | :--- |
| `kMenuBarHeight` / `kToolbarHeight` / `kStatusBarHeight` / `kTabBarHeight` | `28 / 40 / 24 / 26 px` | Editor shell chrome proportions |
| `kWindowRounding` | `0.0 px` | Seamless docked windows |
| `kChildRounding` / `kFrameRounding` / `kTabRounding` / `kScrollbarRounding` / `kGrabRounding` | `2.0 px` | Crisp, sharp widget geometry |
| `kPopupRounding` | `3.0 px` | Menus, tooltips, and modals |
| `kWindow/Child/Popup/Frame/TabBorderSize` | `1.0 px` | Thin deliberate borders |
| `kButtonHeightStandard` / `kButtonHeightCompact` / `kInputHeightStandard` | `24 / 20 / 22 px` | Compact, aligned control heights |
| `kSplitterSize` / `kScrollbarSize` / `kGrabMinSize` | `2 / 10 / 8 px` | Dock splitters and scrollbars |
| `kIconSizeSmall` / `kIconSizeStandard` / `kIconSizeLarge` | `12 / 14 / 18 px` | Consistent icon sizing |
| `kSpacingXXS..XXL` | `2, 4, 6, 8, 12, 16, 24 px` | 8pt spacing scale (`WindowPadding=8`, `FramePadding=6x4`, `ItemSpacing=6x4`) |

### 2.3 Typography Tokens (`ThemeTypography` & `EditorFontRole`)

- `kHeadingSize`: `15.5 px` (`EditorFontRole::Heading`)
- `kBodySize`: `13.5 px` (`EditorFontRole::Body`, default)
- `kSecondarySize`: `12.0 px` (`EditorFontRole::Secondary`)
- `kMonospaceSize`: `13.0 px` (`EditorFontRole::Monospace`)
- `kNumericSize`: `12.5 px`
- `kMinFontScale` / `kMaxFontScale`: `0.75` – `2.00`
- Cross-platform font discovery loads system UI and monospace TTF fonts on Windows (`segoeui.ttf`, `consola.ttf`) and Linux (`NotoSans`, `LiberationSans`, `DejaVuSans`, `DejaVuSansMono`) with safe bitmap fallback.

### 2.4 Motion Tokens (`ThemeMotion`)

Restrained, non-blocking transition timings:
- `kHoverDurationSec`: `0.10 s`
- `kFocusDurationSec`: `0.10 s`
- `kSelectionDurationSec`: `0.12 s`
- `kPopupDurationSec`: `0.14 s`
- `kPanelDurationSec`: `0.16 s`
- Helpers: `clampUnit()`, `easeOutCubic()`, and `stepToward()`.

---

## 3. Interaction States & Theme Behavior

Every interactive control must visually distinguish six states using tokens from `ThemeColors`:
1. **Normal**: `buttonNormal` / `surfaceElevated` with `borderSubtle`.
2. **Hover**: `buttonHovered` / `accentHovered` (interpolated over `kHoverDurationSec`).
3. **Focused**: `borderFocus` outline + `NavHighlight`.
4. **Active / Pressed**: `buttonActive` / `accentActive`.
5. **Selected**: `selectionActive` / `accentSubtle` with `textPrimary`.
6. **Disabled**: `surfaceDisabled`, `borderDisabled`, and `textDisabled`.

**Theme Presets**:
- **ANTERAY Dark** (Default): Graphite/charcoal surfaces (`#191B21` panel), `#0EA5E9` cyan accent, `#F2F4F7` text.
- **ANTERAY Midnight**: Deep obsidian (`#12151B` panel) with `#38BDF8` accent for dark rooms.
- **ANTERAY Light**: Clean studio slate/paper (`#F4F5F8` panel, `#FFFFFF` elevated), `#2563EB` cobalt accent, `#111827` text.

---

## 4. Accessibility & Component Rules

- **Contrast**: `textPrimary` maintains high luminance separation against `backgroundPanel` (`L > 0.8` in Dark, `L < 0.2` in Light), enforced by unit tests.
- **Color-Independent Status**: Status indicators pair color tokens with explicit glyphs/labels (`EditorIcons::kCheck`, `kWarning`, `kError`, `kDot`) rather than relying on color alone.
- **Encapsulation**: Public headers under `editor/include/editor/` expose only POD structs and `EditorFontRole` helpers; `ImGui` types remain confined to `.cpp` files.
