---
description: Enforces the Desktop Design System (Philosophy, Visual Specimens, and Dual Verification Gate) for all UI work in dotfiles.
---

# Desktop UI & Design Rule

Before designing, previewing, or editing any UI surface (Waybar, Mako, Fuzzel, lock screen, GTK/Qt, HTML mockups, or `.config/wl-widgets/`):

1. **Read [DESIGN.md](file:///home/gabs/dotfiles/DESIGN.md)** — internalize **Part I (Philosophy)** and **Part II (Grammar)**, not just individual component rules.
2. **Inspect the visual specimens via `read_file`:** open [design/examples/](file:///home/gabs/dotfiles/design/examples/) (`01_tabs.png` through `06_density_and_hierarchy.png`) and relevant captures in [design/refs/](file:///home/gabs/dotfiles/design/refs/).
3. **Do not single-shot broad UI redesigns** when look, feel, or interaction semantics are unsettled — align concisely first.
4. **Enforce Part IV (Dual Pre-Delivery Verification Gate):** capture and visually inspect the rendered output at full settled opacity and pass both **Gate A (Philosophy / Palette-Swap / Data-Ink / Spatial Stability / Honesty)** and **Gate B (Specimen & Pixel Check)**. If either gate fails or anything feels like a generic AI/web popup, stop and redesign before responding.
5. **Implementation invariants:** compile all C widgets with `-O2 -Wall -Wextra -Werror` (0 MB idle). Validate MangoWM edits with `mango -c ~/.config/mango/config.conf -p` (values ≤ 255 bytes) and reload via `mmsg dispatch reload_config`.
