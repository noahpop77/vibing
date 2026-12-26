# clc — Copy Last Command

Minimal, dependency-free C11 tool that copies the last terminal command—or its printed output (`--out`)—to your system clipboard.

## Structure

```
clc/
├── Makefile
├── README.md
└── src/
    ├── clc.c            # Portable core: CLI, ANSI cleaner, history fallback, shell hooks
    ├── platform.h       # Tiny OS backend interface (clipboard, PTY, file I/O)
    └── platform_linux.c # Linux/POSIX implementation (swap/add file to port to macOS/Windows)
```

## Build & Install

```sh
make
# or without make:
cc -std=c11 -O2 -Isrc src/clc.c src/platform_linux.c -o clc

# install to ~/.local/bin (or sudo make install for /usr/local/bin):
make install PREFIX="$HOME/.local"
```

## Setup

Add one line to your shell config (or run `./clc shell` to try it immediately):

- **Bash** (`~/.bashrc`): `eval "$(clc init bash)"`
- **Zsh** (`~/.zshrc`): `eval "$(clc init zsh)"`
- **Fish** (`~/.config/fish/config.fish`): `clc init fish | source`
- **Ghostty** (`~/.config/ghostty/config`, optional alternative): `command = /path/to/clc shell`

## Usage

```sh
$ ls
clc  Makefile  README.md  src

$ clc
Copied: ls

$ clc --out
Copied: clc  Makefile  README.md  src
```

Flags:
- `-o, --out` — copy the printed output of the last command
- `--raw` — keep ANSI escape codes (with `--out`)
- `-n, --no-copy` — print to stdout without touching the clipboard
- `--osc52` — force OSC 52 terminal clipboard
- `-q, --quiet` — suppress `Copied: ...` output
