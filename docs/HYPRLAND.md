# Hyprland & Omarchy Integration Guide

WSML is designed from the ground up for **Hyprland (`0.56+`)** and **Omarchy** on Arch Linux.

---

## Automatic Runtime Rules

When `wsmld` starts inside an active Hyprland session (`$HYPRLAND_INSTANCE_SIGNATURE` is set), `RootlessCompositor` registers non-destructive runtime window rules using Hyprland 0.56's Lua API (`hyprctl eval`) without modifying any files in `~/.config/hypr/` or `/usr/share/omarchy/`:

- **`wsml.app.*` (Mac application windows):**
  - **Float mode (default):** `float = true, border_size = 0, no_blur = true, opaque = false` — preserves macOS traffic lights, unified toolbars, and premultiplied-alpha rounded corners without rectangular blur/border boxes.
  - **Tile mode (optional):** `float = false, no_blur = true, opaque = false` — tiles Mac apps into Hyprland's dwindle/master layouts and forwards `xdg_toplevel.configure` dimensions into macOS (`System Events`) to resize the guest window dynamically.
- **`wsml.popup` (Menus, sheets, dropdowns):**
  - Anchored via `xdg_popup` (`xdg_positioner` with `SLIDE_X | SLIDE_Y` constraint adjustment) when attached to a parent window, or floated borderlessly when standalone.

You can switch between **Float** and **Tile** live at any time in **WSML → Settings → Desktop & Hyprland → Hyprland windows**.

---

## Optional Static Hyprland Configuration

If you want static rules in your personal `~/.config/hypr/hyprland.conf` (or `~/.config/hypr/windows.conf` on Omarchy), add:

### Hyprland 0.56+ Lua Config (`windows.lua` style)

```lua
if hl and hl.window_rule then
  hl.window_rule {
    name = "wsml-manager",
    match = { class = "^wsml$" },
    float = true,
    center = true,
    size = { 1280, 820 },
  }

  hl.window_rule {
    name = "wsml-mac-apps",
    match = { class = "^wsml\\.app\\..*" },
    float = true,
    border_size = 0,
    no_blur = true,
    opaque = false,
  }
end
```

### Classic `hyprland.conf` Syntax (Hyprland ≥ 0.53)

```ini
windowrule = float on, center on, size 1280 820, match:class ^(wsml)$
windowrule = float on, border_size 0, no_blur on, match:class ^(wsml\.app\..*)$
```

---

## Keyboard Shortcuts on Hyprland

Hyprland and Omarchy bind `Super` heavily (`Super + Space` launcher, `Super + W` close window, `Super + 1..9` workspaces). If macOS `Command` were mapped to `Super`, pressing `Command+W` or `Command+Space` would trigger Hyprland instead of your Mac app.

By default, WSML maps:
- **Linux `Ctrl` → macOS `Command` (`⌘`)**: `Ctrl+C`, `Ctrl+V`, `Ctrl+X`, `Ctrl+Z`, `Ctrl+S`, `Ctrl+T`, `Ctrl+W`, `Ctrl+F`, and `Ctrl+Q` all act as standard Mac `⌘` shortcuts inside streamed Mac windows.
- **Linux `Super` → macOS `Control` (`⌃`)** (for any combinations Hyprland passes through).
- **Linux `Alt` → macOS `Option` (`⌥`)**.

To disable this swap and use raw physical modifier positions, toggle **Keyboard shortcuts → Native** in WSML Settings (or create `~/.local/share/wsml/runtime/config/no-ctrl-swap`).

---

## Fractional Scaling & Multi-Monitor Notes

- WSML implements both `wp_fractional_scale_v1` and `wp_viewporter` so windows remain crisp on 4K displays running at `1.5×` or `2.0×` scale (such as Omarchy's default Retina-class scaling) without XWayland blur.
- Dragging any smooth area of a Mac app's titlebar or unified toolbar initiates a native Wayland compositor move (`xdg_toplevel_move`), allowing you to drag Mac app windows seamlessly across monitors of different refresh rates and scales.
- Clicking the macOS yellow minimize button calls `xdg_toplevel_set_minimized`; clicking the red close button sends `⌘W` to the Mac app (and automatically quits the app inside macOS 2.5 seconds after its last window closes).

---

## Omarchy Theme Sync

When running on Omarchy, `wsmld` reads `~/.local/state/omarchy/current/theme/colors.toml` via `GET /api/theme` and applies your active Omarchy theme's `accent` color directly to `wsml-manager`.
