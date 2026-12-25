# Minimal standalone zsh config (no HyDE hooks)

# History
HISTFILE="${ZDOTDIR:-$HOME/.config/zsh}/.zsh_history"
HISTSIZE=50000
SAVEHIST=50000
setopt APPEND_HISTORY SHARE_HISTORY HIST_IGNORE_DUPS HIST_IGNORE_SPACE

# Completion (case-insensitive, colored Tab menu only when you press Tab)
autoload -Uz compinit
compinit -d "${ZDOTDIR:-$HOME/.config/zsh}/.zcompdump"
command -v dircolors >/dev/null && eval "$(dircolors -b)"
zstyle ':completion:*' matcher-list 'm:{a-zA-Z}={A-Za-z}'
zstyle ':completion:*' menu select
zstyle ':completion:*' list-colors "${(s.:.)LS_COLORS}"

# History prefix search on Up/Down arrows
autoload -Uz up-line-or-beginning-search down-line-or-beginning-search
zle -N up-line-or-beginning-search
zle -N down-line-or-beginning-search
bindkey '^[[A' up-line-or-beginning-search
bindkey '^[[B' down-line-or-beginning-search
bindkey '^[OA' up-line-or-beginning-search
bindkey '^[OB' down-line-or-beginning-search

# Environment
export EDITOR=nvim
export VISUAL=nvim
export ELECTRON_OZONE_PLATFORM_HINT=auto
export GDK_BACKEND="wayland,x11"
export QT_QPA_PLATFORM="wayland;xcb"
export QT_QPA_PLATFORMTHEME=qt6ct
export XDG_MENU_PREFIX=arch-
export NEWT_COLORS='root=white,default border=gray,default window=white,default shadow=default,default title=white,default button=black,white actbutton=black,white compactbutton=white,default checkbox=white,default actcheckbox=black,white entry=white,black disentry=gray,default label=gray,default listbox=white,default actlistbox=black,white sellistbox=white,black actsellistbox=black,white textbox=white,default acttextbox=black,white emptyscale=,black fullscale=,white helpline=gray,default roottext=gray,default'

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
alias grep='grep --color=auto'
alias diff='diff --color=auto'
if command -v eza >/dev/null; then
  alias ls='eza -1 --icons=auto'
  alias l='eza -lh --icons=auto'
  alias ll='eza -lha --icons=auto --sort=name --group-directories-first'
  alias lt='eza --icons=auto --tree'
else
  alias ls='ls --color=auto'
  alias l='ls -lh --color=auto'
  alias ll='ls -lha --color=auto'
fi

# Prompt (starship)
export STARSHIP_CONFIG="$HOME/.config/starship/starship.toml"
command -v starship >/dev/null && eval "$(starship init zsh)"

# Node version manager (fnm)
command -v fnm >/dev/null && eval "$(fnm env --use-on-cd)"

# Directory jumping (autojump -> `j`)
[ -r /usr/share/autojump/autojump.zsh ] && source /usr/share/autojump/autojump.zsh

# Local untracked secrets (API keys, etc. — never committed to git)
[ -r "${ZDOTDIR:-$HOME/.config/zsh}/secrets.zsh" ] && source "${ZDOTDIR:-$HOME/.config/zsh}/secrets.zsh"

# Ctrl+R fuzzy history search (HyDE default: vanilla fzf --zsh, 0 MB idle)
command -v fzf >/dev/null && eval "$(fzf --zsh)"

# Fish-like ghost autosuggestions & live command syntax highlighting (0 MB idle)
ZSH_AUTOSUGGEST_STRATEGY=(history completion)
ZSH_AUTOSUGGEST_HIGHLIGHT_STYLE='fg=8'
[ -r /usr/share/zsh/plugins/zsh-autosuggestions/zsh-autosuggestions.zsh ] && \
  source /usr/share/zsh/plugins/zsh-autosuggestions/zsh-autosuggestions.zsh
# Must stay last in .zshrc:
[ -r /usr/share/zsh/plugins/zsh-syntax-highlighting/zsh-syntax-highlighting.zsh ] && \
  source /usr/share/zsh/plugins/zsh-syntax-highlighting/zsh-syntax-highlighting.zsh
