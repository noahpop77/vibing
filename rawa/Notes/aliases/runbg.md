# runbg

```bash
runbg <command> [args...]
```

> Launch a command silently and detached in the background

Validates that the target command exists, then runs it via `nohup "$@" >/dev/null 2>&1 &` and calls `disown` so closing your terminal will not kill the process.

## Definition

```bash
runbg() {
  if [ "$#" -eq 0 ]; then
    echo "runbg: pass a command you want to make run in the background" >&2
    return 1
  fi

  if ! command -v -- "$1" >/dev/null 2>&1; then
    echo "runbg: command not found: $1" >&2
    return 1
  fi

  nohup "$@" >/dev/null 2>&1 &
  disown
}
```
