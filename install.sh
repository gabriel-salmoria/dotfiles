#!/usr/bin/env bash
set -euo pipefail

if [[ ${EUID:-$(id -u)} -eq 0 ]]; then
  echo "Do not run this script as root or with sudo. Run './install.sh' as your normal user." >&2
  exit 1
fi

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="$REPO_DIR/.config"
DEST_DIR="${XDG_CONFIG_HOME:-$HOME/.config}"
BACKUP_DIR="$HOME/.config-backup-$(date +%Y%m%d-%H%M%S)"

DRY_RUN=0
AUTO_YES=0
SKIP_PACKAGES=0
ONLY_GROUPS=""

# =============================================================================
# PART 1: MANDATORY OS PLUMBING, LUKS/LOGIN & WAYLAND DESKTOP CORE
# 100% official Arch extra repos. 1 tool per job, 0 tray applets, 0 MB login UI.
# =============================================================================

# Hardware firmware & AMD GPU drivers (0 MB runtime overhead for ucode/sof)
HW_PKGS=(
  amd-ucode        # AMD Ryzen CPU microcode security/stability fixes
  sof-firmware     # Built-in laptop microphone & speaker firmware
  mesa             # OpenGL / Wayland + VA-API video acceleration
  vulkan-radeon    # AMD Vulkan driver (RADV)
)

# Boot-time LUKS2 unlock + single-password login (0 MB UI post-login)
LOGIN_PKGS=(
  plymouth         # Graphical dark LUKS2 unlock at boot (exits to 0 MB)
  greetd           # ~1.5 MB daemon: [initial_session] launches mango once on boot
  greetd-tuigreet  # Monochrome TUI fallback on logout (exits to 0 MB)
)

# Core Linux desktop services (audio, Wi-Fi, Bluetooth, USB mounts, user dirs)
OS_PLUMBING_PKGS=(
  pipewire-pulse   # Pulls pipewire + wireplumber; PulseAudio compatibility
  pipewire-alsa    # Routes ALSA apps into PipeWire
  iwd              # Minimal Wi-Fi daemon (~3.6 MB RSS, used by wifipick)
  wireguard-tools  # Zero-overhead kernel WireGuard CLI (used by wg-switch & vpnpick)
  systemd-resolvconf # Bridges wg-quick DNS = 10.2.0.1 into systemd-resolved (0 DNS leaks)
  bluez            # Bluetooth daemon (bluetoothd)
  polkit           # Privilege authorization daemon (paired with our ~3 MB polkit-wl agent)
  earlyoom         # ~0.4 MB per-PID OOM guard (prevents freezes before thrashing)
  nftables         # Zero-overhead kernel stateful firewall (0 MB userspace)
  pacman-contrib   # paccache.timer weekly pacman cache pruning
  udisks2          # On-demand USB drive mounting in Dolphin
  libnotify        # notify-send CLI for screenshot/toggle toasts
  xdg-user-dirs    # Creates ~/Pictures, ~/Downloads, etc.
)

# Zero-overhead security, sandboxing & hardware TPM2 SSH stack
SECURITY_PKGS=(
  bubblewrap       # Unprivileged namespace sandboxing (appbox + makepkg-box)
  pacutils         # paccheck --sha256sum cryptographic .mtree verification (sysguard)
  arch-audit       # Official Arch Security Tracker CVE checks (sysguard)
  sbctl            # Secure Boot UKI signing & custom key management
  ssh-tpm-agent    # Hardware TPM2-sealed SSH keys (--no-cache)
  zenity           # Native Wayland GTK4 PIN prompt for ssh-tpm-askpass
)

# Minimal Wayland WM & session tools
WM_CORE_PKGS=(
  mangowm                 # Lightweight C compositor (wlroots + SceneFX)
  waybar                  # Event-driven status bar (zero polling scripts)
  foot                    # Fast Wayland-native C terminal
  fuzzel                  # Pure C app launcher + dmenu picker
  swaybg                  # Static wallpaper renderer
  kanshi                  # Automatic HDMI / DP monitor hotplug profiles
  wlr-randr               # Instant display layout switching (used by syspick --displays)
  wdisplays               # 136 KB on-demand GUI monitor arranger
  swaylock                # Screen locker
  swayidle                # 4-stage idle timer (dim -> lock -> DPMS -> suspend)
  wlopm                   # Turns monitors off/on via Wayland power protocol
  brightnessctl           # Laptop backlight control
  playerctl               # Media play/pause/next/prev keys
  grim                    # Wayland screenshot capture
  slurp                   # Interactive region selector
  wf-recorder             # On-demand Wayland screen recorder (Super+Shift+P)
  wl-clipboard            # wl-copy / wl-paste
  wl-clip-persist         # Preserves clipboard contents when source app closes
  cliphist                # Searchable clipboard history (used by clippick)
  imv                     # Fast native Wayland image viewer (0 MB idle)
  mpv                     # Hardware-accelerated VA-API video player (0 MB idle)
  zathura                 # Minimal keyboard-driven PDF viewer (0 MB idle)
  zathura-pdf-mupdf       # MuPDF backend for Zathura
  7zip                    # Archive extraction (.7z, .zip, .tar, .iso)
  unzip                   # Fast .zip extraction
  unrar                   # .rar extraction for Dolphin/Ark/CLI
  xdg-desktop-portal-wlr  # Screen sharing & capture portal (uses syspick --portal-picker)
  xdg-desktop-portal-gtk  # File picker & dark-mode settings portal
  wayland-protocols       # Protocol XMLs for building native wl-widgets
  fd                      # Fast file finder (Super+Shift+E + Neovim telescope)
)

# File manager & monochrome dark theming (Dolphin + GTK3/4)
THEME_CORE_PKGS=(
  dolphin                        # Visual file manager (Baloo disabled -> 0 MB idle)
  kio-extras                     # Dolphin thumbnails, Trash, MTP/network IO
  archlinux-xdg-menu             # Populates Dolphin "Open With" outside Plasma
  kvantum                        # Qt6 dark theme engine (mono-dark)
  adw-gtk-theme                  # Clean dark GTK3 base + our 25-line CSS overrides
  tela-circle-icon-theme-pink    # Icon theme (Void Rose)
  ttf-jetbrains-mono-nerd        # Monospace + Nerd Font glyphs (foot, waybar, fuzzel)
  cantarell-fonts                # Clean UI sans font
  noto-fonts-emoji               # Emoji glyphs for browsers, notifications & terminal
)

MANDATORY_PKGS=(
  "${HW_PKGS[@]}"
  "${LOGIN_PKGS[@]}"
  "${OS_PLUMBING_PKGS[@]}"
  "${SECURITY_PKGS[@]}"
  "${WM_CORE_PKGS[@]}"
  "${THEME_CORE_PKGS[@]}"
)
CORE_AUR_PKGS=()

# =============================================================================
# PART 2: USER APPLICATIONS (ON TOP OF THE OS)
# Cleanly grouped so you can install or skip each category independently.
# =============================================================================

# 2A. Shell, Editor & Dev Toolchain
DEV_PKGS=(
  zsh
  zsh-autosuggestions
  zsh-syntax-highlighting
  zsh-completions
  fzf
  starship           # Your existing zsh prompt (.config/starship/starship.toml)
  neovim
  tree-sitter-cli
  git
  github-cli
  base-devel         # Needed for yay, treesitter parsers, avante.nvim, DKMS
  cmake
  btop
  pnpm
  ripgrep
  curl
)
DEV_AUR_PKGS=(
  autojump           # `j` directory jumper (sourced in .config/zsh/.zshrc)
)

# 2B. Daily Desktop Applications
APP_PKGS=(
  zed
  ttf-ibm-plex       # UI font configured in zed/settings.json
)
APP_AUR_PKGS=(
  zen-browser-bin
  delta-app-bin
)

# 2C. Gaming (built for linux-lts; requires [multilib])
GAMING_PKGS=(
  gamemode           # CPU governor + AMD iGPU high-perf clock profile
  lib32-gamemode     # 32-bit GameMode support (Steam/Wine)
  mangohud           # Optional FPS/frame-time overlay
  gamescope          # Wayland micro-compositor for games
  steam
  wine
  linux-lts-headers  # Required so xpadneo-dkms builds against linux-lts
)
GAMING_AUR_PKGS=(
  hydra-launcher-bin
  pcsx2-git
  xpadneo-dkms       # Xbox Bluetooth controller driver (DKMS module)
)

# 2D. Optional Visual Polish (strictly optional AUR additions)
POLISH_AUR_PKGS=(
  bibata-cursor-theme  # Bibata-Modern-Ice cursor
  qt6ct-kde            # Patched qt6ct if Dolphin ignores kdeglobals colors
)

# =============================================================================
# CONFIG GROUPS
# =============================================================================
MANDATORY_CFGS=(
  mango
  waybar
  wl-widgets
  pipewire
  wireplumber
  foot
  kanshi
  fuzzel
  swayidle
  swaylock
  imv
  mpv
  zathura
  xdg-desktop-portal
  xdg-desktop-portal-wlr
  helium-browser-flags.conf
  mimeapps.list
  xdg-terminals.list
  dolphinrc
  baloofilerc
  kdeglobals
  qt6ct
  Kvantum
  gtk-3.0
  gtk-4.0
  menus
)

DEV_CFGS=(nvim zsh starship btop)
APP_CFGS=(zed)

MASK_USER_SERVICES=(
  nm-applet.service
  udiskie.service
  at-spi-dbus-bus.service
  at-spi-dbus-bus.socket
  gnome-keyring-daemon.service
  gnome-keyring-daemon.socket
)

# =============================================================================
# HELPERS
# =============================================================================
usage() {
  cat <<'EOF'
Usage: ./install.sh [OPTIONS]

Fresh-install script for Arch Linux (linux-lts + LUKS2/Plymouth + greetd/tuigreet + MangoWM).
Installs the mandatory OS/WM core + yay, configures greetd single-password boot,
links configs & wallpapers, then prompts per optional app group.

Options:
  --dry-run             Preview all actions without modifying anything
  --yes                 Accept defaults without prompting
  --no-packages         Skip pacman/AUR installs (configs & services only)
  --only GROUPS         Comma-separated groups: core,security,dev,apps,gaming,polish
  -h, --help            Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --dry-run)      DRY_RUN=1 ;;
    --yes|-y)       AUTO_YES=1 ;;
    --no-packages)  SKIP_PACKAGES=1 ;;
    --only)
      shift
      ONLY_GROUPS="${1:-}"
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage
      exit 1
      ;;
  esac
  shift
done

ask() {
  local prompt="$1"
  local default="${2:-y}"
  if [[ $AUTO_YES -eq 1 ]]; then
    [[ "$default" == "y" ]]
    return
  fi
  local suffix="[Y/n]"
  [[ "$default" == "n" ]] && suffix="[y/N]"
  local reply
  read -r -p "$prompt $suffix " reply
  reply="${reply:-$default}"
  [[ "$reply" =~ ^[Yy]$ ]]
}

group_selected() {
  local g="$1"
  [[ -z "$ONLY_GROUPS" ]] || [[ ",$ONLY_GROUPS," == *",$g,"* ]]
}

detect_aur_helper() {
  if command -v yay >/dev/null 2>&1; then
    echo "yay"
  elif command -v paru >/dev/null 2>&1; then
    echo "paru"
  else
    echo ""
  fi
}

ensure_yay() {
  if [[ -n "$(detect_aur_helper)" ]]; then
    echo "  [ok] AUR helper detected: $(detect_aur_helper)"
    return
  fi
  echo "  [yay] No AUR helper found — bootstrapping yay-bin..."
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry-run] sudo pacman -S --needed git base-devel && build yay-bin from AUR"
    return
  fi
  sudo pacman -S --needed git base-devel
  local tmpdir
  tmpdir="$(mktemp -d)"
  git clone https://aur.archlinux.org/yay-bin.git "$tmpdir/yay-bin"
  (cd "$tmpdir/yay-bin" && makepkg -si --noconfirm)
  rm -rf "$tmpdir"
}

ensure_multilib() {
  if grep -qE '^\[multilib\]' /etc/pacman.conf; then
    echo "  [ok] [multilib] repository already enabled."
    return
  fi
  echo "  [pacman] Enabling [multilib] in /etc/pacman.conf (required for steam/lib32)..."
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry-run] uncomment [multilib] in /etc/pacman.conf && sudo pacman -Syu"
    return
  fi
  sudo sed -i '/^#\[multilib\]/,/^#Include = \/etc\/pacman.d\/mirrorlist/ s/^#//' /etc/pacman.conf
  sudo pacman -Syu
}

install_pacman_pkgs() {
  local pkgs=("$@")
  local missing=()
  for p in "${pkgs[@]}"; do
    if ! pacman -Qi "$p" >/dev/null 2>&1; then
      missing+=("$p")
    fi
  done
  if [[ ${#missing[@]} -eq 0 ]]; then
    echo "  [ok] All pacman packages already installed."
    return
  fi
  echo "  [pacman] Installing: ${missing[*]}"
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry-run] sudo pacman -S --needed ${missing[*]}"
  else
    sudo pacman -S --needed "${missing[@]}"
  fi
}

install_aur_pkgs() {
  local pkgs=("$@")
  local helper
  helper="$(detect_aur_helper)"
  if [[ -z "$helper" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry-run] yay -S --needed ${pkgs[*]}"
      return
    fi
    ensure_yay
    helper="$(detect_aur_helper)"
  fi
  local missing=()
  for p in "${pkgs[@]}"; do
    if ! pacman -Qi "$p" >/dev/null 2>&1; then
      missing+=("$p")
    fi
  done
  if [[ ${#missing[@]} -eq 0 ]]; then
    echo "  [ok] All AUR packages already installed."
    return
  fi
  echo "  [$helper] Installing: ${missing[*]}"
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry-run] $helper -S --needed ${missing[*]}"
  else
    "$helper" -S --needed "${missing[@]}"
  fi
}

BACKED_UP=0

link_one() {
  local src="$1"
  local dst="$2"
  local label="${3:-$(basename "$dst")}"

  [[ -e "$src" ]] || return 0
  mkdir -p "$(dirname "$dst")"

  if [[ -L "$dst" && "$(readlink -f "$dst")" == "$(readlink -f "$src")" ]]; then
    echo "  [ok]   $dst -> $src"
    return 0
  fi

  if [[ -e "$dst" || -L "$dst" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  backup $dst -> $BACKUP_DIR/$label"
    else
      mkdir -p "$BACKUP_DIR"
      mv "$dst" "$BACKUP_DIR/$label"
      BACKED_UP=1
      echo "  [back] $dst -> $BACKUP_DIR/$label"
    fi
  fi

  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  link $dst -> $src"
  else
    ln -s "$src" "$dst"
    echo "  [link] $dst -> $src"
  fi
}

link_configs() {
  local items=("$@")
  for item in "${items[@]}"; do
    link_one "$SRC_DIR/$item" "$DEST_DIR/$item" "$item"
  done
}

apply_gsettings() {
  command -v gsettings >/dev/null 2>&1 || return 0
  local cursor="Adwaita"
  if [[ -d "$HOME/.local/share/icons/Bibata-Modern-Ice" || -d "/usr/share/icons/Bibata-Modern-Ice" ]]; then
    cursor="Bibata-Modern-Ice"
  fi
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  gsettings: color-scheme=prefer-dark, theme=adw-gtk3-dark, icon=Tela-circle-pink-dark, cursor=$cursor (24)"
    echo "  [dry]  write ~/.config/environment.d/10-cursor.conf (XCURSOR_THEME=$cursor)"
    return
  fi
  mkdir -p "$DEST_DIR/environment.d"
  printf 'XCURSOR_THEME=%s\nXCURSOR_SIZE=24\n' "$cursor" > "$DEST_DIR/environment.d/10-cursor.conf"
  local runner=(sh -c)
  if [[ -z "${DBUS_SESSION_BUS_ADDRESS:-}" ]] && command -v dbus-run-session >/dev/null 2>&1; then
    runner=(dbus-run-session sh -c)
  fi
  "${runner[@]}" "
    gsettings set org.gnome.desktop.interface color-scheme 'prefer-dark'
    gsettings set org.gnome.desktop.interface gtk-theme 'adw-gtk3-dark'
    gsettings set org.gnome.desktop.interface icon-theme 'Tela-circle-pink-dark'
    gsettings set org.gnome.desktop.interface cursor-theme '$cursor'
    gsettings set org.gnome.desktop.interface cursor-size 24
    gsettings set org.gnome.desktop.interface font-name 'Cantarell 10'
  " || true
  echo "  [ok]   Applied GTK/cursor gsettings (cursor: $cursor)."
}

configure_greetd() {
  local tpl="$REPO_DIR/etc/greetd/config.toml"
  local sess="$REPO_DIR/usr/local/bin/mango-session"
  local dropin="$REPO_DIR/etc/systemd/system/greetd.service.d/quiet.conf"
  [[ -f "$tpl" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/bin/mango-session + /etc/greetd/config.toml + greetd quiet drop-in"
    echo "  [dry]  sudo systemctl enable greetd.service"
    return
  fi
  [[ -f "$sess" ]] && sudo install -Dm755 "$sess" /usr/local/bin/mango-session
  [[ -f "$dropin" ]] && sudo install -Dm644 "$dropin" /etc/systemd/system/greetd.service.d/quiet.conf
  sudo mkdir -p /etc/greetd
  sed "s/__USER__/$USER/g" "$tpl" | sudo tee /etc/greetd/config.toml >/dev/null
  sudo systemctl daemon-reload 2>/dev/null || true
  sudo systemctl disable sddm.service >/dev/null 2>&1 || true
  sudo systemctl enable greetd.service
  echo "  [ok]   Configured /etc/greetd/config.toml (quiet mango-session) and enabled greetd.service."
}

configure_plymouth() {
  local theme_src="$REPO_DIR/usr/share/plymouth/themes/void-rose"
  local conf_src="$REPO_DIR/etc/plymouth/plymouthd.conf"
  local helper_src="$REPO_DIR/usr/local/bin/plymouth-void-rose-bg"
  local hex_src="$REPO_DIR/usr/local/bin/plymouth-void-rose-hex"
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install void-rose Plymouth theme + /etc/plymouth/plymouthd.conf + plymouth-void-rose-{bg,hex}"
    return
  fi
  if command -v plymouth-set-default-theme >/dev/null 2>&1; then
    if [[ -d "$theme_src" ]]; then
      sudo mkdir -p /usr/share/plymouth/themes/void-rose
      sudo install -m644 "$theme_src"/* /usr/share/plymouth/themes/void-rose/
    fi
    [[ -f "$conf_src" ]] && sudo install -Dm644 "$conf_src" /etc/plymouth/plymouthd.conf
    [[ -f "$helper_src" ]] && sudo install -Dm755 "$helper_src" /usr/local/bin/plymouth-void-rose-bg
    [[ -f "$hex_src" ]] && sudo install -Dm755 "$hex_src" /usr/local/bin/plymouth-void-rose-hex
    sudo plymouth-set-default-theme void-rose || true
    echo "  [ok]   Installed 'void-rose' Plymouth theme. Ensure 'plymouth' precedes 'encrypt' in /etc/mkinitcpio.conf HOOKS and 'quiet splash' is in /etc/kernel/cmdline, then run 'sudo mkinitcpio -P'."
  fi
}

configure_network() {
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /etc/iwd/main.conf and /etc/systemd/network/20-wired.network"
    echo "  [dry]  link /etc/resolv.conf -> /run/systemd/resolve/stub-resolv.conf"
    return
  fi
  sudo mkdir -p /etc/iwd /etc/systemd/network
  sudo install -m644 "$REPO_DIR/etc/iwd/main.conf" /etc/iwd/main.conf
  sudo install -m644 "$REPO_DIR/etc/systemd/network/20-wired.network" /etc/systemd/network/20-wired.network
  sudo systemctl disable --now NetworkManager.service NetworkManager-dispatcher.service NetworkManager-wait-online.service >/dev/null 2>&1 || true
  sudo systemctl enable --now systemd-resolved.service systemd-networkd.service iwd.service
  sudo ln -sf /run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
  echo "  [ok]   Configured standalone iwd + systemd-networkd + systemd-resolved."
}

configure_power_profile() {
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/bin/power-epp-sync, /etc/tmpfiles.d/power-profile.conf, /etc/udev/rules.d/99-power-profile.rules"
    echo "  [dry]  systemd-tmpfiles --create && udevadm control --reload && /usr/local/bin/power-epp-sync auto"
    return
  fi
  sudo install -Dm755 "$REPO_DIR/usr/local/bin/power-epp-sync" /usr/local/bin/power-epp-sync
  sudo install -Dm644 "$REPO_DIR/etc/tmpfiles.d/power-profile.conf" /etc/tmpfiles.d/power-profile.conf
  sudo install -Dm644 "$REPO_DIR/etc/udev/rules.d/99-power-profile.rules" /etc/udev/rules.d/99-power-profile.rules
  sudo systemd-tmpfiles --create /etc/tmpfiles.d/power-profile.conf
  sudo udevadm control --reload
  sudo /usr/local/bin/power-epp-sync auto
  echo "  [ok]   Configured zero-daemon AMD P-State EPP auto-switch (AC/battery udev + tmpfiles.d)."
}

configure_bluetooth_notify() {
  local bin="$REPO_DIR/usr/local/bin/bt-notify"
  local rule="$REPO_DIR/etc/udev/rules.d/99-bluetooth-notify.rules"
  [[ -f "$bin" && -f "$rule" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/bin/bt-notify and /etc/udev/rules.d/99-bluetooth-notify.rules && udevadm control --reload"
    return
  fi
  sudo install -Dm755 "$bin" /usr/local/bin/bt-notify
  sudo install -Dm644 "$rule" /etc/udev/rules.d/99-bluetooth-notify.rules
  if [[ -f "$REPO_DIR/etc/bluetooth/main.conf" ]]; then
    sudo install -Dm644 "$REPO_DIR/etc/bluetooth/main.conf" /etc/bluetooth/main.conf
  fi
  if [[ -f "$REPO_DIR/etc/modprobe.d/btusb.conf" ]]; then
    sudo install -Dm644 "$REPO_DIR/etc/modprobe.d/btusb.conf" /etc/modprobe.d/btusb.conf
  fi
  if [[ -f "$REPO_DIR/etc/udev/rules.d/81-bt-mt7921-no-autosuspend.rules" ]]; then
    sudo install -Dm644 "$REPO_DIR/etc/udev/rules.d/81-bt-mt7921-no-autosuspend.rules" /etc/udev/rules.d/81-bt-mt7921-no-autosuspend.rules
  fi
  sudo udevadm control --reload
  sudo udevadm trigger --subsystem-match=usb --attr-match=idVendor=04ca --attr-match=idProduct=3802 --action=add || true
  echo "  [ok]   Configured Bluetooth notifications, MT7921 no-autosuspend, and fast link timeout."
}

configure_battery_notify() {
  local bin="$REPO_DIR/usr/local/bin/battery-notify"
  local rule="$REPO_DIR/etc/udev/rules.d/99-battery-notify.rules"
  [[ -f "$bin" && -f "$rule" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/bin/battery-notify and /etc/udev/rules.d/99-battery-notify.rules && udevadm control --reload"
    return
  fi
  sudo install -Dm755 "$bin" /usr/local/bin/battery-notify
  sudo install -Dm644 "$rule" /etc/udev/rules.d/99-battery-notify.rules
  sudo udevadm control --reload
  echo "  [ok]   Configured zero-overhead stateful battery alerts (100% / 10% / 3%)."
}

configure_power_memory_tuning() {
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install PCI runtime PM udev rule, sysctl laptop/zram tuning, zram-generator, journald & coredump caps"
    return
  fi
  sudo install -Dm644 "$REPO_DIR/etc/udev/rules.d/80-pci-runtime-pm.rules" /etc/udev/rules.d/80-pci-runtime-pm.rules
  sudo install -Dm644 "$REPO_DIR/etc/sysctl.d/99-laptop-tuning.conf" /etc/sysctl.d/99-laptop-tuning.conf
  sudo install -Dm644 "$REPO_DIR/etc/systemd/zram-generator.conf" /etc/systemd/zram-generator.conf
  sudo install -Dm644 "$REPO_DIR/etc/systemd/journald.conf.d/10-size.conf" /etc/systemd/journald.conf.d/10-size.conf
  sudo install -Dm644 "$REPO_DIR/etc/systemd/coredump.conf.d/10-disable.conf" /etc/systemd/coredump.conf.d/10-disable.conf
  sudo install -Dm644 "$REPO_DIR/etc/security/limits.d/99-pipewire-rt.conf" /etc/security/limits.d/99-pipewire-rt.conf
  sudo install -Dm644 "$REPO_DIR/etc/systemd/system/user@.service.d/10-rt.conf" /etc/systemd/system/user@.service.d/10-rt.conf
  sudo systemctl daemon-reload
  sudo udevadm control --reload
  sudo udevadm trigger --subsystem-match=pci --action=add
  sudo sysctl --system >/dev/null
  sudo systemctl restart systemd-journald.service || true
  echo "  [ok]   Configured PCI runtime PM, RT audio limits, zram/sysctl tuning, and journald/coredump caps."
}

configure_gamemode() {
  local src="$REPO_DIR/etc/gamemode.ini"
  [[ -f "$src" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /etc/gamemode.ini (root-owned so [gpu] and [custom] are trusted)"
    [[ -L "$DEST_DIR/gamemode.ini" ]] && echo "  [dry]  rm $DEST_DIR/gamemode.ini"
    return
  fi
  sudo install -Dm644 "$src" /etc/gamemode.ini
  if [[ -L "$DEST_DIR/gamemode.ini" ]]; then
    rm "$DEST_DIR/gamemode.ini"
  fi
  echo "  [ok]   Installed /etc/gamemode.ini (removed user symlink so [gpu]/[custom] apply)."
}

configure_firewall() {
  local src="$REPO_DIR/etc/nftables.conf"
  [[ -f "$src" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /etc/nftables.conf && nft -c -f /etc/nftables.conf && systemctl enable --now nftables.service"
    return
  fi
  sudo install -Dm644 "$src" /etc/nftables.conf
  sudo nft -c -f /etc/nftables.conf
  sudo systemctl enable --now nftables.service
  echo "  [ok]   Configured zero-overhead kernel nftables workstation firewall."
}

configure_hardening() {
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /etc/systemd/resolved.conf.d/99-hardening.conf, /etc/sysctl.d/99-hardening.conf (and /etc/iwd/main.conf if iwd present)"
    return
  fi
  if [[ -f "$REPO_DIR/etc/systemd/resolved.conf.d/99-hardening.conf" ]]; then
    sudo install -Dm644 "$REPO_DIR/etc/systemd/resolved.conf.d/99-hardening.conf" /etc/systemd/resolved.conf.d/99-hardening.conf
    sudo systemctl reload-or-restart systemd-resolved.service 2>/dev/null || true
  fi
  if [[ -f "$REPO_DIR/etc/sysctl.d/99-hardening.conf" ]]; then
    sudo install -Dm644 "$REPO_DIR/etc/sysctl.d/99-hardening.conf" /etc/sysctl.d/99-hardening.conf
    sudo sysctl -p /etc/sysctl.d/99-hardening.conf >/dev/null
  fi
  if [[ -f "$REPO_DIR/etc/iwd/main.conf" ]] && { command -v iwctl >/dev/null 2>&1 || [[ -d /etc/iwd ]]; }; then
    sudo install -Dm644 "$REPO_DIR/etc/iwd/main.conf" /etc/iwd/main.conf
    systemctl is-active --quiet iwd.service && sudo systemctl restart iwd.service || true
  fi
  echo "  [ok]   Configured DNS hardening (-LLMNR/-mDNS/DoT), kernel sysctls, and Wi-Fi MAC randomization."
}

configure_sandboxing() {
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/bin/{appbox,makepkg-box} and configure yay makepkgbin"
    echo "  [dry]  link sandboxed .desktop launchers (nuvio.desktop, hydra-neo.desktop)"
    return
  fi
  [[ -f "$REPO_DIR/usr/local/bin/appbox" ]] && sudo install -Dm755 "$REPO_DIR/usr/local/bin/appbox" /usr/local/bin/appbox && rm -f "$HOME/.local/bin/appbox"
  [[ -f "$REPO_DIR/usr/local/bin/makepkg-box" ]] && sudo install -Dm755 "$REPO_DIR/usr/local/bin/makepkg-box" /usr/local/bin/makepkg-box
  mkdir -p "$DEST_DIR/yay"
  python3 - "$DEST_DIR/yay/config.json" <<'PYEOF'
import json, sys
from pathlib import Path
p = Path(sys.argv[1])
data = {}
if p.exists():
    try:
        data = json.loads(p.read_text())
    except Exception:
        pass
data["makepkgbin"] = "/usr/local/bin/makepkg-box"
p.write_text(json.dumps(data, indent=2) + "\n")
PYEOF
  link_one "$REPO_DIR/.local/share/applications/nuvio.desktop" "$HOME/.local/share/applications/nuvio.desktop" "app-nuvio.desktop"
  link_one "$REPO_DIR/.local/share/applications/hydra-neo.desktop" "$HOME/.local/share/applications/hydra-neo.desktop" "app-hydra-neo.desktop"
  echo "  [ok]   Configured appbox (AMD+NVIDIA bwrap sandbox) and makepkg-box for yay AUR builds."
}

configure_tpm_ssh() {
  if [[ ! -e /dev/tpmrm0 ]]; then
    echo "  [skip] No /dev/tpmrm0 device found — skipping TPM2 SSH agent setup."
    return 0
  fi
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /etc/udev/rules.d/70-tpmrm-uaccess.rules, /usr/local/bin/ssh-tpm-askpass, add $USER to tss"
    echo "  [dry]  link ssh-tpm-agent --no-cache override, write environment.d/10-ssh-tpm-agent.conf, enable ssh-tpm-agent.socket"
    return
  fi
  sudo install -Dm644 "$REPO_DIR/etc/udev/rules.d/70-tpmrm-uaccess.rules" /etc/udev/rules.d/70-tpmrm-uaccess.rules
  sudo install -Dm755 "$REPO_DIR/usr/local/bin/ssh-tpm-askpass" /usr/local/bin/ssh-tpm-askpass
  if getent group tss >/dev/null 2>&1 && ! id -nG "$USER" | grep -qw tss; then
    sudo usermod -aG tss "$USER"
  fi
  sudo udevadm control --reload
  sudo udevadm trigger --action=change --subsystem-match=tpmrm || true

  link_one "$SRC_DIR/systemd/user/ssh-tpm-agent.service.d/override.conf" \
    "$DEST_DIR/systemd/user/ssh-tpm-agent.service.d/override.conf" \
    "systemd-ssh-tpm-agent-override.conf"

  mkdir -p "$DEST_DIR/environment.d"
  printf 'SSH_AUTH_SOCK=${XDG_RUNTIME_DIR}/ssh-tpm-agent.sock\n' > "$DEST_DIR/environment.d/10-ssh-tpm-agent.conf"

  systemctl --user daemon-reload 2>/dev/null || true
  systemctl --user enable --now ssh-tpm-agent.socket 2>/dev/null || true
  systemctl --user restart ssh-tpm-agent.service 2>/dev/null || true
  echo "  [ok]   Configured hardware TPM2 ssh-tpm-agent (--no-cache, Wayland zenity PIN prompt)."
  if ! compgen -G "$HOME/.ssh/*.tpm" >/dev/null; then
    echo "  [note] No TPM SSH key on this machine yet. Generate one with:"
    echo "         source ~/.zshenv && ssh-tpm-keygen -f ~/.ssh/$(hostname)-github"
  fi
}

configure_sysguard() {
  local src="$REPO_DIR/usr/local/sbin/sysguard"
  [[ -f "$src" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/sbin/sysguard (0700 root:root, user=$USER), /usr/local/sbin/setup-secure-boot"
    echo "  [dry]  install sysguard{,-deep}.{service,timer}, enable timers, and seal initial baseline"
    return
  fi
  sudo install -dm755 /usr/local/sbin
  sudo install -dm700 -o root -g root /var/lib/sysguard
  sed "s/__USER__/$USER/g" "$src" | sudo tee /usr/local/sbin/sysguard >/dev/null
  sudo chown root:root /usr/local/sbin/sysguard
  sudo chmod 0700 /usr/local/sbin/sysguard
  [[ -f "$REPO_DIR/usr/local/sbin/setup-secure-boot" ]] && sudo install -Dm755 "$REPO_DIR/usr/local/sbin/setup-secure-boot" /usr/local/sbin/setup-secure-boot
  for unit in sysguard.service sysguard.timer sysguard-deep.service sysguard-deep.timer; do
    sudo install -Dm644 "$REPO_DIR/etc/systemd/system/$unit" "/etc/systemd/system/$unit"
  done
  sudo systemctl daemon-reload
  sudo systemctl enable --now sysguard.timer sysguard-deep.timer
  sudo /usr/local/sbin/sysguard --accept
  echo "  [ok]   Installed root-owned sysguard (0 MB idle) and sealed local baseline."
  if command -v sbctl >/dev/null 2>&1; then
    local sb_ok
    sb_ok="$(sbctl status --json 2>/dev/null | python3 -c "import json,sys; print(str(json.load(sys.stdin).get('secure_boot', False)).lower())" 2>/dev/null || echo false)"
    if [[ "$sb_ok" != "true" ]]; then
      echo "  [note] Secure Boot is currently disabled on this machine. When ready, run: sudo setup-secure-boot"
    fi
  fi
}

configure_vpn() {
  local bin="$REPO_DIR/usr/local/bin/wg-switch"
  local sud="$REPO_DIR/etc/sudoers.d/wg-switch"
  [[ -f "$bin" && -f "$sud" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /usr/local/bin/wg-switch and /etc/sudoers.d/wg-switch (0440)"
    return
  fi
  sudo install -Dm755 "$bin" /usr/local/bin/wg-switch
  sudo install -Dm440 -o root -g root "$sud" /etc/sudoers.d/wg-switch
  sudo visudo -cf /etc/sudoers.d/wg-switch >/dev/null
  sudo install -dm755 /var/lib/wg-switch
  echo "  [ok]   Configured zero-overhead WireGuard VPN switcher (wg-switch + vpnpick)."
}

configure_earlyoom() {
  local cfg="$REPO_DIR/etc/default/earlyoom"
  [[ -f "$cfg" ]] || return 0
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  install /etc/default/earlyoom, disable systemd-oomd.service, enable earlyoom.service"
    return
  fi
  sudo install -Dm644 "$cfg" /etc/default/earlyoom
  sudo systemctl disable --now systemd-oomd.service >/dev/null 2>&1 || true
  sudo systemctl enable --now earlyoom.service
  echo "  [ok]   Configured earlyoom (~0.4 MiB per-PID OOM protection; disabled systemd-oomd)."
}

enable_base_services() {
  local sys_svcs=(iwd.service systemd-networkd.service systemd-resolved.service bluetooth.service nftables.service earlyoom.service paccache.timer)
  local usr_svcs=(pipewire-pulse.service wireplumber.service xdg-user-dirs.service battery-notify.timer)

  for svc in "${sys_svcs[@]}"; do
    if ! systemctl is-enabled "$svc" >/dev/null 2>&1; then
      if [[ $DRY_RUN -eq 1 ]]; then
        echo "  [dry]  sudo systemctl enable --now $svc"
      else
        sudo systemctl enable --now "$svc" || true
      fi
    fi
  done

  for svc in "${usr_svcs[@]}"; do
    if ! systemctl --user is-enabled "$svc" >/dev/null 2>&1; then
      if [[ $DRY_RUN -eq 1 ]]; then
        echo "  [dry]  systemctl --user enable --now $svc"
      else
        systemctl --user enable --now "$svc" || true
      fi
    fi
  done

  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  xdg-user-dirs-update && mkdir -p ~/Pictures/Screenshots"
  else
    command -v xdg-user-dirs-update >/dev/null 2>&1 && xdg-user-dirs-update || true
    mkdir -p "$HOME/Pictures/Screenshots"
  fi
}

mask_bloat_services() {
  for svc in "${MASK_USER_SERVICES[@]}"; do
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  systemctl --user mask $svc"
    else
      systemctl --user mask "$svc" >/dev/null 2>&1 || true
      echo "  [mask] $svc"
    fi
  done
}

build_pweq() {
  local src="$SRC_DIR/pipewire/pweq.c"
  local bin="$HOME/.local/bin/pweq"
  [[ -f "$src" ]] || return 0
  if ! command -v gcc >/dev/null 2>&1 || ! command -v pkg-config >/dev/null 2>&1; then
    echo "  [skip] gcc/pkg-config not installed yet — skipping pweq build."
    return 0
  fi
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  gcc -O2 -Wall -Wextra -o $bin $src (ncursesw + libpipewire-0.3)"
    return 0
  fi
  mkdir -p "$(dirname "$bin")"
  # shellcheck disable=SC2046
  gcc -O2 -Wall -Wextra -o "$bin" "$src" $(pkg-config --cflags --libs ncursesw libpipewire-0.3) -lm
  strip -s "$bin" 2>/dev/null || true
  echo "  [ok]   Built $bin (native PipeWire EQ TUI)."
}

build_wl_widgets() {
  local dir="$SRC_DIR/wl-widgets"
  [[ -d "$dir" ]] || return 0
  if ! command -v gcc >/dev/null 2>&1 || ! command -v pkg-config >/dev/null 2>&1 || ! command -v wayland-scanner >/dev/null 2>&1; then
    echo "  [skip] gcc/pkg-config/wayland-scanner not installed yet — skipping wl-widgets build."
    return 0
  fi
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  wayland-scanner + gcc -O2 -Wall -Wextra -> ~/.local/bin/{wallpick,calpick,audiopick,btpick,wifipick,vpnpick,syspick,eqpick,shotpick,shotdraw,clippick,lockwl,polkit-wl}"
    return 0
  fi
  local bdir
  bdir="$(mktemp -d)"
  wayland-scanner client-header /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml "$bdir/xdg-shell-client-protocol.h"
  wayland-scanner private-code  /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml "$bdir/xdg-shell-protocol.c"
  wayland-scanner client-header "$dir/wlr-layer-shell-unstable-v1.xml" "$bdir/wlr-layer-shell-unstable-v1-client-protocol.h"
  wayland-scanner private-code  "$dir/wlr-layer-shell-unstable-v1.xml" "$bdir/wlr-layer-shell-unstable-v1-protocol.c"
  wayland-scanner client-header /usr/share/wayland-protocols/stable/viewporter/viewporter.xml "$bdir/viewporter-client-protocol.h"
  wayland-scanner private-code  /usr/share/wayland-protocols/stable/viewporter/viewporter.xml "$bdir/viewporter-protocol.c"
  wayland-scanner client-header /usr/share/wayland-protocols/staging/fractional-scale/fractional-scale-v1.xml "$bdir/fractional-scale-v1-client-protocol.h"
  wayland-scanner private-code  /usr/share/wayland-protocols/staging/fractional-scale/fractional-scale-v1.xml "$bdir/fractional-scale-v1-protocol.c"
  wayland-scanner client-header /usr/share/wayland-protocols/staging/ext-session-lock/ext-session-lock-v1.xml "$bdir/ext-session-lock-v1-client-protocol.h"
  wayland-scanner private-code  /usr/share/wayland-protocols/staging/ext-session-lock/ext-session-lock-v1.xml "$bdir/ext-session-lock-v1-protocol.c"
  mkdir -p "$HOME/.local/bin"
  local common_flags
  common_flags="$(pkg-config --cflags --libs wayland-client wayland-cursor cairo-ft freetype2 xkbcommon)"
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/wallpick"  "$dir/wallpick.c"  "$bdir"/*.c $common_flags $(pkg-config --cflags --libs libjpeg) -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/apppick"   "$dir/apppick.c"   "$bdir"/*.c $common_flags $(pkg-config --cflags --libs libjpeg) -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/calpick"   "$dir/calpick.c"   "$bdir"/*.c $common_flags -lm
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/audiopick" "$dir/audiopick.c" "$bdir"/*.c $common_flags $(pkg-config --cflags --libs libsystemd) -lm
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/btpick"    "$dir/btpick.c"    "$bdir"/*.c $common_flags $(pkg-config --cflags --libs libsystemd) -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/wifipick"  "$dir/wifipick.c"  "$bdir"/*.c $common_flags -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/vpnpick"   "$dir/vpnpick.c"   "$bdir"/*.c $common_flags -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/syspick"   "$dir/syspick.c"   "$bdir"/*.c $common_flags -lm
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -Wno-unused-function -I"$bdir" -I"$dir" -o "$HOME/.local/bin/eqpick" "$dir/eqpick.c" "$bdir"/*.c $common_flags $(pkg-config --cflags --libs libpipewire-0.3) -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/shotpick"  "$dir/shotpick.c"  "$bdir"/*.c $common_flags -lm
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/shotdraw"  "$dir/shotdraw.c"  "$bdir"/*.c $common_flags -lm
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/clippick"  "$dir/clippick.c"  "$bdir"/*.c $common_flags -lm -lpthread
  # shellcheck disable=SC2086
  gcc -O2 -Wall -Wextra -I"$bdir" -I"$dir" -o "$HOME/.local/bin/lockwl"    "$dir/lockwl.c"    "$bdir"/*.c $common_flags $(pkg-config --cflags --libs libjpeg) -lpam -lm -lpthread
  # shellcheck disable=SC2046
  gcc -O2 -Wall -Wextra -o "$HOME/.local/bin/polkit-wl" "$dir/polkit-wl.c" $(pkg-config --cflags --libs polkit-agent-1)
  rm -rf "$bdir"
  strip -s "$HOME/.local/bin"/{wallpick,calpick,audiopick,btpick,wifipick,vpnpick,syspick,eqpick,shotpick,shotdraw,clippick,lockwl,polkit-wl} 2>/dev/null || true
  echo "  [ok]   Built pure-Wayland widgets: wallpick, calpick, audiopick, btpick, wifipick, vpnpick, syspick, eqpick, shotpick, shotdraw, clippick, lockwl, polkit-wl."

  local fmdir="$SRC_DIR/wlfm"
  if [[ -d "$fmdir" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  make -C $fmdir install -> ~/.local/bin/{wlfm,wlfm-thumbd,wlfm-portal} + wlfm.desktop"
    else
      make -C "$fmdir" install >/dev/null && make -C "$fmdir" clean >/dev/null
      install -Dm644 "$REPO_DIR/.local/share/dbus-1/services/org.freedesktop.impl.portal.desktop.wlfm.service" \
        "$HOME/.local/share/dbus-1/services/org.freedesktop.impl.portal.desktop.wlfm.service"
      install -Dm644 "$REPO_DIR/.local/share/dbus-1/services/org.freedesktop.FileManager1.service" \
        "$HOME/.local/share/dbus-1/services/org.freedesktop.FileManager1.service"
      busctl --user call org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus ReloadConfig 2>/dev/null || true
      echo "  [ok]   Built pure-Wayland file explorer & portal: wlfm, wlfm-thumbd, wlfm-portal."
    fi
  fi

  local bardir="$SRC_DIR/wlbar"
  if [[ -d "$bardir" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  make -C $bardir install -> ~/.local/bin/wlbar"
    else
      make -C "$bardir" install >/dev/null && make -C "$bardir" clean >/dev/null
      echo "  [ok]   Built pure-Wayland status bar: wlbar."
    fi
  fi

  local ndir="$SRC_DIR/wlnotify"
  if [[ -d "$ndir" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  make -C $ndir install -> ~/.local/bin/{wlnotify,wlnotifyctl,wlnotifypick} + D-Bus/systemd units"
    else
      make -C "$ndir" install >/dev/null && make -C "$ndir" clean >/dev/null
      install -Dm644 "$REPO_DIR/.local/share/dbus-1/services/org.freedesktop.Notifications.service" \
        "$HOME/.local/share/dbus-1/services/org.freedesktop.Notifications.service"
      mkdir -p "$HOME/.config/systemd/user"
      ln -sfn "$REPO_DIR/.config/systemd/user/wlnotify.service" \
        "$HOME/.config/systemd/user/wlnotify.service"
      systemctl --user daemon-reload 2>/dev/null || true
      busctl --user call org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus ReloadConfig 2>/dev/null || true
      echo "  [ok]   Built pure-Wayland notification daemon: wlnotify, wlnotifyctl, wlnotifypick."
    fi
  fi

  local spotdir="$SRC_DIR/wlspot"
  if [[ -d "$spotdir" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  make -C $spotdir install -> ~/.local/bin/{wlspot,wlspot-d,wlspotctl} + wlspot.desktop"
    else
      make -C "$spotdir" install >/dev/null && make -C "$spotdir" clean >/dev/null
      echo "  [ok]   Built pure-Wayland Spotify client: wlspot, wlspot-d, wlspotctl."
    fi
  fi

  local playdir="$SRC_DIR/wlplay"
  if [[ -d "$playdir" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  make -C $playdir install -> ~/.local/bin/wlplay + wlplay.desktop"
    else
      make -C "$playdir" install >/dev/null && make -C "$playdir" clean >/dev/null
      echo "  [ok]   Built pure-Wayland Steam/Proton launcher: wlplay."
    fi
  fi

  local setdir="$SRC_DIR/wlset"
  if [[ -d "$setdir" ]]; then
    if [[ $DRY_RUN -eq 1 ]]; then
      echo "  [dry]  make -C $setdir install -> ~/.local/bin/wlset + wlset.desktop"
    else
      make -C "$setdir" install >/dev/null && make -C "$setdir" clean >/dev/null
      echo "  [ok]   Built pure-Wayland System Settings: wlset."
    fi
  fi
}

link_hidden_apps() {
  local dir="$REPO_DIR/.local/share/applications"
  [[ -d "$dir" ]] || return 0
  for f in "$dir"/*.desktop; do
    [[ -e "$f" ]] || continue
    link_one "$f" "$HOME/.local/share/applications/$(basename "$f")" "app-$(basename "$f")"
  done
}

link_local_bins() {
  local dir="$REPO_DIR/.local/bin"
  [[ -d "$dir" ]] || return 0
  for f in "$dir"/*; do
    [[ -f "$f" ]] || continue
    link_one "$f" "$HOME/.local/bin/$(basename "$f")" "bin-$(basename "$f")"
  done
}

# =============================================================================
# EXECUTION
# =============================================================================
echo "=== Arch (linux-lts + LUKS2/Plymouth + greetd) + MangoWM Installer ==="
[[ $DRY_RUN -eq 1 ]] && echo "(dry-run mode: no changes will be made)"
echo "Tip: on an existing system, run 'sudo pacman -Syu' first."
echo

# --- PART 1: Mandatory OS, Login & Desktop Core ---
if group_selected "core"; then
  echo "[1/5] Mandatory OS Plumbing, Plymouth/greetd & MangoWM Core"
  if [[ $SKIP_PACKAGES -eq 0 ]]; then
    install_pacman_pkgs "${MANDATORY_PKGS[@]}"
    if ! pacman -Qi qt6ct >/dev/null 2>&1; then
      install_pacman_pkgs qt6ct
    fi
    if [[ ${#CORE_AUR_PKGS[@]} -gt 0 ]]; then
      ensure_yay
      install_aur_pkgs "${CORE_AUR_PKGS[@]}"
    fi
  fi
  link_configs "${MANDATORY_CFGS[@]}"
  link_one "$SRC_DIR/wireplumber/scripts/app-route-rules.lua" "$HOME/.local/share/wireplumber/scripts/app-route-rules.lua" "wp-app-route-rules.lua"
  link_one "$SRC_DIR/systemd/user/battery-notify.service" "$DEST_DIR/systemd/user/battery-notify.service" "systemd-battery-notify.service"
  link_one "$SRC_DIR/systemd/user/battery-notify.timer"   "$DEST_DIR/systemd/user/battery-notify.timer"   "systemd-battery-notify.timer"
  link_one "$SRC_DIR/systemd/user/pipewire.service.d/10-mem.conf"       "$DEST_DIR/systemd/user/pipewire.service.d/10-mem.conf"       "systemd-pipewire-mem.conf"
  link_one "$SRC_DIR/systemd/user/pipewire-pulse.service.d/10-mem.conf" "$DEST_DIR/systemd/user/pipewire-pulse.service.d/10-mem.conf" "systemd-pipewire-pulse-mem.conf"
  link_one "$SRC_DIR/systemd/user/wireplumber.service.d/10-mem.conf"    "$DEST_DIR/systemd/user/wireplumber.service.d/10-mem.conf"    "systemd-wireplumber-mem.conf"
  link_hidden_apps
  link_local_bins
  link_one "$REPO_DIR/wallpapers" "$HOME/Pictures/Wallpapers" "wallpapers"
  apply_gsettings
  configure_greetd
  configure_network
  configure_vpn
  configure_firewall
  configure_earlyoom
  configure_power_profile
  configure_power_memory_tuning
  configure_bluetooth_notify
  configure_battery_notify
  configure_plymouth
  enable_base_services
  mask_bloat_services
  build_pweq
  build_wl_widgets
  echo
fi

# --- PART 2A: Shell, Editor & Dev Toolchain ---
if group_selected "dev"; then
  echo "[2/5] Dev & Shell (zsh + starship prompt, neovim, git, gh, base-devel, cmake, btop, pnpm, autojump)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install Dev & Shell packages (official + autojump from AUR)?" "y"; then
    install_pacman_pkgs "${DEV_PKGS[@]}"
    install_aur_pkgs "${DEV_AUR_PKGS[@]}"
  fi
  if ask "  Symlink ~/.zshenv, .config/zsh, starship, nvim, btop & ~/.gitconfig?" "y"; then
    link_one "$REPO_DIR/.zshenv" "$HOME/.zshenv" "zshenv"
    link_configs "${DEV_CFGS[@]}"
    link_one "$REPO_DIR/.gitconfig" "$HOME/.gitconfig" "gitconfig"
    echo "  [note] Put local API keys in ~/.config/zsh/secrets.zsh (gitignored)."
    if [[ "${SHELL:-}" != */zsh ]] && command -v zsh >/dev/null 2>&1; then
      if [[ $DRY_RUN -eq 1 ]]; then
        echo "  [dry]  chsh -s /bin/zsh"
      elif ask "  Set zsh as your default login shell?" "y"; then
        chsh -s /bin/zsh
      fi
    fi
  fi
  echo
fi

# --- PART 2B: Daily Desktop Apps ---
if group_selected "apps"; then
  echo "[3/5] Daily Apps (zed, zen-browser, delta)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install Zed, Zen Browser & Delta?" "y"; then
    install_pacman_pkgs "${APP_PKGS[@]}"
    install_aur_pkgs "${APP_AUR_PKGS[@]}"
  fi
  if ask "  Symlink Zed config?" "y"; then
    link_configs "${APP_CFGS[@]}"
  fi
  echo
fi

# --- PART 2C: Gaming (linux-lts) ---
if group_selected "gaming"; then
  echo "[4/5] Gaming (gamemode, mangohud, gamescope, steam, wine, hydra, pcsx2, xpadneo + linux-lts-headers)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Enable [multilib] and install Gaming packages?" "y"; then
    ensure_multilib
    install_pacman_pkgs "${GAMING_PKGS[@]}"
    install_aur_pkgs "${GAMING_AUR_PKGS[@]}"
    if getent group gamemode >/dev/null 2>&1 && ! id -nG "$USER" | grep -qw gamemode; then
      if [[ $DRY_RUN -eq 1 ]]; then
        echo "  [dry]  sudo usermod -aG gamemode $USER"
      else
        sudo usermod -aG gamemode "$USER"
        echo "  [ok]   Added $USER to gamemode group."
      fi
    fi
  fi
  if ask "  Install /etc/gamemode.ini?" "y"; then
    configure_gamemode
  fi
  echo
fi

# --- PART 2E: Optional Visual Polish ---
if group_selected "polish"; then
  echo "[5/6] Optional Visual Polish (bibata-cursor-theme, qt6ct-kde)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install optional AUR polish packages?" "n"; then
    install_aur_pkgs "${POLISH_AUR_PKGS[@]}"
    apply_gsettings
  fi
  echo
fi

# --- PART 3: Security, Sandboxing, TPM2 SSH & sysguard (runs last so baseline seals everything!) ---
if group_selected "security"; then
  echo "[6/6] Security Hardening, Sandboxing (appbox + makepkg-box), TPM2 SSH & sysguard"
  if [[ $SKIP_PACKAGES -eq 0 && -n "$ONLY_GROUPS" ]]; then
    install_pacman_pkgs nftables "${SECURITY_PKGS[@]}"
  fi
  if [[ -n "$ONLY_GROUPS" ]]; then
    link_one "$REPO_DIR/.zshenv" "$HOME/.zshenv" "zshenv"
    configure_firewall
  fi
  configure_hardening
  configure_sandboxing
  configure_tpm_ssh
  configure_sysguard
  echo
fi

# Summary & validation
if [[ $BACKED_UP -eq 1 ]]; then
  echo "Previous configs backed up to: $BACKUP_DIR"
fi

if [[ $DRY_RUN -eq 0 ]] && command -v mango >/dev/null 2>&1 && [[ -e "$DEST_DIR/mango/config.conf" ]]; then
  echo "Validating MangoWM config..."
  mango -c "$DEST_DIR/mango/config.conf" -p
fi

echo "Done."
