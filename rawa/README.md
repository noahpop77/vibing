# rawa

A lightweight, dependency-free C11 TUI for browsing modular Markdown notes on useful commands, system configurations, and references.

Designed to blend naturally into your terminal emulator (Ghostty, Alacritty, Kitty, etc.)—it uses only your terminal's native 16-color palette and default transparent background, never overriding your theme or opacity.

## Project Structure

```
rawa/
├── Makefile
├── install.sh        # Rebuilds and installs binary + shell completion (Linux & macOS)
├── README.md
├── notes/            # Categorized Markdown notes (`rawa -d notes`)
└── src/
    ├── rawa.h        # Shared types and module interfaces
    ├── notes.c       # Config parser, recursive .md loader, search filter
    ├── tui.c         # Zero-dependency ANSI/VT100 TUI, mouse & Markdown renderer
    └── main.c        # Event loop, CLI flags, clipboard integration
```

## Build & Install (Linux & macOS)

Requires only a C11 compiler (`cc` / `gcc` / `clang` — Xcode Command Line Tools on macOS) and `make`.

```sh
make
# Install to /usr/local/bin:
sudo make install
# Or rebuild + install binary and shell completions (bash on Linux, zsh/bash on macOS):
./install.sh
# Or install to ~/.local/bin without sudo:
make install PREFIX="$HOME/.local"
```

Try it immediately (or pre-filter on launch with a search query):

```sh
./rawa -d notes
rawa vim          # open pre-filtered to "vim"
rawa @tools       # open pre-filtered to the [tools] tag only
```

## Configuration (`~/.config/rawa/config`)

`rawa` reads `$XDG_CONFIG_HOME/rawa/config` (falling back to `~/.config/rawa/config`).

Create `~/.config/rawa/config` using `key = value` syntax (`#` lines are comments, `~` expands to `$HOME`):

```ini
# Required: path to the directory containing your .md note files
note-location = ~/notes/rawa

# Optional: editor for creating ('n') and editing ('e') notes.
# Falls back to $VISUAL, then $EDITOR, then "vi".
editor = nvim

# Optional: custom template file for new notes (default: ~/.config/rawa/template.md)
# template = ~/.config/rawa/template.md

# Optional: show subfolder names as [category] tags (default: true)
show-categories = true

# Optional: sort order — "title" or "filename" (default: title)
sort = title
```

## New Note Template (`~/.config/rawa/template.md`)

When you press **`n`** to create a new note, `rawa` looks for `~/.config/rawa/template.md` (or the `template = ...` path in your config). If it doesn't exist, a built-in default template is used.

You can write any Markdown you want in `template.md`, and optionally use these placeholders:

- `{{title}}` — the note name you typed (e.g. `ripgrep` or `Check Disk Usage`)
- `{{category}}` — the subfolder/category if you typed one (e.g. `tools`), or empty
- `{{date}}` — today's date (`YYYY-MM-DD`)

Example `~/.config/rawa/template.md`:

````markdown
# {{title}}

```bash

```

> Short summary

Description here.
````

## Note Format

Place `.md` files anywhere inside your `note-location` directory (subfolders automatically act as optional categories). Each note follows standard Markdown:

```markdown
# Check Listening Ports

```bash
ss -tulpn
```

Lists all listening TCP and UDP sockets along with the process holding each port.
```

- The first `# Heading` becomes the entry title (falls back to the filename if omitted).
- Fenced code blocks (` ``` `) render in clean rounded boxes and can be copied with `c` while viewing a note.
- Subheadings (`##`, `###`), bullet lists (`- `), blockquotes (`> `), inline `` `code` ``, and `**bold**` are all rendered cleanly with automatic word-wrapping.

## Controls

| View | Key / Action | Effect |
|---|---|---|
| Both | `h` | Toggle centered help popup showing all controls |
| Both | `Ctrl+C` | Quit immediately |
| Both | `r` | Reload notes from disk |
| Both | `e` | Edit selected/current note in configured editor (`editor` / `$EDITOR` / `vi`) |
| Both | `m` | Move / retag single note (`Tab` / `Shift+Tab` autocompletes tags; prunes empty folders) |
| Both | `M` (`Shift+M`) | Rename entire tag directory on disk (updates all notes under that tag) |
| Both | `R` (`Shift+R`) | Delete selected note (type note title + `Enter` to confirm; prunes empty folders) |
| List | `q` | Quit |
| List | `n` | Create a new note from template (`Tab` / `Shift+Tab` autocompletes existing tags) |
| List | `↑`/`↓`, `j`/`k`, Mouse wheel | Move selection |
| List | `PgUp`/`PgDn`, `Ctrl+U`/`Ctrl+D`, `g`/`G` | Fast jump through large note lists |
| List | `Enter`, `→`, `l`, or **Click** | Open selected note |
| List | `/` | Live search (`@tag` or `#tag` filters strictly by category tag) |
| Note | `↑`/`↓` | Flip to previous / next note in list order |
| Note | `j`/`k`, `PgUp`/`PgDn`, Mouse wheel | Scroll inside note |
| Note | `c` | Copy first code block command to clipboard |
| Note | `q`, `Esc`, `Backspace`, `←`, or **Click `← Back`** | Return to note list |
