# Minimal Arch (`linux-lts`) + MangoWM Dotfiles

Monochrome dark Void Rose (`#09090b` / `#e4e4e7` / `#f472b6`), zero-blur Wayland desktop built on **MangoWM** (`wlroots` + `SceneFX`) and pure-Wayland C widgets (`wl_card.h`, 0 MB idle), designed for a **clean formatted Arch Linux (`linux-lts`)** laptop with **single-password LUKS2 full-disk encryption**.

## Boot & Login Flow (1 Password, 0 MB UI Post-Login)
1. Power on → **Plymouth** displays a clean dark LUKS2 password prompt → unlocks encrypted root → **exits to 0 MB**.
2. **`greetd`** (~1.5 MB daemon) runs `[initial_session]` straight into **`mango`** — **no second login password on boot**.
3. If you ever log out or `mango` exits, `greetd` falls back to monochrome **`tuigreet`** (exits to **0 MB** after re-login).

## Fresh Arch Install Steps

1. Boot the Arch ISO and install with `archinstall` (or manually):
   - **Kernel:** `linux-lts`
   - **Disk encryption:** LUKS2 on `/`
   - **Network:** NetworkManager
   - **Profile:** Minimal *(no DE, no SDDM)*
   - **Extra packages:** `git`, `base-devel`
2. Reboot, log into `tty1`, clone this repo, and run:
   ```bash
   ./install.sh
   ```
3. Enable Plymouth in `/etc/mkinitcpio.conf` (add `plymouth` before `sd-encrypt`/`encrypt`, e.g.):
   ```text
   HOOKS=(base systemd autodetect microcode modconf kms keyboard sd-vconsole plymouth block sd-encrypt filesystems fsck)
   ```
   Add `quiet splash` to your bootloader kernel parameters, then rebuild initramfs:
   ```bash
   sudo mkinitcpio -P
   ```
4. Validate MangoWM config syntax against `0.19.x` (`/etc/mango/config.conf`) before rebooting:
   ```bash
   mango -c ~/.config/mango/config.conf -p
   ```

## Installer Sections (`./install.sh`)

* **Part 1 — Mandatory Core (`core`, official Arch `extra`):**
  * **Hardware:** `amd-ucode`, `sof-firmware`, `mesa`, `vulkan-radeon`
  * **Boot & Login:** `plymouth`, `greetd`, `greetd-tuigreet` (writes `/etc/greetd/config.toml` from `etc/greetd/config.toml`)
  * **OS Plumbing:** `pipewire-pulse`, `pipewire-alsa` (+ native PipeWire 20-band EQ via `eqpick`/`pweq`), `iwd` (+ `systemd-networkd` + `systemd-resolved`, incl. 802.1X Enterprise/eduroam), `bluez` (+ on-demand `sd-bus` pairing agent in `btpick`), `polkit` (+ ~3 MB native `polkit-wl`), `nftables` (0 MB kernel firewall), `pacman-contrib` (`paccache.timer`), `systemd-oomd`, `udisks2`, `libnotify`, `xdg-user-dirs`
  * **WM & Core Session:** `mangowm`, `waybar`, `foot`, `fuzzel`, `mako` (+ DND), `swaybg`, `kanshi`, `wlr-randr`, `wdisplays`, `swaylock`, `swayidle`, `wlopm`, `brightnessctl`, `playerctl`, `grim`, `slurp`, `wf-recorder`, `wl-clipboard`, `wl-clip-persist`, `cliphist`, `imv`, `mpv`, `zathura` (+ `zathura-pdf-mupdf`), `7zip`, `unzip`, `unrar`, `xdg-desktop-portal-wlr`, `xdg-desktop-portal-gtk`, `wayland-protocols`, `fd`, plus compiled pure-Wayland widgets (`wallpick`, `calpick`, `audiopick`, `btpick`, `wifipick`, `syspick`, `eqpick`, `shotpick`, `shotdraw`, `clippick`, `polkit-wl`)
  * **File Manager & Theme:** `dolphin`, `kio-extras`, `archlinux-xdg-menu`, `kvantum` (`mono-dark`), `adw-gtk-theme`, `tela-circle-icon-theme-pink`, `ttf-jetbrains-mono-nerd`, `cantarell-fonts`, `noto-fonts-emoji`
  * Bootstraps `yay`, links configs + `~/Pictures/Wallpapers`, sets `gsettings`, enables base services, and masks idle-bloat user services.
* **Part 2 — Optional User Apps (`[Y/n]` per group):**
  * **`dev`:** `zsh`, `starship`, `neovim`, `git`, `github-cli`, `base-devel`, `cmake`, `btop`, `pnpm`, `ripgrep`, `curl` + AUR `autojump` (`j`)
  * **`apps`:** `zed`, `ttf-ibm-plex` + AUR `zen-browser-bin`, `delta-app-bin`
  * **`gaming`:** enables `[multilib]` + `gamemode`, `lib32-gamemode`, `mangohud`, `gamescope`, `steam`, `wine`, `linux-lts-headers` + AUR `hydra-launcher-bin`, `pcsx2-git`, `xpadneo-dkms`
  * **`polish`:** optional AUR `bibata-cursor-theme`, `qt6ct-kde`

```bash
./install.sh --dry-run             # Preview everything safely
./install.sh --no-packages         # Configs & services only
./install.sh --only core,dev,apps  # Selected sections only
```
