# ll

```bash
ll
```

> Detailed directory listing with hidden files and human-readable sizes

Runs `ls -l --color=auto -Fhoa`:

- `-l` — long listing format (permissions, size, timestamp)
- `-a` — includes hidden dotfiles
- `-h` — human-readable file sizes (`K`, `M`, `G`)
- `-o` — omits the group column for a cleaner view
- `-F` — appends file-type indicators (`/`, `*`, `@`)
