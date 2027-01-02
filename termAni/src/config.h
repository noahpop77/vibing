#ifndef CONFIG_H
#define CONFIG_H

#include "palette.h"
#include "term.h"

#include <stddef.h>
#include <stdint.h>

typedef enum {
    MODE_SNAKE = 0,
    MODE_RANDOM,
    MODE_RAIN,
    MODE_BOUNCE,
    MODE_TRAIL,
    MODE_PLASMA,
    MODE_FIRE,
    MODE_STARFIELD,
    MODE_LIFE,
    MODE_WAVE,
    MODE_FIREWORKS,
    MODE_DONUT,
    MODE_PIPES,
    MODE_BOIDS,
    MODE_SNOW,
    MODE_SAND,
    MODE_CUBE,
    MODE_ATTRACTOR,
    MODE_CLOCK,
    MODE_MANDELBROT,
    MODE_COUNT
} ModeId;

typedef struct {
    ModeId id;
    const char *name;
    const char *desc;
    int default_size;
    PaletteId default_palette;
} ModeInfo;

typedef struct {
    ModeId mode;
    int mode_explicit;
    int fps;
    double speed;
    int size;
    int size_explicit;
    PaletteId palette;
    ColorMode color_mode;
    int show_hud;         /* 1 = on by default; toggle with 'h' or --no-hud */
    double duration;      /* <= 0 means run forever */
    double cycle_sec;     /* > 0 auto-cycles modes every N seconds */
    int shuffle;          /* randomize order when cycling */
    int exit_on_key;      /* screensaver mode: exit on any key */
    uint32_t mode_mask;   /* bitmask of allowed modes for --cycle / --only */
    int mouse_enabled;    /* 0 = off by default; toggle live with 'i' or pass --mouse */
    int use_osc;          /* 1 = query OSC 4/10/11 terminal colors (default) */
    uint32_t seed;
    int seed_explicit;
} Config;

#define DEFAULT_FPS 60
#define DEFAULT_SPEED 1.0
#define MIN_SPEED 0.1
#define MAX_SPEED 10.0

const ModeInfo *mode_get_info(ModeId id);
int mode_parse_name(const char *s, ModeId *out);

Config config_default(void);
void config_print_help(const char *prog);
void config_print_list(void);

/*
 * Returns:
 *   1  parsed successfully
 *   0  parse error (err populated)
 *  -1  help or list already printed; exit 0
 */
int config_parse(Config *cfg, int argc, char **argv, char *err, size_t err_size);

#endif
