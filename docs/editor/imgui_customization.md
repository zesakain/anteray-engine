# ANTERAY Dear ImGui Core Customization

## 1. Integration & Maintenance Strategy

ANTERAY builds Dear ImGui (`v1.91.8-docking`) from upstream via CMake `FetchContent` in [`editor/CMakeLists.txt`](../../editor/CMakeLists.txt) and isolates all ANTERAY modifications using two mechanisms:

1. **Compile-Time Configuration (`IMGUI_USER_CONFIG`)**:
   - [`editor/src/anteray_imconfig.h`](../../editor/src/anteray_imconfig.h) defines `ImDrawIdx` as `unsigned int` and enables `ANTERAY_IMGUI_CUSTOMIZATION 1`.
2. **Version-Pinned Patch Set**:
   - [`editor/patches/imgui/v1.91.8-docking/0001-anteray-core-ui.patch`](../../editor/patches/imgui/v1.91.8-docking/0001-anteray-core-ui.patch) is applied idempotently by `editor/CMakeLists.txt` at configure time via `git apply`.
   - Every upstream modification is guarded by `#ifdef ANTERAY_IMGUI_CUSTOMIZATION` so stock ImGui behavior remains intact and rebasing is straightforward.

---

## 2. Modified Upstream Files & Behavior

| Upstream File | Function(s) | Customization |
| :--- | :--- | :--- |
| `imgui.cpp` | `RenderFrame`, `RenderFrameBorder` | Removes stock `BorderShadow` offset double-stroke for flat `1 px` precision borders. |
| `imgui.cpp` | `RenderNavCursor` | Renders a `1.5 px` keyboard focus ring with subtle `0.22` alpha outer halo. |
| `imgui.cpp` | `DockContextEndFrame` (docking preview) | Draws a crisp `1.5 px` accent outline around docking drop preview rectangles. |
| `imgui_widgets.cpp` | `ScrollbarEx` | Insets scrollbar thumbs by `1 px` on the minor axis for slim track framing. |
| `imgui_widgets.cpp` | `Checkbox` | Renders an accent-tinted fill (`0.20–0.34` alpha) and accent border when checked or mixed. |
| `imgui_widgets.cpp` | `RadioButton` | Removes `BorderShadow` double-stroke and highlights active radio rings with `ImGuiCol_CheckMark`. |
| `imgui_widgets.cpp` | `TabItemLabelAndCloseButton` | Applies `0.78` alpha dimming to inactive tab labels for clear active-tab hierarchy. |

---

## 3. ANTERAY UI Layer Integration

- [`editor/src/editor_theme.cpp`](../../editor/src/editor_theme.cpp) drives `TabSelectedOverline`, `TabDimmedSelectedOverline`, `TabBarOverlineSize`, `DockingSeparatorSize`, `DragDropTarget`, `WindowMenuButtonPosition`, and `HoverStationaryDelay` from `ThemeColors`, `ThemeMetrics`, and `ThemeMotion`.
- [`editor/src/ui_helpers.cpp`](../../editor/src/ui_helpers.cpp) consumes `ThemeColors::colorAxisX/Y/Z` and `textInverse` rather than hardcoded axis RGBA literals.

---

## 4. Incorporating Upstream ImGui Updates

1. Update `GIT_TAG` in `editor/CMakeLists.txt`.
2. Delete `build/<preset>/_deps/imgui-src` and run `cmake --preset editor` to test patch application.
3. If a hunk conflicts, resolve in `_deps/imgui-src`, export a fresh patch with `git -C build/editor/_deps/imgui-src diff --output=editor/patches/imgui/<new-tag>/0001-anteray-core-ui.patch`, and rebuild/test `editor`.
