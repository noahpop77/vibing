# Open zdrive Notes

```
SUPER + R
```

> Launch `zdrive` in Ghostty

Opens a Ghostty window running `zdrive` (`help = "ghostty -e zdrive"`) for quick access to your commands, keybinds, and system notes.

## Config

```lua
local help = "ghostty -e zdrive"
hl.bind(mainMod .. " + R", hl.dsp.exec_cmd(help))
```
