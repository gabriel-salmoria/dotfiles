# Desktop Design System

Philosophy, behavioral grammar, visual specimens, and pre-delivery verification for this desktop (MangoWM, Waybar, Mako, Fuzzel, lock screen, GTK/Qt, and pure-Wayland widgets).

Implementation tokens (color palette, font paths, radii, dimensions) stay separate in [theme.conf](file:///home/gabs/dotfiles/.config/wl-widgets/theme.conf) and [wl_card.h](file:///home/gabs/dotfiles/.config/wl-widgets/wl_card.h). Keep this document independent of any single theme palette.

> **Required before designing, proposing, or editing any UI:**
> 1. Read **Part I** and **Part II** below to ground decisions in the system's principles.
> 2. Open the rendered visual specimens in [design/examples/](file:///home/gabs/dotfiles/design/examples/) (`01`–`06`) and live captures in [design/refs/](file:///home/gabs/dotfiles/design/refs/) via `read_file`.
> 3. Pass both **Gate A (Philosophy)** and **Gate B (Visual Specimens)** in **Part IV** on actual rendered pixels before delivering anything.

---

## Part I · Philosophy & Look-and-Feel

These principles govern every surface, including new components that have no specimen yet. When a design trade-off arises, resolve it from here first.

### 1. Purpose & Locus of Attention
This desktop is a personal utility built around zero idle overhead and direct control. Every surface exists to answer one immediate question about live system state or change one real machine setting, then get out of the way. Because the user's locus of attention belongs to their active applications, system chrome remains quiet, restrained, and subordinate at rest. Conditional indicators vanish completely when nothing is active.

### 2. Physical Model & Materiality
Every window, popover, menu, and notification is a flat, solid, 100% opaque plane. The system rejects simulated optical effects: zero translucency, zero blur, zero drop shadows, zero ambient glow, zero gradients, and zero backdrop dimming behind modals. Stratification is communicated honestly through crisp hairline boundaries and clean opaque layering — transient overlays sit cleanly above the surface beneath them without blurring or obscuring the workspace unnecessarily.

### 3. Spatial Memory & Perceived Stability
People navigate familiar tools through spatial memory and muscle habit rather than re-reading labels on every visit. When geometry shifts unexpectedly, habituation breaks and every interaction turns back into conscious visual search.
* **Overlays never reflow siblings.** Opening a picker or menu floats cleanly on top of the card; underlying rows stay fixed in place.
* **Multi-view frames stay stationary.** Switching views inside a modal holds a steady outer frame height and screen position.
* **Bar popovers anchor geometrically.** Every popover launched from the top bar centers on the horizontal axis of its bar pill (clamped to screen margins), independent of where inside the pill the pointer happened to click.

### 4. Data-Ink Ratio & Smallest Effective Difference
Every visible border, background fill, icon, and word must either communicate live system state or enable an action. Purely decorative containers, explanatory filler copy, and redundant chrome reduce clarity and get stripped away.

Visual hierarchy relies on the smallest contrast that still reads effortlessly at a glance:
* **Ink and weight** carry rank: bright bold ink for titles and active items, standard ink for selectable items, muted ink for metadata and inactive controls.
* **Structure and selection stay monochrome.** Active tabs, active workspaces, selected rows, and focused window frames use neutral ink and subtle flat fills.
* **Signal color stays scarce.** The single accent token is reserved strictly for continuous live values, ongoing active states, or urgent attention (slider levels, active switches, playing media, active recording, performance boost, focused wallpaper selection, critical alerts). Using the accent color for ordinary selection or decoration destroys its signal value.

### 5. Friction & Honesty
Eliminate unproductive excise: launch instantly, switch states in one click, reflect changes immediately, and omit hover essays, shortcut cheat-sheet footers, and confirmations for reversible operations.

Keep deliberate friction strictly where an unintended click has real cost:
* **Destructive actions** (forgetting a network, unpairing Bluetooth, deleting clipboard entries) use a quiet hover `×` that transitions into a two-step inline confirmation.
* **Persistent preferences vs. temporary state** stay separated so a casual adjustment never overwrites a long-term default (for example, left-clicking an audio device switches the current output immediately, while right-clicking moves the persistent saved default).

Honesty applies to state as much as visuals: never style a non-interactive element to look clickable, never show the same state marker on two rows simultaneously, and never display optimistic UI state that disagrees with the underlying OS subsystem.

### 6. Unified Density & Thoroughness
Top-bar popovers and centered modals share one composed, middle-ground rhythm — dense enough to scan quickly without collapsing into cramped terminal walls of text, and paced cleanly without inflating into padded web cards. Centered modals carry wider scope (more sections or visual grids) while keeping the exact same row cadence, typographic hierarchy, and restraint as compact popovers. Edge cases — long UTF-8 truncation, empty states, full settled opacity, exact column alignment — receive the same attention as default states.

---

## Part II · Behavioral & Structural Grammar

Translating the philosophy above into repeatable mechanics across the OS:

* **Single-plane division:** Place content directly on the primary background divided by full-bleed hairline rules and strict left/right column alignment. Omit nested lighter sub-cards around list items and stacked boxes inside boxes.
* **View & preset switching:** Highlight only the active label with a subtle flat neutral fill (consistent across Waybar workspaces, Display presets, and multi-view modals). Omit outer bordered pill wrappers and underline bars.
* **Dot-led list rows:** Use a solid left dot to indicate what is currently active right now. Reserve category icons for actions a dot cannot convey (mute, media transport, equalizer, expand/collapse) rather than repeating speaker/headphone glyphs on every row.
* **Saved persistent default:** Mark the single saved default device with one quiet right-side pin (`󰐃`). Hovering another row reveals hover fill and mute only — never a second pin or a written `"default"` badge. Right-click moves `󰐃`.
* **Pickers & choosers:** Render triggers cleanly inline as text + subtle chevron at rest (no bordered form `<select>` box); on click, open a solid opaque floating overlay card with a crisp hairline border above sibling rows.
* **Media transport & timeline:** Render an invariant 2-row `NowPlaying` atom across popovers, modals, and phone companion: `[•] Title — Artist` with bare honest transport glyphs (`󰒮`, `󰏤`/`󰐊`, `󰒭`) above a full-width `2 px` monochrome hairline timeline flanked by `mm:ss` (thumbless at rest, `3 px` + scrub dot on hover/drag, hidden on live streams). Never overload skip arrows with `±10s` seeking: `󰒮` goes to previous track (or jumps to `0:00` on standalone seekable media), and `󰒭` dims (`#3f3f46`) and turns non-interactive when `CanGoNext` is false. Inside expanded mixers, prepend a single 3-column app row (`App Name` · compact rose volume slider · quiet `Route ⌄`, swapping to live `%` only while hovering/dragging) above the unchanged `NowPlaying` atom so volume stays physically separated from the timeline.
* **Quiet chrome & notifications:** Zero Waybar hover tooltips, zero shortcut cheat-sheet footers, zero redundant English status words (`active`, `paired`, `saved`, `default`). Keep every notification toast uniform in width, height, thumbnail aspect, and concise single-line body, anchored clear of top-bar popovers and window borders.
* **Motion:** Use an ultra-brief, symmetric opacity fade on surface entry and exit purely to soften hard cuts. Hover highlights, clicks, tab switches, and slider drags snap on the immediate frame with zero bounce, spring, or lag.

---

## Part III · Visual Specimens & Live References

Inspect these rendered PNGs directly with `read_file` before designing or auditing any surface.

### Good vs. Avoid Specimens ([design/examples/](file:///home/gabs/dotfiles/design/examples/))
Rendered with the exact desktop font (`JetBrainsMono Nerd Font`) and Cairo primitives:

| Specimen | Demonstrates |
| :--- | :--- |
| [01_tabs.png](file:///home/gabs/dotfiles/design/examples/01_tabs.png) | Flat active tab fill over full-bleed hairline vs. bordered Shadcn pill wrappers and KDE underline bars |
| [02_rows_and_defaults.png](file:///home/gabs/dotfiles/design/examples/02_rows_and_defaults.png) | Left-dot current + single right `󰐃` pin vs. duplicate `"default"` hover labels, text badges, and left-column icon clutter |
| [03_pickers.png](file:///home/gabs/dotfiles/design/examples/03_pickers.png) | Quiet resting trigger + floating opaque overlay (zero shift) vs. bordered `<select>` boxes and layout-shifting inline drawers |
| [04_sections_and_media.png](file:///home/gabs/dotfiles/design/examples/04_sections_and_media.png) | Single-plane full-bleed hairlines + bare `󰒮 󰏤 󰒭` arrows vs. nested grey sub-cards and `-10`/`+10` text chips |
| [05_chrome_and_toasts.png](file:///home/gabs/dotfiles/design/examples/05_chrome_and_toasts.png) | Uniform toasts and monochrome selection vs. mismatched file-path alerts, shortcut footers, and decorative accent tinting |
| [06_density_and_hierarchy.png](file:///home/gabs/dotfiles/design/examples/06_density_and_hierarchy.png) | Unified middle-ground density across popovers and modals vs. airy SaaS marketing padding and cramped TUI walls of text |

### Canonical Live Desktop Captures ([design/refs/](file:///home/gabs/dotfiles/design/refs/))
* [waybar.png](file:///home/gabs/dotfiles/design/refs/waybar.png) — Top bar chrome: flat active workspace fill, calm monochrome pills, zero tooltips, conditional status hidden at rest.
* [wallpick.png](file:///home/gabs/dotfiles/design/refs/wallpick.png) — Centered modal benchmark: solid opaque plane, minimal query/count header, zero instructional footer.
* [popover_display.png](file:///home/gabs/dotfiles/design/refs/popover_display.png) — Mixed-control popover: composed middle-ground density, hairline divisions, flat neutral preset highlights.
* [popover_audio.png](file:///home/gabs/dotfiles/design/refs/popover_audio.png) — Compact audio popover: dot-led rows and bare `󰒮 󰏤 󰒭` transport controls.
* [lockwl_swiss_left.png](file:///home/gabs/dotfiles/design/refs/lockwl_swiss_left.png) — Lock screen (Swiss Left): asymmetric composition, typographic restraint, uncluttered canvas.

---

## Part IV · Dual Pre-Delivery Verification Gate (Blocking)

Before showing any HTML preview, finishing a widget edit, or claiming a UI change is complete, capture and visually inspect the rendered output at full settled opacity and pass **both** gates below.

**If any check in Gate A or Gate B fails, stop and fix it before responding. Never deliver generic AI/web-styled UI to the user.**

### Gate A · Philosophical Fidelity (Catches Novel / Unseen AI Slop)
1. **Palette-swap test:** Mentally recolor the interface white and blue — would it look like a generic Tailwind/Shadcn website modal or SaaS settings popup? If yes, reject and strip back to native desktop structure.
2. **Data-ink test:** Point to every border, box, fill, icon, and word. Can any of them be removed without losing real system state or affordance? If yes, remove it.
3. **Smallest effective difference:** Is any highlight, divider, tab indicator, or color louder than necessary to be immediately legible?
4. **Spatial memory test:** Does opening any picker shift sibling rows, does switching views resize the frame, or does a bar popover move horizontally depending on where inside the pill you clicked?
5. **Honesty & friction test:** Are current vs. persistent states visually distinct and never duplicated on hover? Does displayed UI state match the actual underlying subsystem? Is confirmation limited strictly to destructive actions?
6. **Unified density test:** Does a centered modal keep the same composed rhythm and typographic discipline as a top-bar popover?

### Gate B · Specimen & Pixel Inspection
- [ ] Visually compared settled full-opacity render directly against [01_tabs.png](file:///home/gabs/dotfiles/design/examples/01_tabs.png) through [06_density_and_hierarchy.png](file:///home/gabs/dotfiles/design/examples/06_density_and_hierarchy.png) — zero overlap with any red **AVOID** pattern.
- [ ] Zero transparency/fade-capture glitches, zero text clipping or overlap, clean UTF-8 ellipsis truncation, crisp aligned columns and full-bleed hairlines.
- [ ] Consistent with the live surfaces in [design/refs/](file:///home/gabs/dotfiles/design/refs/).
