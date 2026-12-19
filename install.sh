#!/usr/bin/env bash
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SRC_DIR="$REPO_DIR/.config"
DEST_DIR="${XDG_CONFIG_HOME:-$HOME/.config}"
BACKUP_DIR="$HOME/.config-backup-$(date +%Y%m%d-%H%M%S)"

DRY_RUN=0
AUTO_YES=0
SKIP_PACKAGES=0
ONLY_GROUPS=""

# =============================================================================
# Package groups (Arch Linux)
# =============================================================================
CORE_PKGS=(
  mangowm
  waybar
  foot
  fuzzel
  mako
  kanshi
  swaybg
  swayidle
  swaylock
  wlopm
  grim
  slurp
  satty
  cliphist
  wl-clipboard
  wl-clip-persist
  brightnessctl
  playerctl
  pavucontrol
  nwg-displays
  nwg-look
  xdg-desktop-portal-wlr
  xdg-desktop-portal-gtk
  nm-connection-editor
  archlinux-xdg-menu
  fd
)

AUR_GUI_PKGS=(
  soteria-bin
  waypaper
  overskride
  pwvucontrol
  pwmenu
  networkmanager-dmenu-git
)

THEME_PKGS=(
  dolphin
  qt6ct
  kvantum
  ttf-jetbrains-mono-nerd
  cantarell-fonts
  ttf-ibm-plex
)

NVIM_PKGS=(
  neovim
  ripgrep
  fd
)

SHELL_PKGS=(
  zsh
  starship
  btop
  eza
  fastfetch
  zathura
  zathura-pdf-mupdf
)

EXTRA_PKGS=(
  easyeffects
  gamemode
)

# =============================================================================
# Config groups
# =============================================================================
DESKTOP_CFGS=(
  mango
  waybar
  foot
  kanshi
  fuzzel
  mako
  swayidle
  swaylock
  satty
  xdg-desktop-portal
  mimeapps.list
  xdg-terminals.list
)

THEME_CFGS=(
  dolphinrc
  baloofilerc
  kdeglobals
  qt6ct
  Kvantum
  gtk-3.0
  gtk-4.0
  menus
)

NVIM_CFGS=(nvim)
SHELL_CFGS=(zsh starship btop fastfetch zathura ncspot)
EXTRA_CFGS=(zed easyeffects gamemode.ini)

MASK_USER_SERVICES=(
  nm-applet.service
  udiskie.service
  at-spi-dbus-bus.service
  at-spi-dbus-bus.socket
  gnome-keyring-daemon.service
  gnome-keyring-daemon.socket
)

# =============================================================================
# Helpers
# =============================================================================
usage() {
  cat <<'EOF'
Usage: ./install.sh [OPTIONS]

Interactive installer for packages, themes, service masking, and dotfiles.
Each group can be installed or skipped independently; existing ~/.config
entries are backed up safely before symlinking.

Options:
  --dry-run             Show what would be installed/linked without changing anything
  --yes                 Accept default selections without prompting
  --no-packages         Skip pacman/AUR package installation (configs/links only)
  --only GROUPS         Comma-separated groups: desktop,themes,nvim,shell,extras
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
  if [[ -z "$ONLY_GROUPS" ]]; then
    return 0
  fi
  [[ ",$ONLY_GROUPS," == *",$g,"* ]]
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
  echo "  [pacman] Missing: ${missing[*]}"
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
    echo "  [skip] Neither yay nor paru found; skipping AUR packages: ${pkgs[*]}"
    return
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
  echo "  [$helper] Missing: ${missing[*]}"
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
  if ! command -v gsettings >/dev/null 2>&1; then
    return
  fi
  if [[ $DRY_RUN -eq 1 ]]; then
    echo "  [dry]  gsettings: color-scheme=prefer-dark, theme=Wallbash-Gtk, icon=Tela-circle-dracula, cursor=Bibata-Modern-Ice (24)"
    return
  fi
  gsettings set org.gnome.desktop.interface color-scheme 'prefer-dark' || true
  gsettings set org.gnome.desktop.interface gtk-theme 'Wallbash-Gtk' || true
  gsettings set org.gnome.desktop.interface icon-theme 'Tela-circle-dracula' || true
  gsettings set org.gnome.desktop.interface cursor-theme 'Bibata-Modern-Ice' || true
  gsettings set org.gnome.desktop.interface cursor-size 24 || true
  gsettings set org.gnome.desktop.interface font-name 'Cantarell 10' || true
  echo "  [ok]   Applied GTK/cursor gsettings."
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

# =============================================================================
# Main interactive flow
# =============================================================================
echo "=== Minimal MangoWM Dotfiles Installer ==="
[[ $DRY_RUN -eq 1 ]] && echo "(dry-run mode: no changes will be made)"
echo

# 1. Core Desktop
if group_selected "desktop"; then
  echo "[1/5] Core Wayland Desktop (mango, waybar, foot, kanshi, fuzzel, mako, swayidle, swaylock, satty, portals, defaults)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install missing core pacman packages?" "y"; then
    install_pacman_pkgs "${CORE_PKGS[@]}"
  fi
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install optional AUR lightweight GUIs (soteria, waypaper, overskride, pwvucontrol, pwmenu, networkmanager-dmenu)?" "y"; then
    install_aur_pkgs "${AUR_GUI_PKGS[@]}"
  fi
  if ask "  Symlink core desktop, portal & default-app configs into ~/.config?" "y"; then
    link_configs "${DESKTOP_CFGS[@]}"
  fi
  if ask "  Mask idle-bloat user services (nm-applet, udiskie, at-spi, gnome-keyring)?" "y"; then
    mask_bloat_services
  fi
  echo
fi

# 2. Themes, Dolphin & Qt/GTK
if group_selected "themes"; then
  echo "[2/5] Themes, Dolphin & Qt6/GTK3/GTK4 (Wallbash-Gtk, Kvantum, kdeglobals, Tela-circle-dracula, Bibata-Modern-Ice)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install missing Dolphin, Qt & font packages?" "y"; then
    install_pacman_pkgs "${THEME_PKGS[@]}"
    if [[ ! -d "$HOME/.local/share/icons/Tela-circle-dracula" ]] && ! pacman -Qi tela-circle-icon-theme-all >/dev/null 2>&1; then
      if ask "  Install Tela-circle icon theme from pacman?" "y"; then
        install_pacman_pkgs tela-circle-icon-theme-all
      fi
    fi
    if [[ ! -d "$HOME/.local/share/icons/Bibata-Modern-Ice" ]] && ! pacman -Qi bibata-cursor-theme >/dev/null 2>&1; then
      if ask "  Install Bibata cursor theme from AUR?" "y"; then
        install_aur_pkgs bibata-cursor-theme
      fi
    fi
  fi
  if ask "  Symlink Dolphin, Qt, GTK 3/4, Wallbash-Gtk theme & apply gsettings?" "y"; then
    link_configs "${THEME_CFGS[@]}"
    link_one "$REPO_DIR/.local/share/themes/Wallbash-Gtk" "$HOME/.local/share/themes/Wallbash-Gtk" "theme-Wallbash-Gtk"
    apply_gsettings
  fi
  echo
fi

# 3. Neovim
if group_selected "nvim"; then
  echo "[3/5] Neovim configuration (.config/nvim)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install missing Neovim packages (neovim, ripgrep, fd)?" "y"; then
    install_pacman_pkgs "${NVIM_PKGS[@]}"
  fi
  if ask "  Symlink Neovim config?" "y"; then
    link_configs "${NVIM_CFGS[@]}"
  fi
  echo
fi

# 4. Shell & CLI tools
if group_selected "shell"; then
  echo "[4/5] Shell & CLI tools (zsh, starship, btop, fastfetch, zathura, ncspot, .gitconfig)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install missing shell/CLI packages?" "y"; then
    install_pacman_pkgs "${SHELL_PKGS[@]}"
  fi
  if ask "  Symlink zsh, starship, btop, fastfetch, zathura & ncspot configs?" "y"; then
    link_configs "${SHELL_CFGS[@]}"
    echo "  [note] Put local API keys in ~/.config/zsh/secrets.zsh (untracked by git)."
  fi
  if ask "  Symlink ~/.gitconfig?" "y"; then
    link_one "$REPO_DIR/.gitconfig" "$HOME/.gitconfig" "gitconfig"
  fi
  echo
fi

# 5. Extras
if group_selected "extras"; then
  echo "[5/5] Extras (zed, easyeffects, gamemode.ini)"
  if [[ $SKIP_PACKAGES -eq 0 ]] && ask "  Install EasyEffects & GameMode if missing?" "n"; then
    install_pacman_pkgs "${EXTRA_PKGS[@]}"
  fi
  if ask "  Symlink Zed, EasyEffects & GameMode configs?" "y"; then
    link_configs "${EXTRA_CFGS[@]}"
  fi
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
