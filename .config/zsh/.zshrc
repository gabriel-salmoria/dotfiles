# Minimal standalone zsh config (no HyDE hooks)

# History
HISTFILE="${ZDOTDIR:-$HOME/.config/zsh}/.zsh_history"
HISTSIZE=50000
SAVEHIST=50000
setopt APPEND_HISTORY SHARE_HISTORY HIST_IGNORE_DUPS HIST_IGNORE_SPACE

# Case-insensitive tab completion
autoload -Uz compinit
compinit -d "${ZDOTDIR:-$HOME/.config/zsh}/.zcompdump"
zstyle ':completion:*' matcher-list 'm:{a-zA-Z}={A-Za-z}'

# Environment
export EDITOR=nvim
export VISUAL=nvim
export ELECTRON_OZONE_PLATFORM_HINT=auto
export GDK_BACKEND="wayland,x11"
export QT_QPA_PLATFORM="wayland;xcb"
export QT_QPA_PLATFORMTHEME=qt6ct
export XDG_MENU_PREFIX=arch-

# Word navigation (treat / and : as word boundaries)
WORDCHARS=${WORDCHARS//[\/:]/}
bindkey "^[[1;5D" backward-word
bindkey "^[[1;5C" forward-word
bindkey "^[[1;3D" vi-backward-blank-word
bindkey "^[[1;3C" vi-forward-blank-word

# Aliases
unalias gh 2>/dev/null
alias vim=nvim
alias mkdir='mkdir -p'
command -v eza >/dev/null && {
  alias ls='eza -1 --icons=auto'
  alias l='eza -lh --icons=auto'
  alias ll='eza -lha --icons=auto --sort=name --group-directories-first'
  alias lt='eza --icons=auto --tree'
}

# Prompt (starship)
export STARSHIP_CONFIG="$HOME/.config/starship/starship.toml"
command -v starship >/dev/null && eval "$(starship init zsh)"

# Node version manager (fnm)
command -v fnm >/dev/null && eval "$(fnm env --use-on-cd)"

# Directory jumping (autojump -> `j`)
[ -r /usr/share/autojump/autojump.zsh ] && source /usr/share/autojump/autojump.zsh

# Local untracked secrets (API keys, etc. — never committed to git)
[ -r "${ZDOTDIR:-$HOME/.config/zsh}/secrets.zsh" ] && source "${ZDOTDIR:-$HOME/.config/zsh}/secrets.zsh"
