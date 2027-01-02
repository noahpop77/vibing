#include "palette.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define P_NONE 0
#define P_BOLD 1
#define P_DIM  2

#define TS_DEF(a)     { { TC_DEFAULT, 0, 0, 0, 0 }, (a) }
#define TS_ANSI(i, a) { { TC_ANSI, (uint8_t)(i), 0, 0, 0 }, (a) }

static int g_has_osc = 0;
static RGB g_osc_ansi[16];
static RGB g_osc_fg = {220, 224, 236};
static RGB g_osc_bg = {6, 7, 12};

static const PaletteDef PALETTES[PAL_COUNT] = {
    [PAL_TERM] = {
        .name = "term",
        .is_term_native = 1,
        .stop_count = 6,
        .term_stops = {
            TS_DEF(P_DIM),
            TS_ANSI(4, P_DIM),
            TS_ANSI(6, P_NONE),
            TS_ANSI(5, P_NONE),
            TS_ANSI(14, P_BOLD),
            TS_DEF(P_BOLD),
        },
        .stops = {
            {20, 24, 34}, {64, 118, 210}, {52, 198, 214},
            {210, 92, 224}, {120, 240, 248}, {244, 246, 252}
        }
    },
    [PAL_TERM_GREEN] = {
        .name = "term-green",
        .is_term_native = 1,
        .stop_count = 5,
        .term_stops = {
            TS_ANSI(2, P_DIM),
            TS_ANSI(2, P_NONE),
            TS_ANSI(10, P_NONE),
            TS_ANSI(10, P_BOLD),
            TS_ANSI(15, P_BOLD),
        },
        .stops = {
            {10, 56, 24}, {36, 178, 72}, {108, 238, 120},
            {168, 252, 176}, {240, 255, 244}
        }
    },
    [PAL_TERM_WARM] = {
        .name = "term-warm",
        .is_term_native = 1,
        .stop_count = 5,
        .term_stops = {
            TS_ANSI(1, P_DIM),
            TS_ANSI(1, P_NONE),
            TS_ANSI(3, P_NONE),
            TS_ANSI(11, P_BOLD),
            TS_ANSI(15, P_BOLD),
        },
        .stops = {
            {78, 16, 12}, {210, 54, 42}, {244, 148, 36},
            {255, 220, 72}, {255, 250, 232}
        }
    },
    [PAL_TERM_COOL] = {
        .name = "term-cool",
        .is_term_native = 1,
        .stop_count = 5,
        .term_stops = {
            TS_ANSI(4, P_DIM),
            TS_ANSI(4, P_NONE),
            TS_ANSI(6, P_NONE),
            TS_ANSI(14, P_BOLD),
            TS_DEF(P_BOLD),
        },
        .stops = {
            {12, 28, 72}, {38, 108, 208}, {52, 196, 214},
            {122, 240, 248}, {238, 250, 255}
        }
    },
    [PAL_TERM_MONO] = {
        .name = "term-mono",
        .is_term_native = 1,
        .stop_count = 4,
        .term_stops = {
            TS_DEF(P_DIM),
            TS_DEF(P_NONE),
            TS_DEF(P_NONE),
            TS_DEF(P_BOLD),
        },
        .stops = {
            {90, 94, 104}, {158, 162, 172}, {214, 218, 226}, {250, 250, 255}
        }
    },

    /* Explicit truecolor RGB palettes */
    [PAL_NEON] = {
        .name = "neon", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {12, 8, 28}, {112, 34, 224}, {238, 42, 166},
            {28, 220, 245}, {235, 250, 255},
        }
    },
    [PAL_MATRIX] = {
        .name = "matrix", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {0, 10, 4}, {0, 72, 24}, {20, 185, 62},
            {110, 245, 118}, {228, 255, 232},
        }
    },
    [PAL_SUNSET] = {
        .name = "sunset", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {22, 14, 52}, {128, 28, 92}, {226, 74, 58},
            {250, 168, 56}, {255, 242, 198},
        }
    },
    [PAL_OCEAN] = {
        .name = "ocean", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {4, 14, 34}, {8, 58, 118}, {18, 134, 188},
            {56, 214, 214}, {224, 252, 255},
        }
    },
    [PAL_FIRE] = {
        .name = "fire", .is_term_native = 0, .stop_count = 6,
        .stops = {
            {0, 0, 0}, {78, 8, 4}, {186, 28, 10},
            {245, 112, 12}, {255, 214, 52}, {255, 252, 232},
        }
    },
    [PAL_CYBER] = {
        .name = "cyber", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {10, 10, 20}, {42, 48, 168}, {0, 186, 255},
            {255, 44, 138}, {250, 242, 72},
        }
    },
    [PAL_PASTEL] = {
        .name = "pastel", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {34, 32, 48}, {168, 142, 240}, {245, 162, 196},
            {252, 212, 168}, {172, 240, 218},
        }
    },
    [PAL_MONO] = {
        .name = "mono", .is_term_native = 0, .stop_count = 5,
        .stops = {
            {8, 8, 10}, {58, 62, 70}, {132, 138, 148},
            {206, 210, 218}, {252, 252, 255},
        }
    },
};

static inline float clamp01(float t) {
    if (t < 0.0f) return 0.0f;
    if (t > 1.0f) return 1.0f;
    return t;
}

static inline uint8_t clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

RGB rgb_make(uint8_t r, uint8_t g, uint8_t b) {
    RGB c = {r, g, b};
    return c;
}

RGB rgb_lerp(RGB a, RGB b, float t) {
    t = clamp01(t);
    RGB out;
    out.r = clamp_u8((int)lroundf(a.r + (b.r - a.r) * t));
    out.g = clamp_u8((int)lroundf(a.g + (b.g - a.g) * t));
    out.b = clamp_u8((int)lroundf(a.b + (b.b - a.b) * t));
    return out;
}

RGB rgb_scale(RGB c, float factor) {
    if (factor < 0.0f) factor = 0.0f;
    RGB out;
    out.r = clamp_u8((int)lroundf(c.r * factor));
    out.g = clamp_u8((int)lroundf(c.g * factor));
    out.b = clamp_u8((int)lroundf(c.b * factor));
    return out;
}

TermColor tc_default(void) {
    TermColor c = { TC_DEFAULT, 0, 0, 0, 0 };
    return c;
}

TermColor tc_ansi(uint8_t idx) {
    TermColor c = { TC_ANSI, (uint8_t)(idx & 15), 0, 0, 0 };
    return c;
}

TermColor tc_rgb(RGB rgb) {
    TermColor c = { TC_RGB, 0, rgb.r, rgb.g, rgb.b };
    return c;
}

int tc_eq(TermColor a, TermColor b) {
    if (a.kind != b.kind) return 0;
    if (a.kind == TC_DEFAULT) return 1;
    if (a.kind == TC_ANSI) return a.ansi == b.ansi;
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

void palette_set_term_colors(const RGB ansi[16], RGB fg, RGB bg) {
    memcpy(g_osc_ansi, ansi, sizeof(g_osc_ansi));
    g_osc_fg = fg;
    g_osc_bg = bg;
    g_has_osc = 1;
}

int palette_has_osc_colors(void) {
    return g_has_osc;
}

RGB palette_term_bg(void) {
    return g_osc_bg;
}

int palette_parse(const char *name, PaletteId *out) {
    if (!name || !out) return 0;
    for (int i = 0; i < PAL_COUNT; i++) {
        if (strcasecmp(name, PALETTES[i].name) == 0) {
            *out = (PaletteId)i;
            return 1;
        }
    }
    return 0;
}

const char *palette_name(PaletteId id) {
    if (id < 0 || id >= PAL_COUNT) return "term";
    return PALETTES[id].name;
}

int palette_is_term_native(PaletteId id) {
    if (id < 0 || id >= PAL_COUNT) return 1;
    return PALETTES[id].is_term_native;
}

/* Resolve a terminal-native palette stop into its live OSC-queried RGB color */
static RGB osc_resolve_stop(const ThemeStyle *ts) {
    RGB base;
    if (ts->fg.kind == TC_DEFAULT) base = g_osc_fg;
    else                           base = g_osc_ansi[ts->fg.ansi & 15];

    if (ts->attr & P_DIM) {
        return rgb_lerp(g_osc_bg, base, 0.42f);
    }
    return base;
}

static RGB sample_osc_term_rgb(PaletteId id, float t) {
    const PaletteDef *p = &PALETTES[id];
    t = clamp01(t);
    if (p->stop_count <= 1) return osc_resolve_stop(&p->term_stops[0]);

    float scaled = t * (float)(p->stop_count - 1);
    int idx = (int)scaled;
    if (idx >= p->stop_count - 1) return osc_resolve_stop(&p->term_stops[p->stop_count - 1]);
    RGB a = osc_resolve_stop(&p->term_stops[idx]);
    RGB b = osc_resolve_stop(&p->term_stops[idx + 1]);
    return rgb_lerp(a, b, scaled - (float)idx);
}

RGB palette_sample_rgb(PaletteId id, int use_tint, RGB tint_rgb, float t) {
    t = clamp01(t);
    if (use_tint) {
        RGB low = g_has_osc ? rgb_lerp(g_osc_bg, tint_rgb, 0.22f) : rgb_scale(tint_rgb, 0.16f);
        RGB hi = g_has_osc ? g_osc_fg : rgb_make(255, 255, 255);
        if (t < 0.78f) return rgb_lerp(low, tint_rgb, t / 0.78f);
        return rgb_lerp(tint_rgb, hi, (t - 0.78f) / 0.22f * 0.78f);
    }

    if (id < 0 || id >= PAL_COUNT) id = PAL_TERM;
    const PaletteDef *p = &PALETTES[id];
    if (p->is_term_native && g_has_osc) {
        return sample_osc_term_rgb(id, t);
    }
    if (p->stop_count <= 1) return p->stops[0];

    float scaled = t * (float)(p->stop_count - 1);
    int idx = (int)scaled;
    if (idx >= p->stop_count - 1) return p->stops[p->stop_count - 1];
    return rgb_lerp(p->stops[idx], p->stops[idx + 1], scaled - (float)idx);
}

ThemeStyle palette_sample_style(PaletteId id, int use_tint, TermColor tint, float t) {
    t = clamp01(t);
    ThemeStyle st;

    if (use_tint) {
        if (tint.kind == TC_ANSI) {
            if (g_has_osc) {
                RGB base = g_osc_ansi[tint.ansi & 15];
                st.fg = tc_rgb(palette_sample_rgb(id, 1, base, t));
                st.attr = (t > 0.85f) ? P_BOLD : P_NONE;
                return st;
            }
            st.fg = tint;
            if (t < 0.35f)      st.attr = P_DIM;
            else if (t < 0.78f) st.attr = P_NONE;
            else {
                if (tint.ansi < 8) st.fg = tc_ansi((uint8_t)(tint.ansi + 8));
                st.attr = P_BOLD;
            }
            return st;
        }
        if (tint.kind == TC_DEFAULT) {
            if (g_has_osc) {
                st.fg = tc_rgb(rgb_lerp(g_osc_bg, g_osc_fg, 0.28f + 0.72f * t));
                st.attr = (t > 0.85f) ? P_BOLD : P_NONE;
                return st;
            }
            st.fg = tc_default();
            st.attr = (t < 0.35f) ? P_DIM : (t > 0.82f ? P_BOLD : P_NONE);
            return st;
        }
        RGB base = rgb_make(tint.r, tint.g, tint.b);
        st.fg = tc_rgb(palette_sample_rgb(id, 1, base, t));
        st.attr = (t > 0.85f) ? P_BOLD : P_NONE;
        return st;
    }

    if (id < 0 || id >= PAL_COUNT) id = PAL_TERM;
    const PaletteDef *p = &PALETTES[id];

    if (p->is_term_native) {
        if (g_has_osc) {
            st.fg = tc_rgb(sample_osc_term_rgb(id, t));
            st.attr = (t > 0.86f) ? P_BOLD : P_NONE;
            return st;
        }
        int idx = (int)(t * (float)p->stop_count);
        if (idx >= p->stop_count) idx = p->stop_count - 1;
        if (idx < 0) idx = 0;
        return p->term_stops[idx];
    }

    st.fg = tc_rgb(palette_sample_rgb(id, 0, rgb_make(255, 255, 255), t));
    st.attr = (t > 0.85f) ? P_BOLD : P_NONE;
    return st;
}

ThemeStyle palette_accent_style(PaletteId id, int use_tint, TermColor tint) {
    if (use_tint) {
        ThemeStyle st = { tint, P_BOLD };
        return st;
    }
    return palette_sample_style(id, 0, tc_default(), 0.70f);
}

int color_parse_themed(const char *s, TermColor *out_tc, RGB *out_rgb) {
    if (!s || *s == '\0') return 0;

    typedef struct {
        const char *name;
        uint8_t ansi;
        RGB rgb;
    } NamedColor;

    static const NamedColor NAMED[] = {
        { "black",   0, {32, 34, 42}    },
        { "red",     1, {255, 76, 86}   },
        { "green",   2, {64, 232, 118}  },
        { "yellow",  3, {255, 214, 68}  },
        { "blue",    4, {68, 148, 255}  },
        { "magenta", 5, {232, 82, 238}  },
        { "purple",  5, {166, 98, 255}  },
        { "cyan",    6, {46, 232, 240}  },
        { "white",   7, {244, 246, 252} },
        { "orange",  3, {255, 146, 48}  },
        { "pink",   13, {255, 110, 178} },
    };

    if (strcasecmp(s, "default") == 0 || strcasecmp(s, "theme") == 0) {
        if (out_tc) *out_tc = tc_default();
        if (out_rgb) *out_rgb = g_has_osc ? g_osc_fg : rgb_make(220, 224, 236);
        return 1;
    }

    for (size_t i = 0; i < sizeof(NAMED) / sizeof(NAMED[0]); i++) {
        if (strcasecmp(s, NAMED[i].name) == 0) {
            if (out_tc) *out_tc = tc_ansi(NAMED[i].ansi);
            if (out_rgb) *out_rgb = g_has_osc ? g_osc_ansi[NAMED[i].ansi & 15] : NAMED[i].rgb;
            return 1;
        }
    }

    const char *hex = (s[0] == '#') ? s + 1 : s;
    if (strlen(hex) == 6) {
        char *end = NULL;
        unsigned long v = strtoul(hex, &end, 16);
        if (end && *end == '\0') {
            RGB c = rgb_make((uint8_t)((v >> 16) & 0xFF),
                             (uint8_t)((v >> 8) & 0xFF),
                             (uint8_t)(v & 0xFF));
            if (out_tc) *out_tc = tc_rgb(c);
            if (out_rgb) *out_rgb = c;
            return 1;
        }
    }

    char *end = NULL;
    long code = strtol(s, &end, 10);
    if (end && *end == '\0' && ((code >= 40 && code <= 47) || (code >= 100 && code <= 107))) {
        static const RGB ansi_tbl[16] = {
            {32, 34, 42}, {198, 52, 52}, {52, 188, 92}, {214, 178, 54},
            {54, 112, 214}, {188, 62, 194}, {48, 188, 198}, {212, 216, 222},
            {84, 88, 100}, {255, 76, 86}, {64, 232, 118}, {255, 214, 68},
            {68, 148, 255}, {232, 82, 238}, {46, 232, 240}, {244, 246, 252},
        };
        int idx = (code >= 100) ? (int)(code - 100 + 8) : (int)(code - 40);
        if (out_tc) *out_tc = tc_ansi((uint8_t)idx);
        if (out_rgb) *out_rgb = g_has_osc ? g_osc_ansi[idx] : ansi_tbl[idx];
        return 1;
    }

    return 0;
}

int color_parse(const char *s, RGB *out) {
    return color_parse_themed(s, NULL, out);
}

uint8_t rgb_to_ansi256(RGB c) {
    if (abs((int)c.r - (int)c.g) < 10 && abs((int)c.g - (int)c.b) < 10) {
        int avg = ((int)c.r + (int)c.g + (int)c.b) / 3;
        if (avg < 8) return 16;
        if (avg > 248) return 231;
        return (uint8_t)(232 + (avg - 8) * 24 / 240);
    }
    int ri = (c.r * 5 + 127) / 255;
    int gi = (c.g * 5 + 127) / 255;
    int bi = (c.b * 5 + 127) / 255;
    return (uint8_t)(16 + 36 * ri + 6 * gi + bi);
}

uint8_t rgb_to_ansi16(RGB c, int is_bg) {
    int base = is_bg ? 40 : 30;
    int maxv = c.r > c.g ? c.r : c.g;
    if (c.b > maxv) maxv = c.b;
    if (maxv < 36) return (uint8_t)base;

    int bright = (maxv > 170) ? 60 : 0;
    int r = c.r > maxv * 0.55 ? 1 : 0;
    int g = c.g > maxv * 0.55 ? 1 : 0;
    int b = c.b > maxv * 0.55 ? 1 : 0;
    return (uint8_t)(base + bright + (r | (g << 1) | (b << 2)));
}
