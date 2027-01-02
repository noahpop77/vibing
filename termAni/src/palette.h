#ifndef PALETTE_H
#define PALETTE_H

#include <stdint.h>

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} RGB;

typedef enum {
    TC_DEFAULT = 0, /* terminal default fg/bg (preserves transparency & theme) */
    TC_ANSI,        /* terminal palette index 0..15 (30..37, 90..97) */
    TC_RGB,         /* explicit 24-bit RGB */
} TermColorKind;

typedef struct {
    uint8_t kind;
    uint8_t ansi;   /* 0..15 for TC_ANSI */
    uint8_t r;
    uint8_t g;
    uint8_t b;
} TermColor;

typedef struct {
    TermColor fg;
    uint8_t attr;   /* bitmask: 1=bold, 2=dim */
} ThemeStyle;

typedef enum {
    /* Terminal-native themes (use your terminal's own ANSI/OSC colors & transparency) */
    PAL_TERM = 0,
    PAL_TERM_GREEN,
    PAL_TERM_WARM,
    PAL_TERM_COOL,
    PAL_TERM_MONO,

    /* Explicit truecolor RGB palettes (still transparent bg unless --opaque) */
    PAL_NEON,
    PAL_MATRIX,
    PAL_SUNSET,
    PAL_OCEAN,
    PAL_FIRE,
    PAL_CYBER,
    PAL_PASTEL,
    PAL_MONO,
    PAL_COUNT
} PaletteId;

typedef struct {
    const char *name;
    int is_term_native;
    int stop_count;
    RGB stops[6];
    ThemeStyle term_stops[6];
} PaletteDef;

RGB rgb_make(uint8_t r, uint8_t g, uint8_t b);
RGB rgb_lerp(RGB a, RGB b, float t);
RGB rgb_scale(RGB c, float factor);

TermColor tc_default(void);
TermColor tc_ansi(uint8_t idx);
TermColor tc_rgb(RGB c);
int tc_eq(TermColor a, TermColor b);

/* Register live OSC-queried terminal palette for smooth truecolor theme interpolation. */
void palette_set_term_colors(const RGB ansi[16], RGB fg, RGB bg);
int palette_has_osc_colors(void);
RGB palette_term_bg(void);

int palette_parse(const char *name, PaletteId *out);
const char *palette_name(PaletteId id);
int palette_is_term_native(PaletteId id);

ThemeStyle palette_sample_style(PaletteId id, int use_tint, TermColor tint, float t);
RGB palette_sample_rgb(PaletteId id, int use_tint, RGB tint_rgb, float t);
ThemeStyle palette_accent_style(PaletteId id, int use_tint, TermColor tint);

int color_parse_themed(const char *s, TermColor *out_tc, RGB *out_rgb);
int color_parse(const char *s, RGB *out);

uint8_t rgb_to_ansi256(RGB c);
uint8_t rgb_to_ansi16(RGB c, int is_bg);

#endif
