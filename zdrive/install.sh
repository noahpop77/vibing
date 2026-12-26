#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")"

make clean
make
sudo install -m 755 zdrive /usr/local/bin/zdrive
echo "Installed zdrive to /usr/local/bin/zdrive"



# BASH COMPLETION CODE =========================================================
COMP_DIR="/usr/share/bash-completion/completions"
COMP_FILE="$COMP_DIR/zdrive"

if [ ! -d "$COMP_DIR" ]; then
    echo "Creating $COMP_DIR..."
    sudo install -d -m 755 "$COMP_DIR"
fi

sudo tee "$COMP_FILE" >/dev/null <<'EOF'
# Bash completion for zdrive

_zdrive() {
    local cur prev
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD - 1]}"

    case "$prev" in
        -d|--dir)
            mapfile -t COMPREPLY < <(compgen -d -- "$cur")
            return 0
            ;;
    esac

    if [[ "$cur" == -* || "$COMP_CWORD" -eq 1 ]]; then
        mapfile -t COMPREPLY < <(compgen -W "-d --dir -h --help -V --version" -- "$cur")
        return 0
    fi
}

complete -o filenames -F _zdrive zdrive
EOF
sudo chmod 644 "$COMP_FILE"

if [ -f "$COMP_FILE" ]; then
    echo "Installed bash completion to $COMP_FILE"
fi
if [ ! -f /usr/share/bash-completion/bash_completion ]; then
    echo "Note: install 'bash-completion' (sudo pacman -S bash-completion) for automatic tab-completion."
fi
