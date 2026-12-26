# Neovim Project Structure

This is what the basic structure of the Neovim configs looks like. The `nvim` folder should be placed inside the user's `.config/` directory.

```
 (D) ~/dotfiles
   (D) nvim             <- Main neovim config folder
   │ (D) lua            <- Place where all your lua configs go
   │ │ (D) plugins      <- Place where all your individual plugins go
   │ │ └ (F) pluginname.lua     <- Actual plugin file containing plugin config
   │ └ (F) vim-options.lua      <- Contains general nvim options
   └  (F) init.lua              <- Entry point for nvim configs

(D) = Directory
(F) = File
```
