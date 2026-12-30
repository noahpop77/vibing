# Region Screenshot

```
HOME
```

> Capture a selected screen region directly to the clipboard

Launches `hyprshot -m region --clipboard-only` so you can drag-select a region of the screen and copy it straight to your clipboard without saving a file.

## Config

```lua
hl.bind("HOME", hl.dsp.exec_cmd("hyprshot -m region --clipboard-only"))
```
