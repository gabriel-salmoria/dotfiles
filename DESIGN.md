# Desktop Design System

A concise, theme-agnostic UI/UX contract for MangoWM, Waybar, Mako, Fuzzel, Foot, GTK/Qt, and all pure-Wayland `wl_card.h` widgets. Every widget reads semantic tokens from `~/.config/wl-widgets/theme.conf` rather than hardcoding colors.

---

## 1. Philosophy

* **Solid OLED obsidian.** 100% opaque `#09090b` surfaces everywhere, hairline `1px` borders, quiet negative space, and a single signal color. Zero transparency, zero blur, zero drop shadows, zero gradients, zero glow.
* **OS-native, never instructional.** No cheat-sheet footers (`esc: close`, `r-click: forget`), no redundant text badges (`active`, `paired`, `saved`), no fake hollow radio rings. Affordances live cleanly in headers, hover fills, and familiar icons.
* **Instant and stateless.** Pure Wayland (`wl_card.h`), 0 MB idle, 0% idle CPU.
* **Keyboard and pointer first-class.** Every list supports `↑`/`↓`/`j`/`k`/`Enter`/`Esc`; every Waybar pill anchors its compact popover directly beneath itself and switches in one click.

---

## 2. Surface Tiers

| Tier | Examples | Border | Radius | Opacity |
| :--- | :--- | :--- | :--- | :--- |
| **Bar Chrome** | Waybar pills | `1px border` (`#e4e4e7` on hover) | `8px` *(inner `#workspaces`: `6px`)* | `100%` |
| **Toasts** | Mako notifications | `1px border` (`accent` critical) | `10px` | `100%` |
| **Anchored Popover** | Calendar, Audio, Bluetooth, Wi-Fi, Brightness, Power, System *(left-click)* | `1px border` (half-px crisp) | `10px` *(inner rows/btns: `6px`)* | `100%` |
| **Centered Modal** | `wallpick`, `fuzzel`, Audio/BT/Wi-Fi `--full` *(right-click)* | `1px border` | `12px` *(inner items: `6–7px`)* | `100%` |
| **Tiled Windows** | `foot`, `Zed`, `Dolphin`, browsers | `2px` (`border` idle / `fg` focused) | `10px` | `100%` |

---

## 3. Semantic Color Roles (`~/.config/wl-widgets/theme.conf`)

* **`bg`** — Primary solid surface (`#09090b`, `100%` opaque).
* **`surface` / `surface_hover`** — Recessed track (`#141417`) and unified in-card hover/selection fill (`#1c1c22`).
* **`border` / `border_hover`** — Hairline structure (`#27272a`); brightens on hovered Waybar pills and focused windows (`#e4e4e7`).
* **`fg` / `fg_bright` / `muted`** — 3-step ink hierarchy: body text (`#e4e4e7`), headers & active items (`#fafafa`), secondary metadata (`#71717a`).
* **`accent` / `accent_fg`** — Single signal color (`#f472b6`). Reserved strictly for continuous/state signals (slider fill, toggle switch, today pill, focused wallpaper frame, performance boost, critical urgency). Active list items stay calm with a solid `fg_bright` white dot.
* **`warn`** — Caution states only (e.g., low battery).

---

## 4. Typography & Layout

* **System UI font:** `JetBrainsMono Nerd Font` (`Medium 500` body + `SemiBold 600` headers, active rows, and Waybar pills) with cap-height optical centering and UTF-8 `…` ellipsis truncation.
* **No footers.** Every `wl_card` widget is a single quiet header (title left, live state / compact icon controls right) over flat content directly on `bg`.
* **Hover & selection:** Outer Waybar pills brighten their `1px` border; every row, button, and list item *inside* a card or menu (`wl_card`, `fuzzel`, `Waybar #workspaces`) uses the same quiet `surface_hover` (`#1c1c22`) filled pill.

---

## 5. Interaction Contract

* **One-click bar switching:** Popovers leave Waybar click-through and share a single active lock (`$XDG_RUNTIME_DIR/wl-popover.pid`)—re-clicking the same pill closes it; clicking another pill switches immediately; clicking anywhere below the bar dismisses it.
* **Pill-centered anchoring:** Compact popovers anchor directly below the clicked Waybar pill (clamped to screen margins) at `y = 32px`—a crisp `4px` gap below the bar, cleanly clearing tiled window borders.
* **Left-click vs Right-click:** Left-click opens the compact popover; right-click on bar pills opens the centered `--full` view. Destructive actions (forgetting a Wi-Fi network or unpairing a BT device) use an explicit hover `×` button—never an unconfirmed right-click.
