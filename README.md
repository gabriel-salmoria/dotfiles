# Minimal MangoWM Dotfiles

Monochrome dark (`#0f110d` / `#d6d6d6`), zero-blur, zero-tray-applet Wayland setup built on **MangoWM** (`wlroots` + `SceneFX`), with clean monochrome dark theming (`adw-gtk3-dark` + CSS overrides, `Kvantum/mono-dark`, `kdeglobals`, `Tela-circle-dracula`, `Bibata-Modern-Ice`) and optional configs for **Neovim**, **Zsh/Starship**, **Dolphin**, **btop**, **fastfetch**, **Zathura**, **ncspot**, **Zed**, **EasyEffects**, and **GameMode**.

## Repository Layout

| Group | Configs | Notes |
| :--- | :--- | :--- |
| **`desktop`** | `mango`, `waybar`, `foot`, `kanshi`, `fuzzel`, `mako`, `swayidle`, `swaylock`, `satty`, `xdg-desktop-portal`, `mimeapps.list`, `xdg-terminals.list` | Core WM (dwindle, 2px rounded borders, smooth animations, `blur=0`, Bibata cursor, modal window rules), 4-stage idle/DPMS (`wlopm`), zero-polling bar, auto HDMI profiles, full Hyprland keybind port, optional bloat service masking |
| **`themes`** | `dolphinrc`, `baloofilerc`, `kdeglobals`, `qt6ct`, `Kvantum`, `gtk-3.0`, `gtk-4.0`, `menus` | Clean `adw-gtk3-dark` + 25-line CSS monochrome overrides, `mono-dark` Kvantum + AMOLED Dolphin (Baloo off → 0 MB idle), `gsettings` dark preference |
| **`nvim`** | `nvim` | Your Lazy.nvim Lua config, snippets, and templates |
| **`shell`** | `zsh`, `starship`, `btop`, `fastfetch`, `zathura`, `ncspot`, `.gitconfig` | Clean HyDE-free `zsh` (API keys in gitignored `~/.config/zsh/secrets.zsh`) and HyDE-free `fastfetch` |
| **`extras`** | `zed`, `easyeffects`, `gamemode.ini` | Zed editor settings, EasyEffects presets, and AMD Vega Lucienne GPU clock config |

## Install

Run the interactive installer (asks per group whether to install packages and/or symlink configs):
```bash
./install.sh
```

Useful flags:
```bash
./install.sh --dry-run                    # Preview everything without touching your system
./install.sh --no-packages                # Only symlink configs (skip pacman/AUR)
./install.sh --only desktop,themes,nvim   # Run only specific groups
./install.sh --yes                        # Accept defaults non-interactively
```

Existing files in `~/.config` are backed up automatically to `~/.config-backup-<timestamp>` before symlinking.

## Testing Side-by-Side

Validate MangoWM config syntax before logging in:
```bash
mango -c ~/.config/mango/config.conf -p
```

Select **Mango** at SDDM to test safely alongside HyDE.
