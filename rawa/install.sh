#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

make clean
make

BIN_DIR="/usr/local/bin"
if [ ! -d "$BIN_DIR" ]; then
    sudo install -d -m 755 "$BIN_DIR"
fi
sudo install -m 755 rawa "$BIN_DIR/rawa"
echo "Installed rawa to $BIN_DIR/rawa"

install_bash_completion() {
    local comp_dir="$1"
    local comp_file="$comp_dir/rawa"
    if [ ! -d "$comp_dir" ]; then
        echo "Creating $comp_dir..."
        sudo install -d -m 755 "$comp_dir"
    fi
    sudo tee "$comp_file" >/dev/null <<'EOF'
# Bash completion for rawa

_rawa() {
    local cur prev line
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD - 1]}"
    COMPREPLY=()

    case "$prev" in
        -d|--dir)
            while IFS= read -r line; do
                COMPREPLY+=("$line")
            done < <(compgen -d -- "$cur")
            return 0
            ;;
    esac

    if [[ "$cur" == -* || "$COMP_CWORD" -eq 1 ]]; then
        while IFS= read -r line; do
            COMPREPLY+=("$line")
        done < <(compgen -W "-d --dir -h --help -V --version" -- "$cur")
        return 0
    fi
}

complete -o filenames -F _rawa rawa
EOF
    sudo chmod 644 "$comp_file"
    echo "Installed bash completion to $comp_file"
}

install_zsh_completion() {
    local zsh_dir="$1"
    local zsh_file="$zsh_dir/_rawa"
    if [ ! -d "$zsh_dir" ]; then
        echo "Creating $zsh_dir..."
        sudo install -d -m 755 "$zsh_dir"
    fi
    sudo tee "$zsh_file" >/dev/null <<'EOF'
#compdef rawa

_rawa() {
    _arguments \
        '(-d --dir)'{-d,--dir}'[Override note directory]:directory:_directories' \
        '(-h --help)'{-h,--help}'[Show help message]' \
        '(-V --version)'{-V,--version}'[Show version]' \
        '*:query:'
}

_rawa "$@"
EOF
    sudo chmod 644 "$zsh_file"
    echo "Installed zsh completion to $zsh_file"
}

OS="$(uname -s)"
if [ "$OS" = "Darwin" ]; then
    install_zsh_completion "/usr/local/share/zsh/site-functions"
    if [ -d "/opt/homebrew/etc/bash_completion.d" ]; then
        install_bash_completion "/opt/homebrew/etc/bash_completion.d"
    elif [ -d "/usr/local/etc/bash_completion.d" ]; then
        install_bash_completion "/usr/local/etc/bash_completion.d"
    fi
else
    install_bash_completion "/usr/share/bash-completion/completions"
    if [ ! -f /usr/share/bash-completion/bash_completion ]; then
        echo "Note: install 'bash-completion' (sudo pacman -S bash-completion) for automatic tab-completion."
    fi
fi

CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/rawa"
CONFIG_FILE="$CONFIG_DIR/config"

if [ ! -f "$CONFIG_FILE" ]; then
    mkdir -p "$CONFIG_DIR"
    cat > "$CONFIG_FILE" <<'EOF'
# Required: directory containing your .md notes
note-location = ~/Notes

# Optional settings
editor = nvim
collapse-groups = false
sort = title
show-categories = true
# template = ~/.config/rawa/template.md
EOF
    chmod 644 "$CONFIG_FILE"
    echo "Created default config at $CONFIG_FILE"
    if [ ! -d "$HOME/Notes" ]; then
        mkdir -p "$HOME/Notes"
        echo "Created notes directory at $HOME/Notes"
    fi
else
    echo "Config already exists at $CONFIG_FILE (leaving untouched)"
fi
