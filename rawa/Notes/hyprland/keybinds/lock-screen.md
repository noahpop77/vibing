# Lock Screen

```
SUPER + L
```

> Lock the Hyprland session with `hyprlock`

Locks your screen immediately using `hyprlock`.

## Config

```lua
hl.bind(mainMod .. " + L", hl.dsp.exec_cmd("hyprlock"))
```
