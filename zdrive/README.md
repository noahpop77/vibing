# zdrive

A lightweight, dependency-free C11 TUI for browsing modular Markdown notes on useful commands, system configurations, and references.

Designed to blend naturally into your terminal emulator (Ghostty, Alacritty, Kitty, etc.)—it uses only your terminal's native 16-color palette and default transparent background, never overriding your theme or opacity.

## Project Structure

```
zdrive/
├── Makefile
├── install.sh        # Rebuilds and installs binary + bash completion
├── README.md
├── notes/            # Categorized Markdown notes (`zdrive -d notes`)
└── src/
    ├── zdrive.h      # Shared types and module interfaces
    ├── notes.c       # Config parser, recursive .md loader, search filter
    ├── tui.c         # Zero-dependency ANSI/VT100 TUI, mouse & Markdown renderer
    └── main.c        # Event loop, CLI flags, clipboard integration
```

## Build & Install

```sh
make
# Install to /usr/local/bin:
sudo make install
# Or install to ~/.local/bin:
make install PREFIX="$HOME/.local"
```

Try it immediately with the included notes folder:

```sh
./zdrive -d notes
```

## Configuration (`~/.config/zdrive/config`)

`zdrive` reads `$XDG_CONFIG_HOME/zdrive/config` (falling back to `~/.config/zdrive/config`).

Create `~/.config/zdrive/config` using `key = value` syntax (`#` lines are comments, `~` expands to `$HOME`):

```ini
# Required: path to the directory containing your .md note files
note-location = ~/notes/zdrive

# Optional: editor for creating ('n') and editing ('e') notes.
# Falls back to $VISUAL, then $EDITOR, then "vi".
editor = nvim

# Optional: custom template file for new notes (default: ~/.config/zdrive/template.md)
# template = ~/.config/zdrive/template.md

# Optional: show subfolder names as [category] tags (default: true)
show-categories = true

# Optional: sort order — "title" or "filename" (default: title)
sort = title
```

## New Note Template (`~/.config/zdrive/template.md`)

When you press **`n`** to create a new note, `zdrive` looks for `~/.config/zdrive/template.md` (or the `template = ...` path in your config). If it doesn't exist, a built-in default template is used.

You can write any Markdown you want in `template.md`, and optionally use these placeholders:

- `{{title}}` — the note name you typed (e.g. `ripgrep` or `Check Disk Usage`)
- `{{category}}` — the subfolder/category if you typed one (e.g. `tools`), or empty
- `{{date}}` — today's date (`YYYY-MM-DD`)

Example `~/.config/zdrive/template.md`:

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
| Both | `q` or `Ctrl+C` | Quit |
| Both | `r` | Reload notes from disk |
| Both | `e` | Edit selected/current note in configured editor (`editor` / `$EDITOR` / `vi`) |
| Both | `R` (`Shift+R`) | Delete selected note (type note title + `Enter` to confirm) |
| List | `n` | Create a new note from template and open it in your editor |
| List | `↑`/`↓`, `j`/`k`, Mouse wheel | Move selection |
| List | `PgUp`/`PgDn`, `Ctrl+U`/`Ctrl+D`, `g`/`G` | Fast jump through large note lists |
| List | `Enter`, `→`, `l`, or **Click** | Open selected note |
| List | `/` | Live search/filter by title, category, command, or body |
| Note | `↑`/`↓` | Flip to previous / next note in list order |
| Note | `j`/`k`, `PgUp`/`PgDn`, Mouse wheel | Scroll inside note |
| Note | `c` | Copy first code block command to clipboard |
| Note | `Esc`, `Backspace`, `←`, `h`, or **Click `← Back`** | Return to note list |
