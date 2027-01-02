#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const ModeInfo MODE_TABLE[MODE_COUNT] = {
    [MODE_SNAKE]      = { MODE_SNAKE,      "snake",      "Smooth wrapping gradient ribbon snake",           28, PAL_TERM       },
    [MODE_RANDOM]     = { MODE_RANDOM,     "random",     "Fading mosaic blocks across the screen",           3, PAL_TERM       },
    [MODE_RAIN]       = { MODE_RAIN,       "rain",       "Layered Matrix-style digital rain",                3, PAL_TERM_GREEN },
    [MODE_BOUNCE]     = { MODE_BOUNCE,     "bounce",     "Bouncing block with comet trail & sparks",         6, PAL_TERM_WARM  },
    [MODE_TRAIL]      = { MODE_TRAIL,      "trail",      "Autonomous Tron-like fading light-cycles",         3, PAL_TERM_COOL  },
    [MODE_PLASMA]     = { MODE_PLASMA,     "plasma",     "Braille-dithered sine-wave plasma",                4, PAL_TERM       },
    [MODE_FIRE]       = { MODE_FIRE,       "fire",       "Braille-dithered rising fire with embers",         5, PAL_TERM_WARM  },
    [MODE_STARFIELD]  = { MODE_STARFIELD,  "starfield",  "3D perspective warp starfield with streaks",       4, PAL_TERM_COOL  },
    [MODE_LIFE]       = { MODE_LIFE,       "life",       "Conway's Game of Life with cell age coloring",     4, PAL_TERM       },
    [MODE_WAVE]       = { MODE_WAVE,       "wave",       "Braille multi-source interference ripples",        3, PAL_TERM_COOL  },
    [MODE_FIREWORKS]  = { MODE_FIREWORKS,  "fireworks",  "Particle rockets and radial burst explosions",     5, PAL_TERM_WARM  },
    [MODE_DONUT]      = { MODE_DONUT,      "donut",      "Lit z-buffered 3D torus (Braille/ASCII)",          5, PAL_TERM       },
    [MODE_PIPES]      = { MODE_PIPES,      "pipes",      "Box-drawing pipes with continuous aging tail",     4, PAL_TERM       },
    [MODE_BOIDS]      = { MODE_BOIDS,      "boids",      "Toroidal flocking simulation in Braille dots",     4, PAL_TERM_COOL  },
    [MODE_SNOW]       = { MODE_SNOW,       "snow",       "Smooth drifting snowfall with bottom drifts",      4, PAL_TERM_MONO  },
    [MODE_SAND]       = { MODE_SAND,       "sand",       "2x4 Braille falling-sand layered dunes",           4, PAL_TERM_WARM  },
    [MODE_CUBE]       = { MODE_CUBE,       "cube",       "Spinning 3D wireframe cube in Unicode Braille",    5, PAL_TERM       },
    [MODE_ATTRACTOR]  = { MODE_ATTRACTOR,  "attractor",  "Rotating 3D Lorenz chaotic attractor in Braille",  5, PAL_TERM_COOL  },
    [MODE_CLOCK]      = { MODE_CLOCK,      "clock",      "Scalable live clock with ambient backgrounds",     2, PAL_TERM       },
    [MODE_MANDELBROT] = { MODE_MANDELBROT, "mandelbrot", "Zooming Mandelbrot / Julia fractal in Braille",    5, PAL_TERM       },
};

const ModeInfo *mode_get_info(ModeId id) {
    if (id < 0 || id >= MODE_COUNT) return &MODE_TABLE[MODE_PLASMA];
    return &MODE_TABLE[id];
}

int mode_parse_name(const char *s, ModeId *out) {
    if (!s || !out) return 0;
    const char *name = (s[0] == '-' && s[1] == '-') ? s + 2 : s;
    for (int i = 0; i < MODE_COUNT; i++) {
        if (strcasecmp(name, MODE_TABLE[i].name) == 0) {
            *out = (ModeId)i;
            return 1;
        }
    }
    return 0;
}

static int parse_int_range(const char *s, int min_v, int max_v, int *out) {
    if (!s || *s == '\0') return 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < min_v || v > max_v) return 0;
    *out = (int)v;
    return 1;
}

static int parse_double_range(const char *s, double min_v, double max_v, double *out) {
    if (!s || *s == '\0') return 0;
    char *end = NULL;
    double v = strtod(s, &end);
    if (end == s || *end != '\0' || v < min_v || v > max_v) return 0;
    *out = v;
    return 1;
}

static int parse_u32(const char *s, uint32_t *out) {
    if (!s || *s == '\0') return 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0') return 0;
    *out = (uint32_t)v;
    return 1;
}

static int parse_mode_list(const char *s, uint32_t *mask_out) {
    if (!s || !*s) return 0;
    uint32_t mask = 0;
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", s);
    char *p = buf;
    while (*p) {
        char *comma = strchr(p, ',');
        if (comma) *comma = '\0';
        while (*p && isspace((unsigned char)*p)) p++;
        char *end = p + strlen(p);
        while (end > p && isspace((unsigned char)end[-1])) *--end = '\0';
        ModeId id;
        if (!mode_parse_name(p, &id)) return 0;
        mask |= (1u << (unsigned int)id);
        if (!comma) break;
        p = comma + 1;
    }
    if (mask == 0) return 0;
    *mask_out = mask;
    return 1;
}

Config config_default(void) {
    Config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.mode = MODE_PLASMA;
    cfg.fps = DEFAULT_FPS;
    cfg.speed = DEFAULT_SPEED;
    cfg.size = MODE_TABLE[MODE_PLASMA].default_size;
    cfg.palette = MODE_TABLE[MODE_PLASMA].default_palette;
    cfg.color_mode = COLOR_MODE_AUTO;
    cfg.show_hud = 1;
    cfg.duration = 0.0;
    cfg.cycle_sec = 0.0;
    cfg.shuffle = 0;
    cfg.exit_on_key = 0;
    cfg.mode_mask = (1u << MODE_COUNT) - 1u;
    cfg.mouse_enabled = 0;
    cfg.use_osc = 1;
    return cfg;
}

void config_print_list(void) {
    printf("Modes (%d):\n", MODE_COUNT);
    for (int i = 0; i < MODE_COUNT; i++) {
        printf("  %-12s %s\n", MODE_TABLE[i].name, MODE_TABLE[i].desc);
    }
}

void config_print_help(const char *prog) {
    const char *p = (prog && *prog) ? prog : "./build/tuianim";
    printf("tuianim - transparent, terminal-theme TUI animations\n\n");
    printf("Usage:\n");
    printf("  %s --<mode> [options]\n", p);
    printf("  %s --mode <name> [options]\n\n", p);
    config_print_list();
    printf("\nOptions:\n");
    printf("  --mode <name>         Select animation mode\n");
    printf("  --fps <n>             Target FPS, 1..240 (default: %d)\n", DEFAULT_FPS);
    printf("  --speed <n>           Speed multiplier, %.1f..%.0f (default: %.1f)\n",
           MIN_SPEED, MAX_SPEED, DEFAULT_SPEED);
    printf("  --size <n>            Mode-specific size/density, 1..200 (snake: 1..800)\n");
    printf("  --color-mode <m>      auto | truecolor | 256 | ansi (default: auto)\n");
    printf("  --hud / --no-hud      Show or hide bottom status bar (default: on)\n");
    printf("  --cycle <sec>         Auto-cycle modes every N seconds (slideshow)\n");
    printf("  --shuffle             Shuffle order when cycling modes\n");
    printf("  --only <m1,m2,...>    Limit slideshow cycling to selected modes\n");
    printf("  --exit-on-key         Screensaver mode: exit immediately on any keypress\n");
    printf("  --mouse               Enable SGR mouse interaction (default: off)\n");
    printf("  --no-osc              Disable OSC terminal palette probing (use ANSI 16)\n");
    printf("  --duration <sec>      Auto-exit after N seconds\n");
    printf("  --seed <n>            RNG seed\n");
    printf("  --list                List available modes\n");
    printf("  -h, --help            Show this help message\n\n");
    printf("Interactive Controls:\n");
    printf("  m                     Open wofi-style mode launcher (live preview + fuzzy search)\n");
    printf("  Left / Right          Flip to previous / next mode\n");
    printf("  i                     Toggle mouse interaction on / off\n");
    printf("  q / Esc               Quit cleanly (Ctrl+Z suspends cleanly)\n");
    printf("  Space                 Pause / resume\n");
    printf("  c                     Clear / reset current animation\n");
    printf("  + / -                 Adjust speed live\n");
    printf("  Up / Down             Adjust size / density / clock scale live\n");
    printf("  r                     Randomize / burst / toggle mode variant\n");
    printf("  h / ?                 Toggle status HUD bar without resetting mode\n");
}

int config_parse(Config *cfg, int argc, char **argv, char *err, size_t err_size) {
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            config_print_help(argc > 0 ? argv[0] : NULL);
            return -1;
        }
        if (strcmp(arg, "--list") == 0) {
            config_print_list();
            return -1;
        }

        ModeId parsed_mode;
        if (mode_parse_name(arg, &parsed_mode)) {
            cfg->mode = parsed_mode;
            cfg->mode_explicit = 1;
            continue;
        }

        if (strcmp(arg, "--mode") == 0) {
            if (i + 1 >= argc || !mode_parse_name(argv[i + 1], &parsed_mode)) {
                snprintf(err, err_size, "Invalid or missing value for --mode");
                return 0;
            }
            cfg->mode = parsed_mode;
            cfg->mode_explicit = 1;
            i++;
        } else if (strcmp(arg, "--fps") == 0) {
            if (i + 1 >= argc || !parse_int_range(argv[i + 1], 1, 240, &cfg->fps)) {
                snprintf(err, err_size, "Invalid value for --fps (expected 1..240)");
                return 0;
            }
            i++;
        } else if (strcmp(arg, "--speed") == 0) {
            if (i + 1 >= argc || !parse_double_range(argv[i + 1], MIN_SPEED, MAX_SPEED, &cfg->speed)) {
                snprintf(err, err_size, "Invalid value for --speed (expected %.1f..%.0f)",
                         MIN_SPEED, MAX_SPEED);
                return 0;
            }
            i++;
        } else if (strcmp(arg, "--size") == 0) {
            if (i + 1 >= argc || !parse_int_range(argv[i + 1], 1, 800, &cfg->size)) {
                snprintf(err, err_size, "Invalid value for --size (expected 1..200, or 1..800 for snake)");
                return 0;
            }
            cfg->size_explicit = 1;
            i++;
        } else if (strcmp(arg, "--color-mode") == 0) {
            if (i + 1 >= argc) {
                snprintf(err, err_size, "Missing value for --color-mode");
                return 0;
            }
            const char *m = argv[i + 1];
            if (strcasecmp(m, "auto") == 0)           cfg->color_mode = COLOR_MODE_AUTO;
            else if (strcasecmp(m, "truecolor") == 0) cfg->color_mode = COLOR_MODE_TRUECOLOR;
            else if (strcasecmp(m, "256") == 0)       cfg->color_mode = COLOR_MODE_256;
            else if (strcasecmp(m, "ansi") == 0 || strcasecmp(m, "16") == 0)
                                                      cfg->color_mode = COLOR_MODE_ANSI16;
            else {
                snprintf(err, err_size, "Invalid --color-mode: %s", m);
                return 0;
            }
            i++;
        } else if (strcmp(arg, "--hud") == 0) {
            cfg->show_hud = 1;
        } else if (strcmp(arg, "--no-hud") == 0) {
            cfg->show_hud = 0;
        } else if (strcmp(arg, "--cycle") == 0) {
            if (i + 1 >= argc || !parse_double_range(argv[i + 1], 0.5, 86400.0, &cfg->cycle_sec)) {
                snprintf(err, err_size, "Invalid value for --cycle (expected 0.5..86400)");
                return 0;
            }
            i++;
        } else if (strcmp(arg, "--shuffle") == 0) {
            cfg->shuffle = 1;
        } else if (strcmp(arg, "--only") == 0) {
            if (i + 1 >= argc || !parse_mode_list(argv[i + 1], &cfg->mode_mask)) {
                snprintf(err, err_size, "Invalid mode list for --only (expected comma-separated mode names)");
                return 0;
            }
            i++;
        } else if (strcmp(arg, "--exit-on-key") == 0) {
            cfg->exit_on_key = 1;
        } else if (strcmp(arg, "--mouse") == 0) {
            cfg->mouse_enabled = 1;
        } else if (strcmp(arg, "--no-mouse") == 0) {
            cfg->mouse_enabled = 0;
        } else if (strcmp(arg, "--no-osc") == 0) {
            cfg->use_osc = 0;
        } else if (strcmp(arg, "--duration") == 0) {
            if (i + 1 >= argc || !parse_double_range(argv[i + 1], 0.05, 86400.0, &cfg->duration)) {
                snprintf(err, err_size, "Invalid value for --duration (expected 0.05..86400)");
                return 0;
            }
            i++;
        } else if (strcmp(arg, "--seed") == 0) {
            if (i + 1 >= argc || !parse_u32(argv[i + 1], &cfg->seed)) {
                snprintf(err, err_size, "Invalid value for --seed");
                return 0;
            }
            cfg->seed_explicit = 1;
            i++;
        } else {
            snprintf(err, err_size, "Unknown argument: %s", arg);
            return 0;
        }
    }

    if (!cfg->mode_explicit && !(cfg->mode_mask & (1u << (unsigned int)cfg->mode))) {
        for (int i = 0; i < MODE_COUNT; i++) {
            if (cfg->mode_mask & (1u << (unsigned int)i)) {
                cfg->mode = (ModeId)i;
                break;
            }
        }
    }

    const ModeInfo *info = mode_get_info(cfg->mode);
    int max_size = (cfg->mode == MODE_SNAKE) ? 800 : 200;
    if (!cfg->size_explicit) {
        cfg->size = info->default_size;
    } else if (cfg->size > max_size) {
        snprintf(err, err_size, "Invalid value for --size (expected 1..%d for %s)",
                 max_size, info->name);
        return 0;
    }
    cfg->palette = info->default_palette;
    return 1;
}
