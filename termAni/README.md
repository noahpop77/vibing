# tuianim

A double-buffered, flicker-free, always-transparent TUI animation suite in C11. Inspired by `/home/sawa/devenv/cprog/tuiAnimation`, built with OSC terminal palette interpolation, 2×4 Bayer-dithered Unicode Braille rendering, opt-in SGR mouse interaction, a wofi-style live-preview mode launcher, slideshow screensaver support, and 20 modes.

## Build & Run & My Favs

```sh
make                                                    # Builds the application
./build/tuianim                                         # launches plasma (default)
./build/tuianim --cycle 15 --shuffle --no-hud --exit-on-key   # screensaver mode
./build/tuianim --only pipes,boids,attractor,snow --cycle 10  # curated playlist
./build/tuianim --list                                  # list all modes
./build/tuianim --help                                  # full CLI options & keybindings
```
```
./tuianim --mode clock --size 3 --no-hud
./tuianim --mode snow --size 200 --no-hud --fps 240
./build/tuianim --mode snake --size 800 --no-hud --fps 240 --speed 10
./build/tuianim --mode random --size 6 --no-hud --fps 240

```


## Modes (20)

- `snake` — Smooth wrapping gradient ribbon snake with sparkle crumbs
- `random` — Organic fading mosaic blocks
- `rain` — Multi-layered Matrix digital rain with depth parallax & shimmer
- `bounce` — Sub-pixel bouncing block with comet trail & impact sparks
- `trail` — Autonomous Tron light-cycles with decaying trails
- `plasma` — 2×4 Braille-dithered sine-wave plasma
- `fire` — 2×4 Braille-dithered rising fire with floating spark embers
- `starfield` — 3D perspective warp starfield in Braille
- `life` — Conway's Game of Life with cell age coloring
- `wave` — 2×4 Braille multi-source interference ripples
- `fireworks` — Braille-trailed rockets & radial bursts
- `donut` — Lit z-buffered 3D torus in 2×4 Braille (`r` toggles classic ASCII)
- `pipes` — Box-drawing pipes with continuous FIFO aging tail
- `boids` — Toroidal flocking simulation in Braille with curved trails
- `snow` — Drifting snowfall that accumulates instantly without melting or flickering
- `sand` — 2×4 Braille falling-sand cellular automata forming layered dunes
- `cube` — Aspect-corrected spinning 3D wireframe cube + inner cube in Braille
- `attractor` — Rotating 3D Lorenz chaotic attractor in Braille
- `clock` — Scalable live clock (`↑`/`↓` scales size, `r` cycles snow/rain/starfield/clean bg)
- `mandelbrot` — Smooth zooming Mandelbrot fractal in Braille (`r` toggles real-time morphing Julia set)

## Interactive Controls

| Key | Action |
| --- | --- |
| `m` | Open wofi-style mode launcher (fuzzy highlight + live preview, `Esc` reverts) |
| `←` / `→` | Flip to previous / next mode |
| `i` | Toggle mouse interaction on / off (default: off) |
| `q` / `Esc` | Quit cleanly (`Ctrl+Z` suspends cleanly) |
| `Space` | Pause / resume |
| `c` | Clear / reset current animation |
| `+` / `-` | Adjust speed live |
| `↑` / `↓` | Adjust size / density / clock scale live |
| `r` | Randomize / burst / toggle mode variant (ASCII donut, Julia set, clock bg) |
| `h` / `?` | Toggle status HUD bar without resetting mode (default: on, `--no-hud` to start hidden) |
