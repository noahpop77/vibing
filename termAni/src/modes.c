#include "modes.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const char *const G_FULL  = "\xE2\x96\x88"; /* █ */
static const char *const G_DARK  = "\xE2\x96\x93"; /* ▓ */
static const char *const G_MED   = "\xE2\x96\x92"; /* ▒ */
static const char *const G_LIGHT = "\xE2\x96\x91"; /* ░ */
static const char *const G_DOT   = "\xC2\xB7";     /* · */

static inline float rand01(void) {
    return (float)rand() / (float)RAND_MAX;
}

static inline float rand_range(float a, float b) {
    return a + (b - a) * rand01();
}

static inline int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline ThemeStyle sample_style(const Config *cfg, float t) {
    return palette_sample_style(cfg->palette, 0, tc_default(), t);
}

static inline const char *shade_glyph(float level) {
    if (level >= 0.80f) return G_FULL;
    if (level >= 0.60f) return G_DARK;
    if (level >= 0.40f) return G_MED;
    if (level >= 0.22f) return G_LIGHT;
    if (level >= 0.10f) return G_DOT;
    return NULL;
}

static inline void clear_frame(Canvas *c, const Config *cfg) {
    (void)cfg;
    canvas_clear(c);
}

static inline void put_shaded(Canvas *c, int x, int y, float level, float pal_t, const Config *cfg) {
    const char *g = shade_glyph(level);
    if (!g) return;
    ThemeStyle st = sample_style(cfg, pal_t);
    canvas_put_utf8(c, x, y, g, st.fg, st.attr);
}

/* ============================================================================
 * Braille 2x4 sub-cell transparent canvas + Bayer 4x4 ordered dithering
 * ============================================================================ */

typedef struct {
    int cw, ch;   /* cell dimensions */
    int pw, ph;   /* virtual pixel dimensions (cw*2, ch*4) */
    uint8_t *mask;
    float *tone;
} BrailleBuf;

static const uint8_t BAYER4[4][4] = {
    {  0,  8,  2, 10 },
    { 12,  4, 14,  6 },
    {  3, 11,  1,  9 },
    { 15,  7, 13,  5 },
};

static int braille_ensure(BrailleBuf *b, int cw, int ch) {
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    if (b->mask && b->cw == cw && b->ch == ch) return 1;
    size_t n = (size_t)cw * (size_t)ch;
    uint8_t *nm = (uint8_t *)calloc(n, 1);
    float *nt = (float *)calloc(n, sizeof(float));
    if (!nm || !nt) { free(nm); free(nt); return 0; }
    free(b->mask);
    free(b->tone);
    b->mask = nm;
    b->tone = nt;
    b->cw = cw;
    b->ch = ch;
    b->pw = cw * 2;
    b->ph = ch * 4;
    return 1;
}

static void braille_clear(BrailleBuf *b) {
    if (!b->mask) return;
    size_t n = (size_t)b->cw * (size_t)b->ch;
    memset(b->mask, 0, n);
    memset(b->tone, 0, n * sizeof(float));
}

static void braille_free(BrailleBuf *b) {
    free(b->mask);
    free(b->tone);
    memset(b, 0, sizeof(*b));
}

static inline void braille_set(BrailleBuf *b, int px, int py, float t) {
    if (px < 0 || py < 0 || px >= b->pw || py >= b->ph) return;
    static const uint8_t BIT[4][2] = {
        { 0x01, 0x08 },
        { 0x02, 0x10 },
        { 0x04, 0x20 },
        { 0x40, 0x80 },
    };
    int cx = px >> 1;
    int cy = py >> 2;
    size_t idx = (size_t)cy * (size_t)b->cw + (size_t)cx;
    b->mask[idx] |= BIT[py & 3][px & 1];
    if (t > b->tone[idx]) b->tone[idx] = t;
}

static inline void braille_dither_set(BrailleBuf *b, int px, int py, float density, float tone) {
    if (density <= 0.02f) return;
    float thresh = ((float)BAYER4[py & 3][px & 3] + 0.5f) / 16.0f;
    if (density > thresh) {
        braille_set(b, px, py, tone);
    }
}

static void braille_line(BrailleBuf *b, int x0, int y0, int x1, int y1, float t0, float t1) {
    int dx = abs(x1 - x0);
    int dy = abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    int steps = dx > dy ? dx : dy;
    if (steps == 0) {
        braille_set(b, x0, y0, t1);
        return;
    }
    int step = 0;
    for (;;) {
        float frac = (float)step / (float)steps;
        braille_set(b, x0, y0, t0 + (t1 - t0) * frac);
        if (x0 == x1 && y0 == y1) break;
        int e2 = err * 2;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 <  dx) { err += dx; y0 += sy; }
        step++;
    }
}

static void braille_blit(const BrailleBuf *b, Canvas *c, int view_h, const Config *cfg) {
    int max_y = view_h < b->ch ? view_h : b->ch;
    int max_x = c->width < b->cw ? c->width : b->cw;
    for (int y = 0; y < max_y; y++) {
        size_t row = (size_t)y * (size_t)b->cw;
        for (int x = 0; x < max_x; x++) {
            uint8_t m = b->mask[row + (size_t)x];
            if (!m) continue;
            char utf8[4];
            utf8[0] = (char)0xE2;
            utf8[1] = (char)(0xA0 | ((m >> 6) & 0x03));
            utf8[2] = (char)(0x80 | (m & 0x3F));
            utf8[3] = '\0';
            float t = clamp_f(b->tone[row + (size_t)x], 0.0f, 1.0f);
            ThemeStyle st = sample_style(cfg, t);
            uint8_t attr = (t > 0.78f) ? CELL_ATTR_BOLD : (t < 0.25f ? CELL_ATTR_DIM : st.attr);
            canvas_put_utf8(c, x, y, utf8, st.fg, attr);
        }
    }
}

/* ============================================================================
 * 1. SNAKE - Smooth wrapping gradient ribbon snake
 * ============================================================================ */

typedef struct {
    float head;
    float *trail;
    int w;
    int h;
} SnakeState;

static void *snake_create(int w, int h, const Config *cfg) {
    (void)cfg;
    SnakeState *s = (SnakeState *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->w = w; s->h = h;
    s->trail = (float *)calloc((size_t)w * (size_t)h, sizeof(float));
    if (!s->trail) { free(s); return NULL; }
    return s;
}

static void snake_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    SnakeState *s = (SnakeState *)ptr;
    float *nt = (float *)calloc((size_t)w * (size_t)h, sizeof(float));
    if (!nt) return;
    int cw = s->w < w ? s->w : w;
    int ch = s->h < h ? s->h : h;
    for (int y = 0; y < ch; y++) {
        memcpy(nt + (size_t)y * (size_t)w, s->trail + (size_t)y * (size_t)s->w, (size_t)cw * sizeof(float));
    }
    free(s->trail);
    s->trail = nt;
    s->w = w; s->h = h;
    int total = w * h;
    if (total > 0) s->head = fmodf(s->head, (float)total);
}

static void snake_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    SnakeState *s = (SnakeState *)ptr;
    s->head = 0.0f;
    memset(s->trail, 0, (size_t)s->w * (size_t)s->h * sizeof(float));
}

static void snake_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    SnakeState *s = (SnakeState *)ptr;
    if (x >= 0 && x < s->w && y >= 0 && y < s->h) {
        s->head = (float)(y * s->w + x);
    }
}

static void snake_update(void *ptr, double dt, const Config *cfg) {
    SnakeState *s = (SnakeState *)ptr;
    int total = s->w * s->h;
    if (total < 1) return;

    float decay = (float)(dt * (0.9 + cfg->speed * 0.5));
    for (int i = 0; i < total; i++) {
        if (s->trail[i] > 0.0f) {
            s->trail[i] -= decay;
            if (s->trail[i] < 0.0f) s->trail[i] = 0.0f;
        }
    }

    float prev_head = s->head;
    s->head += (float)(dt * 38.0 * cfg->speed);
    while (s->head >= (float)total) s->head -= (float)total;

    int len = clamp_i(cfg->size, 4, total);
    int tail_idx = ((int)prev_head - len) % total;
    if (tail_idx < 0) tail_idx += total;
    if (rand01() < (float)(dt * 12.0)) {
        s->trail[tail_idx] = 0.85f;
    }
}

static void snake_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const SnakeState *s = (const SnakeState *)ptr;
    clear_frame(c, cfg);

    int total = s->w * s->h;
    if (total < 1) return;

    for (int y = 0; y < view_h && y < s->h; y++) {
        for (int x = 0; x < s->w; x++) {
            float v = s->trail[(size_t)y * (size_t)s->w + (size_t)x];
            if (v > 0.08f) {
                ThemeStyle st = sample_style(cfg, v * 0.5f);
                canvas_put_utf8(c, x, y, G_DOT, st.fg, CELL_ATTR_DIM);
            }
        }
    }

    int len = clamp_i(cfg->size, 3, total);
    int head_idx = (int)s->head % total;
    for (int i = len - 1; i >= 0; i--) {
        int idx = head_idx - i;
        while (idx < 0) idx += total;
        int x = idx % s->w;
        int y = idx / s->w;
        if (y >= view_h) continue;

        float t = 1.0f - (float)i / (float)len;
        if (i == 0) {
            ThemeStyle head = sample_style(cfg, 1.0f);
            canvas_put_utf8(c, x, y, G_FULL, head.fg, CELL_ATTR_BOLD);
        } else {
            put_shaded(c, x, y, 0.20f + 0.80f * t, 0.15f + 0.80f * t, cfg);
        }
    }
}

static void snake_free(void *ptr) {
    SnakeState *s = (SnakeState *)ptr;
    free(s->trail);
    free(s);
}

/* ============================================================================
 * 2. RANDOM - Fading mosaic blocks
 * ============================================================================ */

typedef struct {
    float *life;
    float *hue;
    float spawn_acc;
    int w;
    int h;
} RandomState;

static void *random_create(int w, int h, const Config *cfg) {
    (void)cfg;
    RandomState *r = (RandomState *)calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->w = w; r->h = h;
    size_t n = (size_t)w * (size_t)h;
    r->life = (float *)calloc(n, sizeof(float));
    r->hue = (float *)calloc(n, sizeof(float));
    if (!r->life || !r->hue) { free(r->life); free(r->hue); free(r); return NULL; }
    return r;
}

static void random_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    RandomState *r = (RandomState *)ptr;
    size_t n = (size_t)w * (size_t)h;
    float *nl = (float *)calloc(n, sizeof(float));
    float *nh = (float *)calloc(n, sizeof(float));
    if (!nl || !nh) { free(nl); free(nh); return; }
    int cw = r->w < w ? r->w : w;
    int ch = r->h < h ? r->h : h;
    for (int y = 0; y < ch; y++) {
        memcpy(nl + (size_t)y * (size_t)w, r->life + (size_t)y * (size_t)r->w, (size_t)cw * sizeof(float));
        memcpy(nh + (size_t)y * (size_t)w, r->hue  + (size_t)y * (size_t)r->w, (size_t)cw * sizeof(float));
    }
    free(r->life); free(r->hue);
    r->life = nl; r->hue = nh;
    r->w = w; r->h = h;
}

static void random_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    RandomState *r = (RandomState *)ptr;
    memset(r->life, 0, (size_t)r->w * (size_t)r->h * sizeof(float));
}

static void random_stamp(RandomState *r, int x0, int y0, int bw) {
    int bh = bw > 2 ? bw / 2 : 1;
    float hv = rand_range(0.20f, 0.98f);
    for (int dy = 0; dy < bh && y0 + dy < r->h; dy++) {
        for (int dx = 0; dx < bw && x0 + dx < r->w; dx++) {
            if (x0 + dx < 0 || y0 + dy < 0) continue;
            size_t idx = (size_t)(y0 + dy) * (size_t)r->w + (size_t)(x0 + dx);
            r->life[idx] = 1.0f;
            r->hue[idx] = hv;
        }
    }
}

static void random_spawn_burst(RandomState *r, int count, int bw) {
    int bh = bw > 2 ? bw / 2 : 1;
    for (int k = 0; k < count; k++) {
        int max_x = r->w - bw; if (max_x < 0) max_x = 0;
        int max_y = r->h - bh; if (max_y < 0) max_y = 0;
        int x0 = (max_x > 0) ? (rand() % (max_x + 1)) : 0;
        int y0 = (max_y > 0) ? (rand() % (max_y + 1)) : 0;
        random_stamp(r, x0, y0, bw);
    }
}

static void random_randomize(void *ptr, const Config *cfg) {
    random_spawn_burst((RandomState *)ptr, 24, clamp_i(cfg->size, 1, 20));
}

static void random_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag;
    if (release) return;
    RandomState *r = (RandomState *)ptr;
    int bw = clamp_i(cfg->size, 1, 20);
    random_stamp(r, x - bw / 2, y, bw);
}

static void random_update(void *ptr, double dt, const Config *cfg) {
    RandomState *r = (RandomState *)ptr;
    size_t n = (size_t)r->w * (size_t)r->h;
    float decay = (float)(dt * (0.28 + cfg->speed * 0.14));
    for (size_t i = 0; i < n; i++) {
        if (r->life[i] > 0.0f) {
            r->life[i] -= decay;
            if (r->life[i] < 0.0f) r->life[i] = 0.0f;
        }
    }

    r->spawn_acc += (float)(dt * 28.0 * cfg->speed);
    int spawns = (int)r->spawn_acc;
    r->spawn_acc -= (float)spawns;
    if (spawns > 0) {
        random_spawn_burst(r, spawns, clamp_i(cfg->size, 1, 20));
    }
}

static void random_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const RandomState *r = (const RandomState *)ptr;
    clear_frame(c, cfg);

    for (int y = 0; y < view_h && y < r->h; y++) {
        size_t row = (size_t)y * (size_t)r->w;
        for (int x = 0; x < r->w; x++) {
            float l = r->life[row + (size_t)x];
            if (l <= 0.08f) continue;
            float t = r->hue[row + (size_t)x] * (0.35f + 0.65f * l);
            put_shaded(c, x, y, l, t, cfg);
        }
    }
}

static void random_free(void *ptr) {
    RandomState *r = (RandomState *)ptr;
    free(r->life); free(r->hue); free(r);
}

/* ============================================================================
 * 3. RAIN - Multi-layered Matrix digital rain
 * ============================================================================ */

static const char RAIN_GLYPHS[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz@#$%&*+=-:/\\|<>~";
#define RAIN_GLYPH_COUNT ((int)(sizeof(RAIN_GLYPHS) - 1))

typedef struct {
    float head;
    float speed;
    int len;
    int layer;
} RainCol;

typedef struct {
    RainCol *cols;
    char *grid;
    int w;
    int h;
    float flicker_acc;
} RainState;

static void rain_reset_col(RainCol *col, int h, int start_random, int density) {
    col->layer = rand() % 3;
    float layer_spd = (col->layer == 0) ? 0.55f : (col->layer == 1 ? 0.9f : 1.45f);
    col->speed = rand_range(7.0f, 15.0f) * layer_spd;
    int base_len = 5 + density * 2;
    col->len = base_len + rand() % (h / 2 + 6);
    col->head = start_random ? rand_range(-(float)h, (float)h)
                             : rand_range(-(float)(col->len + 4), -1.0f);
}

static void *rain_create(int w, int h, const Config *cfg) {
    RainState *r = (RainState *)calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->w = w; r->h = h;
    r->cols = (RainCol *)calloc((size_t)w, sizeof(RainCol));
    r->grid = (char *)malloc((size_t)w * (size_t)h);
    if (!r->cols || !r->grid) { free(r->cols); free(r->grid); free(r); return NULL; }

    int density = clamp_i(cfg->size, 1, 15);
    for (int x = 0; x < w; x++) rain_reset_col(&r->cols[x], h, 1, density);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) r->grid[i] = RAIN_GLYPHS[rand() % RAIN_GLYPH_COUNT];
    return r;
}

static void rain_resize(void *ptr, int w, int h, const Config *cfg) {
    RainState *r = (RainState *)ptr;
    RainCol *nc = (RainCol *)calloc((size_t)w, sizeof(RainCol));
    char *ng = (char *)malloc((size_t)w * (size_t)h);
    if (!nc || !ng) { free(nc); free(ng); return; }

    int density = clamp_i(cfg->size, 1, 15);
    for (int x = 0; x < w; x++) {
        if (x < r->w) nc[x] = r->cols[x];
        else rain_reset_col(&nc[x], h, 1, density);
    }
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        ng[i] = RAIN_GLYPHS[rand() % RAIN_GLYPH_COUNT];
    }
    int cw = r->w < w ? r->w : w;
    int ch = r->h < h ? r->h : h;
    for (int y = 0; y < ch; y++) {
        memcpy(ng + (size_t)y * (size_t)w, r->grid + (size_t)y * (size_t)r->w, (size_t)cw);
    }

    free(r->cols); free(r->grid);
    r->cols = nc; r->grid = ng;
    r->w = w; r->h = h;
}

static void rain_clear(void *ptr, const Config *cfg) {
    RainState *r = (RainState *)ptr;
    int density = clamp_i(cfg->size, 1, 15);
    for (int x = 0; x < r->w; x++) rain_reset_col(&r->cols[x], r->h, 0, density);
}

static void rain_randomize(void *ptr, const Config *cfg) {
    RainState *r = (RainState *)ptr;
    int density = clamp_i(cfg->size, 1, 15);
    for (int x = 0; x < r->w; x++) rain_reset_col(&r->cols[x], r->h, 1, density);
}

static void rain_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    RainState *r = (RainState *)ptr;
    for (int dx = -2; dx <= 2; dx++) {
        int cx = x + dx;
        if (cx >= 0 && cx < r->w) {
            r->cols[cx].head = (float)y;
            r->cols[cx].layer = 2;
        }
    }
}

static void rain_update(void *ptr, double dt, const Config *cfg) {
    RainState *r = (RainState *)ptr;
    int density = clamp_i(cfg->size, 1, 15);

    for (int x = 0; x < r->w; x++) {
        RainCol *col = &r->cols[x];
        col->head += (float)(col->speed * dt * cfg->speed);
        if (col->head - (float)col->len > (float)r->h) {
            rain_reset_col(col, r->h, 0, density);
        }
    }

    r->flicker_acc += (float)(dt * 60.0);
    if (r->flicker_acc >= 1.0f) {
        int flips = (r->w * r->h) / 40 + 4;
        for (int i = 0; i < flips; i++) {
            int idx = rand() % (r->w * r->h);
            r->grid[idx] = RAIN_GLYPHS[rand() % RAIN_GLYPH_COUNT];
        }
        r->flicker_acc = 0.0f;
    }
}

static void rain_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const RainState *r = (const RainState *)ptr;
    clear_frame(c, cfg);

    int max_y = view_h < r->h ? view_h : r->h;
    for (int x = 0; x < r->w; x++) {
        const RainCol *col = &r->cols[x];
        int head_y = (int)col->head;
        float layer_gain = (col->layer == 0) ? 0.45f : (col->layer == 1 ? 0.75f : 1.0f);

        for (int i = 0; i < col->len; i++) {
            int y = head_y - i;
            if (y < 0 || y >= max_y) continue;
            char ch = r->grid[(size_t)y * (size_t)r->w + (size_t)x];
            if (i == 0) {
                ThemeStyle st = sample_style(cfg, 1.0f);
                canvas_put_ascii(c, x, y, ch, st.fg, CELL_ATTR_BOLD);
            } else {
                float fade = 1.0f - (float)i / (float)col->len;
                fade = fade * fade * layer_gain;
                ThemeStyle st = sample_style(cfg, clamp_f(0.15f + 0.80f * fade, 0.0f, 1.0f));
                uint8_t attr = st.attr;
                if (fade < 0.35f) attr = CELL_ATTR_DIM;
                else if (col->layer == 2 && fade > 0.65f) attr = CELL_ATTR_BOLD;
                canvas_put_ascii(c, x, y, ch, st.fg, attr);
            }
        }
    }
}

static void rain_free(void *ptr) {
    RainState *r = (RainState *)ptr;
    free(r->cols); free(r->grid); free(r);
}

/* ============================================================================
 * 4. BOUNCE - Bouncing block with comet trail and impact sparks
 * ============================================================================ */

#define BOUNCE_MAX_TRAIL 64
#define BOUNCE_MAX_SPARKS 96

typedef struct {
    float x, y, vx, vy, life, hue;
} BounceSpark;

typedef struct {
    float x, y, hue;
} TrailNode;

typedef struct {
    float x, y, vx, vy, hue;
    int hit_count;
    TrailNode trail[BOUNCE_MAX_TRAIL];
    int trail_head, trail_len;
    BounceSpark sparks[BOUNCE_MAX_SPARKS];
    int w, h;
} BounceState;

static void bounce_spawn_sparks(BounceState *b, float x, float y, float nx, float ny) {
    for (int k = 0; k < 14; k++) {
        for (int i = 0; i < BOUNCE_MAX_SPARKS; i++) {
            if (b->sparks[i].life <= 0.0f) {
                float angle = atan2f(ny, nx) + rand_range(-1.1f, 1.1f);
                float spd = rand_range(8.0f, 30.0f);
                b->sparks[i].x = x; b->sparks[i].y = y;
                b->sparks[i].vx = cosf(angle) * spd;
                b->sparks[i].vy = sinf(angle) * spd * 0.6f;
                b->sparks[i].life = rand_range(0.35f, 0.85f);
                b->sparks[i].hue = b->hue;
                break;
            }
        }
    }
}

static void *bounce_create(int w, int h, const Config *cfg) {
    (void)cfg;
    BounceState *b = (BounceState *)calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->w = w; b->h = h;
    b->x = (float)w * 0.25f; b->y = (float)h * 0.35f;
    b->vx = 28.0f; b->vy = 14.0f; b->hue = 0.55f;
    return b;
}

static void bounce_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    BounceState *b = (BounceState *)ptr;
    b->w = w; b->h = h;
    b->x = clamp_f(b->x, 0.0f, (float)(w > 1 ? w - 1 : 0));
    b->y = clamp_f(b->y, 0.0f, (float)(h > 1 ? h - 1 : 0));
}

static void bounce_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    BounceState *b = (BounceState *)ptr;
    b->trail_len = 0;
    memset(b->sparks, 0, sizeof(b->sparks));
}

static void bounce_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    BounceState *b = (BounceState *)ptr;
    float ang = rand_range(0.35f, 1.2f) + (float)(rand() % 4) * (float)(M_PI * 0.5);
    b->vx = cosf(ang) * 32.0f;
    b->vy = sinf(ang) * 16.0f;
    b->hue = rand_range(0.25f, 0.95f);
}

static void bounce_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    BounceState *b = (BounceState *)ptr;
    float dx = (float)x - b->x;
    float dy = (float)y - b->y;
    float d = sqrtf(dx * dx + dy * dy);
    if (d > 0.5f) {
        b->vx = (dx / d) * 34.0f;
        b->vy = (dy / d) * 18.0f;
    }
    bounce_spawn_sparks(b, (float)x, (float)y, -dx, -dy);
}

static void bounce_update(void *ptr, double dt, const Config *cfg) {
    BounceState *b = (BounceState *)ptr;
    int bw = clamp_i(cfg->size, 1, b->w);
    int bh = clamp_i((bw + 2) / 3, 1, b->h);
    float max_x = (float)(b->w - bw); if (max_x < 0.0f) max_x = 0.0f;
    float max_y = (float)(b->h - bh); if (max_y < 0.0f) max_y = 0.0f;

    b->x += (float)(b->vx * dt * cfg->speed);
    b->y += (float)(b->vy * dt * cfg->speed);

    int bounced = 0;
    float nx = 0.0f, ny = 0.0f;
    if (b->x <= 0.0f)  { b->x = 0.0f;  b->vx = fabsf(b->vx);  nx = 1.0f;  bounced = 1; }
    if (b->x >= max_x) { b->x = max_x; b->vx = -fabsf(b->vx); nx = -1.0f; bounced = 1; }
    if (b->y <= 0.0f)  { b->y = 0.0f;  b->vy = fabsf(b->vy);  ny = 1.0f;  bounced = 1; }
    if (b->y >= max_y) { b->y = max_y; b->vy = -fabsf(b->vy); ny = -1.0f; bounced = 1; }

    if (bounced) {
        b->hit_count++;
        b->hue = fmodf(b->hue + 0.19f, 0.72f) + 0.25f;
        bounce_spawn_sparks(b, b->x + (float)bw * 0.5f, b->y + (float)bh * 0.5f, nx, ny);
    }

    b->trail[b->trail_head].x = b->x;
    b->trail[b->trail_head].y = b->y;
    b->trail[b->trail_head].hue = b->hue;
    b->trail_head = (b->trail_head + 1) % BOUNCE_MAX_TRAIL;
    if (b->trail_len < BOUNCE_MAX_TRAIL) b->trail_len++;

    for (int i = 0; i < BOUNCE_MAX_SPARKS; i++) {
        BounceSpark *sp = &b->sparks[i];
        if (sp->life <= 0.0f) continue;
        sp->x += (float)(sp->vx * dt);
        sp->y += (float)(sp->vy * dt);
        sp->vy += (float)(22.0 * dt);
        sp->life -= (float)(dt * 1.4);
    }
}

static void bounce_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const BounceState *b = (const BounceState *)ptr;
    clear_frame(c, cfg);

    int bw = clamp_i(cfg->size, 1, b->w);
    int bh = clamp_i((bw + 2) / 3, 1, b->h);

    for (int i = 0; i < b->trail_len; i++) {
        int idx = (b->trail_head - b->trail_len + i + BOUNCE_MAX_TRAIL) % BOUNCE_MAX_TRAIL;
        float t = (float)(i + 1) / (float)(b->trail_len + 1);
        float level = t * t * 0.75f;
        int tx = (int)lroundf(b->trail[idx].x);
        int ty = (int)lroundf(b->trail[idx].y);
        for (int dy = 0; dy < bh; dy++) {
            if (ty + dy >= view_h) continue;
            for (int dx = 0; dx < bw; dx++) {
                put_shaded(c, tx + dx, ty + dy, level, b->trail[idx].hue * (0.4f + 0.6f * t), cfg);
            }
        }
    }

    for (int i = 0; i < BOUNCE_MAX_SPARKS; i++) {
        const BounceSpark *sp = &b->sparks[i];
        if (sp->life <= 0.0f) continue;
        int sx = (int)lroundf(sp->x);
        int sy = (int)lroundf(sp->y);
        if (sy < 0 || sy >= view_h) continue;
        ThemeStyle st = sample_style(cfg, clamp_f(0.45f + sp->life * 0.55f, 0.0f, 1.0f));
        const char *g = (sp->life > 0.45f) ? "*" : G_DOT;
        canvas_put_utf8(c, sx, sy, g, st.fg, sp->life > 0.4f ? CELL_ATTR_BOLD : CELL_ATTR_DIM);
    }

    int bx = (int)lroundf(b->x);
    int by = (int)lroundf(b->y);
    ThemeStyle body = sample_style(cfg, b->hue);
    ThemeStyle hi = sample_style(cfg, 0.96f);
    for (int dy = 0; dy < bh; dy++) {
        if (by + dy >= view_h) continue;
        for (int dx = 0; dx < bw; dx++) {
            int edge = (dx == 0 || dx == bw - 1 || dy == 0 || dy == bh - 1);
            canvas_put_utf8(c, bx + dx, by + dy, edge ? G_FULL : G_DARK,
                            edge ? hi.fg : body.fg, edge ? CELL_ATTR_BOLD : body.attr);
        }
    }
}

static void bounce_free(void *ptr) { free(ptr); }

/* ============================================================================
 * 5. TRAIL - Autonomous Tron light-cycles with fading trails
 * ============================================================================ */

#define TRAIL_MAX_WALKERS 16

typedef struct {
    int x, y, dx, dy, steps_left;
    float hue;
} Walker;

typedef struct {
    float *life;
    float *hue;
    Walker walkers[TRAIL_MAX_WALKERS];
    float step_acc;
    int w, h;
} TrailState;

static void walker_init(Walker *wk, int w, int h, int idx, int total) {
    wk->x = rand() % (w > 0 ? w : 1);
    wk->y = rand() % (h > 0 ? h : 1);
    int dir = rand() % 4;
    wk->dx = (dir == 0) ? 1 : (dir == 1 ? -1 : 0);
    wk->dy = (dir == 2) ? 1 : (dir == 3 ? -1 : 0);
    wk->steps_left = 8 + rand() % 24;
    wk->hue = 0.25f + 0.65f * ((float)idx / (float)(total > 0 ? total : 1));
}

static void *trail_create(int w, int h, const Config *cfg) {
    (void)cfg;
    TrailState *t = (TrailState *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    t->w = w; t->h = h;
    size_t n = (size_t)w * (size_t)h;
    t->life = (float *)calloc(n, sizeof(float));
    t->hue = (float *)calloc(n, sizeof(float));
    if (!t->life || !t->hue) { free(t->life); free(t->hue); free(t); return NULL; }
    for (int i = 0; i < TRAIL_MAX_WALKERS; i++) walker_init(&t->walkers[i], w, h, i, TRAIL_MAX_WALKERS);
    return t;
}

static void trail_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    TrailState *t = (TrailState *)ptr;
    size_t n = (size_t)w * (size_t)h;
    float *nl = (float *)calloc(n, sizeof(float));
    float *nh = (float *)calloc(n, sizeof(float));
    if (!nl || !nh) { free(nl); free(nh); return; }
    int cw = t->w < w ? t->w : w;
    int ch = t->h < h ? t->h : h;
    for (int y = 0; y < ch; y++) {
        memcpy(nl + (size_t)y * (size_t)w, t->life + (size_t)y * (size_t)t->w, (size_t)cw * sizeof(float));
        memcpy(nh + (size_t)y * (size_t)w, t->hue  + (size_t)y * (size_t)t->w, (size_t)cw * sizeof(float));
    }
    free(t->life); free(t->hue);
    t->life = nl; t->hue = nh;
    t->w = w; t->h = h;
    for (int i = 0; i < TRAIL_MAX_WALKERS; i++) {
        t->walkers[i].x %= w;
        t->walkers[i].y %= h;
    }
}

static void trail_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    TrailState *t = (TrailState *)ptr;
    memset(t->life, 0, (size_t)t->w * (size_t)t->h * sizeof(float));
}

static void trail_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    TrailState *t = (TrailState *)ptr;
    for (int i = 0; i < TRAIL_MAX_WALKERS; i++) walker_init(&t->walkers[i], t->w, t->h, i, TRAIL_MAX_WALKERS);
}

static void trail_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    TrailState *t = (TrailState *)ptr;
    if (x >= 0 && x < t->w && y >= 0 && y < t->h) {
        t->walkers[0].x = x;
        t->walkers[0].y = y;
        size_t idx = (size_t)y * (size_t)t->w + (size_t)x;
        t->life[idx] = 1.0f;
        t->hue[idx] = t->walkers[0].hue;
    }
}

static void trail_update(void *ptr, double dt, const Config *cfg) {
    TrailState *t = (TrailState *)ptr;
    size_t n = (size_t)t->w * (size_t)t->h;
    float decay = (float)(dt * 0.22);
    for (size_t i = 0; i < n; i++) {
        if (t->life[i] > 0.0f) {
            t->life[i] -= decay;
            if (t->life[i] < 0.0f) t->life[i] = 0.0f;
        }
    }

    int count = clamp_i(cfg->size, 1, TRAIL_MAX_WALKERS);
    t->step_acc += (float)(dt * 32.0 * cfg->speed);
    while (t->step_acc >= 1.0f) {
        t->step_acc -= 1.0f;
        for (int i = 0; i < count; i++) {
            Walker *wk = &t->walkers[i];
            if (--wk->steps_left <= 0) {
                if (wk->dx != 0) { wk->dx = 0; wk->dy = (rand() & 1) ? 1 : -1; }
                else             { wk->dy = 0; wk->dx = (rand() & 1) ? 1 : -1; }
                wk->steps_left = 6 + rand() % 22;
            }
            wk->x = (wk->x + wk->dx + t->w) % t->w;
            wk->y = (wk->y + wk->dy + t->h) % t->h;
            size_t idx = (size_t)wk->y * (size_t)t->w + (size_t)wk->x;
            t->life[idx] = 1.0f;
            t->hue[idx] = wk->hue;
        }
    }
}

static void trail_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const TrailState *t = (const TrailState *)ptr;
    clear_frame(c, cfg);

    int max_y = view_h < t->h ? view_h : t->h;
    for (int y = 0; y < max_y; y++) {
        size_t row = (size_t)y * (size_t)t->w;
        for (int x = 0; x < t->w; x++) {
            float l = t->life[row + (size_t)x];
            if (l <= 0.08f) continue;
            put_shaded(c, x, y, l, t->hue[row + (size_t)x] * (0.4f + 0.6f * l), cfg);
        }
    }

    int count = clamp_i(cfg->size, 1, TRAIL_MAX_WALKERS);
    ThemeStyle head = sample_style(cfg, 1.0f);
    for (int i = 0; i < count; i++) {
        const Walker *wk = &t->walkers[i];
        if (wk->y >= 0 && wk->y < max_y) {
            canvas_put_utf8(c, wk->x, wk->y, G_FULL, head.fg, CELL_ATTR_BOLD);
        }
    }
}

static void trail_free(void *ptr) {
    TrailState *t = (TrailState *)ptr;
    free(t->life); free(t->hue); free(t);
}

/* ============================================================================
 * 6. PLASMA - 2x4 Bayer-dithered Braille plasma
 * ============================================================================ */

typedef struct {
    float t;
    float phase;
    float mx, my, m_strength;
    BrailleBuf buf;
} PlasmaState;

static void *plasma_create(int w, int h, const Config *cfg) {
    (void)cfg;
    PlasmaState *p = (PlasmaState *)calloc(1, sizeof(*p));
    if (p) braille_ensure(&p->buf, w, h);
    return p;
}

static void plasma_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    braille_ensure(&((PlasmaState *)ptr)->buf, w, h);
}

static void plasma_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    PlasmaState *p = (PlasmaState *)ptr;
    p->phase += rand_range(1.2f, 4.7f);
}

static void plasma_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    PlasmaState *p = (PlasmaState *)ptr;
    p->mx = (float)(x * 2);
    p->my = (float)(y * 4);
    p->m_strength = 1.0f;
}

static void plasma_update(void *ptr, double dt, const Config *cfg) {
    PlasmaState *p = (PlasmaState *)ptr;
    p->t += (float)(dt * 1.55 * cfg->speed);
    if (p->m_strength > 0.0f) {
        p->m_strength -= (float)(dt * 0.7);
        if (p->m_strength < 0.0f) p->m_strength = 0.0f;
    }
}

static inline float plasma_sample(float x, float y, float t, float freq, float phase,
                                  float mx, float my, float ms) {
    float fx = x * freq;
    float fy = y * freq;
    float v = sinf(fx * 0.055f + t);
    v += sinf((fy * 0.065f - t * 0.85f) + phase);
    v += sinf(fx * 0.042f + fy * 0.046f + t * 0.6f);
    float cx = fx * 0.045f - 3.0f * sinf(t * 0.35f);
    float cy = fy * 0.045f - 2.2f * cosf(t * 0.28f);
    v += sinf(sqrtf(cx * cx + cy * cy + 0.5f) * 1.8f - t * 1.3f);
    if (ms > 0.01f) {
        float dx = x - mx, dy = y - my;
        float dist = sqrtf(dx * dx + dy * dy);
        v += ms * 2.2f * sinf(dist * 0.18f - t * 5.0f) / (1.0f + dist * 0.03f);
    }
    return 0.5f + 0.5f * sinf(v * 0.82f);
}

static void plasma_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    PlasmaState *p = (PlasmaState *)ptr;
    float freq = 0.45f + (float)clamp_i(cfg->size, 1, 20) * 0.14f;
    float aspect_y = (c->cell_aspect > 0.1f) ? (0.5f / c->cell_aspect) : 1.0f;

    canvas_clear(c);
    if (!braille_ensure(&p->buf, c->width, view_h)) return;
    braille_clear(&p->buf);

    float ox = (float)p->buf.pw * 0.5f;
    float oy = (float)p->buf.ph * 0.5f;
    float rmx = p->mx - ox;
    float rmy = (p->my - oy) * aspect_y;
    for (int py = 0; py < p->buf.ph; py++) {
        float ry = ((float)py - oy) * aspect_y;
        for (int px = 0; px < p->buf.pw; px++) {
            float rx = (float)px - ox;
            float v = plasma_sample(rx, ry, p->t, freq, p->phase, rmx, rmy, p->m_strength);
            float density = clamp_f((v - 0.22f) / 0.78f, 0.0f, 1.0f);
            braille_dither_set(&p->buf, px, py, density, v);
        }
    }
    braille_blit(&p->buf, c, view_h, cfg);
}

static void plasma_free(void *ptr) {
    PlasmaState *p = (PlasmaState *)ptr;
    braille_free(&p->buf);
    free(p);
}

/* ============================================================================
 * 7. FIRE - 2x4 Braille-dithered rising fire with floating spark embers
 * ============================================================================ */

#define FIRE_MAX_EMBERS 64

typedef struct {
    float x, y, vx, vy, life;
} FireEmber;

typedef struct {
    int w;
    int ph; /* heat grid height = h * 2 */
    float *heat;
    float acc;
    FireEmber embers[FIRE_MAX_EMBERS];
    BrailleBuf buf;
} FireState;

static void *fire_create(int w, int h, const Config *cfg) {
    (void)cfg;
    FireState *f = (FireState *)calloc(1, sizeof(*f));
    if (!f) return NULL;
    f->w = w; f->ph = h * 2;
    f->heat = (float *)calloc((size_t)w * (size_t)f->ph, sizeof(float));
    if (!f->heat) { free(f); return NULL; }
    braille_ensure(&f->buf, w, h);
    return f;
}

static void fire_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    FireState *f = (FireState *)ptr;
    int ph = h * 2;
    float *nh = (float *)calloc((size_t)w * (size_t)ph, sizeof(float));
    if (!nh) return;
    /* Preserve flames anchored to the bottom row */
    int cw = f->w < w ? f->w : w;
    int cph = f->ph < ph ? f->ph : ph;
    for (int k = 0; k < cph; k++) {
        int dst_y = ph - 1 - k;
        int src_y = f->ph - 1 - k;
        memcpy(nh + (size_t)dst_y * (size_t)w, f->heat + (size_t)src_y * (size_t)f->w, (size_t)cw * sizeof(float));
    }
    free(f->heat);
    f->heat = nh;
    f->w = w; f->ph = ph;
    braille_ensure(&f->buf, w, h);
}

static void fire_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    FireState *f = (FireState *)ptr;
    memset(f->heat, 0, (size_t)f->w * (size_t)f->ph * sizeof(float));
    memset(f->embers, 0, sizeof(f->embers));
}

static void fire_spawn_ember(FireState *f, float x, float y) {
    for (int i = 0; i < FIRE_MAX_EMBERS; i++) {
        if (f->embers[i].life <= 0.0f) {
            f->embers[i].x = x;
            f->embers[i].y = y;
            f->embers[i].vx = rand_range(-3.0f, 3.0f);
            f->embers[i].vy = -rand_range(5.0f, 13.0f);
            f->embers[i].life = rand_range(0.6f, 1.8f);
            return;
        }
    }
}

static void fire_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    FireState *f = (FireState *)ptr;
    int base = (f->ph - 1) * f->w;
    for (int x = 0; x < f->w; x++) {
        f->heat[base + x] = 1.0f;
        if (f->ph > 3) f->heat[(f->ph - 2) * f->w + x] = rand_range(0.75f, 1.0f);
    }
    for (int i = 0; i < 16; i++) {
        fire_spawn_ember(f, rand_range(0.0f, (float)f->w), (float)(f->ph / 2) * 0.75f);
    }
}

static void fire_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    FireState *f = (FireState *)ptr;
    int py = clamp_i(y * 2, 0, f->ph - 1);
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int hx = x + dx, hy = py + dy;
            if (hx >= 0 && hx < f->w && hy >= 0 && hy < f->ph) {
                f->heat[(size_t)hy * (size_t)f->w + (size_t)hx] = 1.0f;
            }
        }
    }
    fire_spawn_ember(f, (float)x, (float)y);
}

static void fire_step(FireState *f, int intensity) {
    int w = f->w, ph = f->ph;
    if (w < 1 || ph < 2) return;

    float cool_base = clamp_f(0.082f - (float)intensity * 0.0055f, 0.016f, 0.088f);
    int base_row = (ph - 1) * w;
    for (int x = 0; x < w; x++) {
        f->heat[base_row + x] = (rand01() < 0.14f) ? rand_range(0.45f, 0.78f) : rand_range(0.88f, 1.0f);
    }

    for (int y = 0; y < ph - 1; y++) {
        int dst_row = y * w;
        int src_row = (y + 1) * w;
        for (int x = 0; x < w; x++) {
            int wind = (rand() % 3) - 1;
            int sx = (x + wind + w) % w;
            float v = f->heat[src_row + sx] - rand01() * cool_base;
            f->heat[dst_row + x] = v > 0.0f ? v : 0.0f;
        }
    }

    if (rand01() < 0.35f) {
        int ex = rand() % w;
        fire_spawn_ember(f, (float)ex, (float)(ph / 2) * rand_range(0.55f, 0.92f));
    }
}

static void fire_update(void *ptr, double dt, const Config *cfg) {
    FireState *f = (FireState *)ptr;
    int intensity = clamp_i(cfg->size, 1, 12);
    f->acc += (float)(dt * 38.0 * cfg->speed);
    int steps = (int)f->acc;
    if (steps > 4) steps = 4;
    f->acc -= (float)steps;
    for (int i = 0; i < steps; i++) fire_step(f, intensity);

    float s = (float)(dt * cfg->speed);
    for (int i = 0; i < FIRE_MAX_EMBERS; i++) {
        FireEmber *e = &f->embers[i];
        if (e->life <= 0.0f) continue;
        e->life -= s;
        e->x += (e->vx + sinf(e->y * 0.4f) * 2.5f) * s;
        e->y += e->vy * s;
    }
}

static inline float fire_sample_bilin(const FireState *f, float fx, float fy) {
    int x0 = clamp_i((int)fx, 0, f->w - 1);
    int y0 = clamp_i((int)fy, 0, f->ph - 1);
    int x1 = clamp_i(x0 + 1, 0, f->w - 1);
    int y1 = clamp_i(y0 + 1, 0, f->ph - 1);
    float tx = fx - (float)x0; if (tx < 0.0f) tx = 0.0f; if (tx > 1.0f) tx = 1.0f;
    float ty = fy - (float)y0; if (ty < 0.0f) ty = 0.0f; if (ty > 1.0f) ty = 1.0f;
    float a = f->heat[(size_t)y0 * (size_t)f->w + (size_t)x0];
    float b = f->heat[(size_t)y0 * (size_t)f->w + (size_t)x1];
    float c = f->heat[(size_t)y1 * (size_t)f->w + (size_t)x0];
    float d = f->heat[(size_t)y1 * (size_t)f->w + (size_t)x1];
    float top = a + (b - a) * tx;
    float bot = c + (d - c) * tx;
    return top + (bot - top) * ty;
}

static void fire_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    FireState *f = (FireState *)ptr;
    canvas_clear(c);
    if (!braille_ensure(&f->buf, c->width, view_h)) return;
    braille_clear(&f->buf);

    for (int py = 0; py < f->buf.ph; py++) {
        float fy = (float)py * 0.5f;
        for (int px = 0; px < f->buf.pw; px++) {
            float fx = (float)px * 0.5f;
            float h = fire_sample_bilin(f, fx, fy);
            if (h <= 0.06f) continue;
            braille_dither_set(&f->buf, px, py, clamp_f(h * 1.12f, 0.0f, 1.0f), h);
        }
    }
    braille_blit(&f->buf, c, view_h, cfg);

    /* Floating embers drifting above the flames */
    for (int i = 0; i < FIRE_MAX_EMBERS; i++) {
        const FireEmber *e = &f->embers[i];
        if (e->life <= 0.0f) continue;
        int ex = (int)lroundf(e->x);
        int ey = (int)lroundf(e->y);
        if (ex < 0 || ex >= c->width || ey < 0 || ey >= view_h) continue;
        ThemeStyle st = sample_style(cfg, clamp_f(0.55f + e->life * 0.35f, 0.0f, 1.0f));
        canvas_put_utf8(c, ex, ey, e->life > 0.7f ? "*" : G_DOT, st.fg,
                        e->life > 0.6f ? CELL_ATTR_BOLD : CELL_ATTR_DIM);
    }
}

static void fire_free(void *ptr) {
    FireState *f = (FireState *)ptr;
    free(f->heat);
    braille_free(&f->buf);
    free(f);
}

/* ============================================================================
 * 8. STARFIELD - 3D perspective warp starfield in 2x4 Braille
 * ============================================================================ */

#define MAX_STARS 420

typedef struct {
    float x, y, z, pz, tint;
} Star;

typedef struct {
    Star stars[MAX_STARS];
    float vanish_x, vanish_y; /* normalized 0..1, default 0.5, 0.5 */
    int dragging;
    int w, h;
    BrailleBuf buf;
} StarState;

static void star_reset(Star *s, int far_only) {
    s->x = rand_range(-1.2f, 1.2f);
    s->y = rand_range(-1.2f, 1.2f);
    s->z = far_only ? rand_range(0.7f, 1.0f) : rand_range(0.08f, 1.0f);
    s->pz = s->z;
    s->tint = rand_range(0.35f, 1.0f);
}

static void *star_create(int w, int h, const Config *cfg) {
    (void)cfg;
    StarState *s = (StarState *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->w = w; s->h = h;
    s->vanish_x = 0.5f; s->vanish_y = 0.5f;
    braille_ensure(&s->buf, w, h);
    for (int i = 0; i < MAX_STARS; i++) star_reset(&s->stars[i], 0);
    return s;
}

static void star_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    StarState *s = (StarState *)ptr;
    s->w = w; s->h = h;
    braille_ensure(&s->buf, w, h);
}

static void star_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    StarState *s = (StarState *)ptr;
    s->vanish_x = 0.5f; s->vanish_y = 0.5f;
    for (int i = 0; i < MAX_STARS; i++) star_reset(&s->stars[i], 0);
}

static void star_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    StarState *s = (StarState *)ptr;
    if (release) { s->dragging = 0; return; }
    s->dragging = 1;
    if (s->w > 0) s->vanish_x = clamp_f((float)x / (float)s->w, 0.1f, 0.9f);
    if (s->h > 0) s->vanish_y = clamp_f((float)y / (float)s->h, 0.1f, 0.9f);
}

static void star_update(void *ptr, double dt, const Config *cfg) {
    StarState *s = (StarState *)ptr;
    if (!s->dragging) {
        s->vanish_x += (0.5f - s->vanish_x) * (float)(dt * 1.4);
        s->vanish_y += (0.5f - s->vanish_y) * (float)(dt * 1.4);
    }
    int count = clamp_i(cfg->size * 45, 40, MAX_STARS);
    float dz = (float)(dt * 0.58 * cfg->speed);
    for (int i = 0; i < count; i++) {
        s->stars[i].pz = s->stars[i].z;
        s->stars[i].z -= dz;
        if (s->stars[i].z <= 0.02f) star_reset(&s->stars[i], 1);
    }
}

static void star_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    StarState *s = (StarState *)ptr;
    clear_frame(c, cfg);
    if (!braille_ensure(&s->buf, c->width, view_h)) return;
    braille_clear(&s->buf);

    float cx = (float)s->buf.pw * s->vanish_x;
    float cy = (float)s->buf.ph * s->vanish_y;
    float scale_x = (float)s->buf.pw * 0.48f;
    float scale_y = (float)s->buf.ph * 0.48f;
    int count = clamp_i(cfg->size * 45, 40, MAX_STARS);

    for (int i = 0; i < count; i++) {
        const Star *st = &s->stars[i];
        int sx = (int)(cx + (st->x / st->z) * scale_x);
        int sy = (int)(cy + (st->y / st->z) * scale_y);
        int px = (int)(cx + (st->x / st->pz) * scale_x);
        int py = (int)(cy + (st->y / st->pz) * scale_y);
        if (sx < 0 || sx >= s->buf.pw || sy < 0 || sy >= s->buf.ph) continue;

        float bright = clamp_f(1.0f - st->z, 0.0f, 1.0f);
        float tone = clamp_f(st->tint * (0.30f + 0.70f * bright), 0.0f, 1.0f);
        braille_line(&s->buf, px, py, sx, sy, tone * 0.4f, tone);
    }
    braille_blit(&s->buf, c, view_h, cfg);
}

static void star_free(void *ptr) {
    StarState *s = (StarState *)ptr;
    braille_free(&s->buf);
    free(s);
}

/* ============================================================================
 * 9. LIFE - Conway's Game of Life with cell age coloring
 * ============================================================================ */

typedef struct {
    int w, h;
    uint8_t *curr, *next;
    uint16_t *age;
    float *ember;
    float acc;
    int stagnant_ticks, last_pop;
} LifeState;

static void life_seed(LifeState *l, int size_opt) {
    float density = clamp_f(0.14f + (float)size_opt * 0.03f, 0.12f, 0.55f);
    size_t n = (size_t)l->w * (size_t)l->h;
    for (size_t i = 0; i < n; i++) {
        l->curr[i] = (rand01() < density) ? 1 : 0;
        l->age[i] = l->curr[i];
        l->ember[i] = 0.0f;
    }
    l->stagnant_ticks = 0;
}

static void *life_create(int w, int h, const Config *cfg) {
    LifeState *l = (LifeState *)calloc(1, sizeof(*l));
    if (!l) return NULL;
    l->w = w; l->h = h;
    size_t n = (size_t)w * (size_t)h;
    l->curr = (uint8_t *)calloc(n, 1);
    l->next = (uint8_t *)calloc(n, 1);
    l->age = (uint16_t *)calloc(n, sizeof(uint16_t));
    l->ember = (float *)calloc(n, sizeof(float));
    if (!l->curr || !l->next || !l->age || !l->ember) {
        free(l->curr); free(l->next); free(l->age); free(l->ember); free(l);
        return NULL;
    }
    life_seed(l, cfg->size);
    return l;
}

static void life_resize(void *ptr, int w, int h, const Config *cfg) {
    LifeState *l = (LifeState *)ptr;
    size_t n = (size_t)w * (size_t)h;
    uint8_t *nc = (uint8_t *)calloc(n, 1);
    uint8_t *nn = (uint8_t *)calloc(n, 1);
    uint16_t *na = (uint16_t *)calloc(n, sizeof(uint16_t));
    float *ne = (float *)calloc(n, sizeof(float));
    if (!nc || !nn || !na || !ne) { free(nc); free(nn); free(na); free(ne); return; }
    int cw = l->w < w ? l->w : w;
    int ch = l->h < h ? l->h : h;
    for (int y = 0; y < ch; y++) {
        memcpy(nc + (size_t)y * (size_t)w, l->curr + (size_t)y * (size_t)l->w, (size_t)cw);
        memcpy(na + (size_t)y * (size_t)w, l->age  + (size_t)y * (size_t)l->w, (size_t)cw * sizeof(uint16_t));
    }
    free(l->curr); free(l->next); free(l->age); free(l->ember);
    l->curr = nc; l->next = nn; l->age = na; l->ember = ne;
    l->w = w; l->h = h;
    if (cw < w / 2 || ch < h / 2) life_seed(l, cfg->size);
}

static void life_clear(void *ptr, const Config *cfg) { life_seed((LifeState *)ptr, cfg->size); }
static void life_randomize(void *ptr, const Config *cfg) { life_seed((LifeState *)ptr, cfg->size); }

static void life_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)drag; (void)cfg;
    if (release) return;
    LifeState *l = (LifeState *)ptr;
    uint8_t val = (btn == 2) ? 0 : 1;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int px = x + dx, py = y + dy;
            if (px >= 0 && px < l->w && py >= 0 && py < l->h) {
                size_t idx = (size_t)py * (size_t)l->w + (size_t)px;
                l->curr[idx] = val;
                l->age[idx] = val;
            }
        }
    }
}

static void life_step(LifeState *l, int size_opt) {
    int w = l->w, h = l->h;
    int pop = 0;
    for (int y = 0; y < h; y++) {
        int ym = (y - 1 + h) % h, yp = (y + 1) % h;
        for (int x = 0; x < w; x++) {
            int xm = (x - 1 + w) % w, xp = (x + 1) % w;
            int n = l->curr[ym * w + xm] + l->curr[ym * w + x] + l->curr[ym * w + xp]
                  + l->curr[y  * w + xm]                       + l->curr[y  * w + xp]
                  + l->curr[yp * w + xm] + l->curr[yp * w + x] + l->curr[yp * w + xp];
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            uint8_t alive = l->curr[idx];
            uint8_t next = (alive && (n == 2 || n == 3)) || (!alive && n == 3);
            l->next[idx] = next;
            if (next) {
                pop++;
                l->age[idx] = (uint16_t)(alive ? (l->age[idx] < 600 ? l->age[idx] + 1 : 600) : 1);
                l->ember[idx] = 0.0f;
            } else {
                if (alive) l->ember[idx] = 0.65f;
                l->age[idx] = 0;
            }
        }
    }
    uint8_t *tmp = l->curr; l->curr = l->next; l->next = tmp;

    if (abs(pop - l->last_pop) < 3) l->stagnant_ticks++;
    else l->stagnant_ticks = 0;
    l->last_pop = pop;

    if (pop < 12 || l->stagnant_ticks > 45) {
        int cx = rand() % w, cy = rand() % h;
        int r = 6 + size_opt;
        for (int dy = -r; dy <= r; dy++) {
            for (int dx = -r; dx <= r; dx++) {
                if (rand01() < 0.38f) {
                    size_t idx = (size_t)((cy + dy + h) % h) * (size_t)w + (size_t)((cx + dx + w) % w);
                    l->curr[idx] = 1;
                    l->age[idx] = 1;
                }
            }
        }
        l->stagnant_ticks = 0;
    }
}

static void life_update(void *ptr, double dt, const Config *cfg) {
    LifeState *l = (LifeState *)ptr;
    size_t n = (size_t)l->w * (size_t)l->h;
    float ember_decay = (float)(dt * 1.4);
    for (size_t i = 0; i < n; i++) {
        if (l->ember[i] > 0.0f) {
            l->ember[i] -= ember_decay;
            if (l->ember[i] < 0.0f) l->ember[i] = 0.0f;
        }
    }

    l->acc += (float)(dt * 11.0 * cfg->speed);
    int steps = (int)l->acc;
    if (steps > 4) steps = 4;
    l->acc -= (float)steps;
    for (int i = 0; i < steps; i++) life_step(l, cfg->size);
}

static void life_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const LifeState *l = (const LifeState *)ptr;
    clear_frame(c, cfg);

    int max_y = view_h < l->h ? view_h : l->h;
    for (int y = 0; y < max_y; y++) {
        size_t row = (size_t)y * (size_t)l->w;
        for (int x = 0; x < l->w; x++) {
            size_t idx = row + (size_t)x;
            if (l->curr[idx]) {
                float t = clamp_f((float)l->age[idx] / 28.0f, 0.0f, 1.0f);
                ThemeStyle st = sample_style(cfg, 0.95f - 0.55f * t);
                const char *g = (l->age[idx] <= 2) ? G_FULL : (l->age[idx] <= 10 ? G_DARK : G_MED);
                canvas_put_utf8(c, x, y, g, st.fg, l->age[idx] <= 2 ? CELL_ATTR_BOLD : st.attr);
            } else if (l->ember[idx] > 0.12f) {
                put_shaded(c, x, y, l->ember[idx] * 0.45f, 0.25f, cfg);
            }
        }
    }
}

static void life_free(void *ptr) {
    LifeState *l = (LifeState *)ptr;
    free(l->curr); free(l->next); free(l->age); free(l->ember); free(l);
}

/* ============================================================================
 * 10. WAVE - 2x4 Braille-dithered multi-source interference ripples
 * ============================================================================ */

#define MAX_WAVE_SOURCES 8

typedef struct {
    float cx, cy, vx, vy, freq, phase;
} WaveSource;

typedef struct {
    float t;
    WaveSource src[MAX_WAVE_SOURCES];
    int w, h;
    BrailleBuf buf;
} WaveState;

static void wave_init_sources(WaveState *ws) {
    for (int i = 0; i < MAX_WAVE_SOURCES; i++) {
        ws->src[i].cx = rand_range(0.15f, 0.85f);
        ws->src[i].cy = rand_range(0.15f, 0.85f);
        ws->src[i].vx = rand_range(-0.14f, 0.14f);
        ws->src[i].vy = rand_range(-0.14f, 0.14f);
        ws->src[i].freq = rand_range(0.24f, 0.42f);
        ws->src[i].phase = rand_range(0.0f, 6.28f);
    }
}

static void *wave_create(int w, int h, const Config *cfg) {
    (void)cfg;
    WaveState *ws = (WaveState *)calloc(1, sizeof(*ws));
    if (ws) { ws->w = w; ws->h = h; braille_ensure(&ws->buf, w, h); wave_init_sources(ws); }
    return ws;
}

static void wave_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    WaveState *ws = (WaveState *)ptr;
    ws->w = w; ws->h = h;
    braille_ensure(&ws->buf, w, h);
}

static void wave_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    wave_init_sources((WaveState *)ptr);
}

static void wave_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    WaveState *ws = (WaveState *)ptr;
    if (ws->w > 0) ws->src[0].cx = clamp_f((float)x / (float)ws->w, 0.02f, 0.98f);
    if (ws->h > 0) ws->src[0].cy = clamp_f((float)y / (float)ws->h, 0.02f, 0.98f);
}

static void wave_update(void *ptr, double dt, const Config *cfg) {
    WaveState *ws = (WaveState *)ptr;
    ws->t += (float)(dt * 3.8 * cfg->speed);
    for (int i = 0; i < MAX_WAVE_SOURCES; i++) {
        WaveSource *s = &ws->src[i];
        s->cx += (float)(s->vx * dt * cfg->speed);
        s->cy += (float)(s->vy * dt * cfg->speed);
        if (s->cx < 0.08f || s->cx > 0.92f) s->vx = -s->vx;
        if (s->cy < 0.08f || s->cy > 0.92f) s->vy = -s->vy;
    }
}

static float wave_sample(const WaveState *ws, float x, float y, float w, float h, float asp_y, int count) {
    float sum = 0.0f;
    for (int i = 0; i < count; i++) {
        const WaveSource *s = &ws->src[i];
        float dx = x - s->cx * w;
        float dy = (y - s->cy * h) * asp_y;
        float dist = sqrtf(dx * dx + dy * dy);
        sum += sinf(dist * s->freq - ws->t + s->phase) / (1.0f + dist * 0.012f);
    }
    return clamp_f(0.5f + 0.5f * (sum / sqrtf((float)count)), 0.0f, 1.0f);
}

static void wave_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    WaveState *ws = (WaveState *)ptr;
    int count = clamp_i(cfg->size, 1, MAX_WAVE_SOURCES);
    float asp_y = (c->cell_aspect > 0.1f) ? (0.5f / c->cell_aspect) : 1.0f;

    canvas_clear(c);
    if (!braille_ensure(&ws->buf, c->width, view_h)) return;
    braille_clear(&ws->buf);
    float pw = (float)ws->buf.pw;
    float ph = (float)ws->buf.ph;
    for (int py = 0; py < ws->buf.ph; py++) {
        for (int px = 0; px < ws->buf.pw; px++) {
            float v = wave_sample(ws, (float)px, (float)py, pw, ph, asp_y, count);
            float density = clamp_f((v - 0.30f) / 0.70f, 0.0f, 1.0f);
            braille_dither_set(&ws->buf, px, py, density, v);
        }
    }
    braille_blit(&ws->buf, c, view_h, cfg);
}

static void wave_free(void *ptr) {
    WaveState *ws = (WaveState *)ptr;
    braille_free(&ws->buf);
    free(ws);
}

/* ============================================================================
 * 11. FIREWORKS - Braille-trailed particle rockets and burst explosions
 * ============================================================================ */

#define FW_MAX_ROCKETS 12
#define FW_MAX_PARTICLES 900

typedef struct {
    int active;
    float x, y, px, py, vx, vy, target_y, hue;
} FWRocket;

typedef struct {
    float life, max_life, x, y, px, py, vx, vy, hue;
} FWParticle;

typedef struct {
    FWRocket rockets[FW_MAX_ROCKETS];
    FWParticle parts[FW_MAX_PARTICLES];
    float launch_timer;
    int w, h;
    BrailleBuf buf;
} FWState;

static void fw_launch(FWState *fw) {
    for (int i = 0; i < FW_MAX_ROCKETS; i++) {
        if (!fw->rockets[i].active) {
            fw->rockets[i].active = 1;
            fw->rockets[i].x = rand_range((float)fw->w * 0.12f, (float)fw->w * 0.88f);
            fw->rockets[i].y = (float)(fw->h - 1);
            fw->rockets[i].px = fw->rockets[i].x;
            fw->rockets[i].py = fw->rockets[i].y;
            fw->rockets[i].vx = rand_range(-4.0f, 4.0f);
            fw->rockets[i].vy = -rand_range(24.0f, 36.0f);
            fw->rockets[i].target_y = rand_range((float)fw->h * 0.14f, (float)fw->h * 0.45f);
            fw->rockets[i].hue = rand_range(0.32f, 0.98f);
            return;
        }
    }
}

static void fw_explode(FWState *fw, float x, float y, float hue, int size_opt) {
    int count = clamp_i(28 + size_opt * 12, 24, 140);
    int ring = (rand() % 3 == 0);
    for (int k = 0; k < count; k++) {
        for (int i = 0; i < FW_MAX_PARTICLES; i++) {
            if (fw->parts[i].life <= 0.0f) {
                float ang = ring ? (float)(2.0 * M_PI * (double)k / (double)count)
                                 : rand_range(0.0f, (float)(2.0 * M_PI));
                float spd = ring ? rand_range(16.0f, 19.0f) : rand_range(5.0f, 24.0f);
                fw->parts[i].x = x; fw->parts[i].y = y;
                fw->parts[i].px = x; fw->parts[i].py = y;
                fw->parts[i].vx = cosf(ang) * spd * 1.45f;
                fw->parts[i].vy = sinf(ang) * spd * 0.72f;
                fw->parts[i].max_life = rand_range(0.9f, 1.9f);
                fw->parts[i].life = fw->parts[i].max_life;
                fw->parts[i].hue = clamp_f(hue + rand_range(-0.14f, 0.14f), 0.18f, 1.0f);
                break;
            }
        }
    }
}

static void *fw_create(int w, int h, const Config *cfg) {
    (void)cfg;
    FWState *fw = (FWState *)calloc(1, sizeof(*fw));
    if (!fw) return NULL;
    fw->w = w; fw->h = h;
    braille_ensure(&fw->buf, w, h);
    fw_launch(fw);
    fw_launch(fw);
    return fw;
}

static void fw_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    FWState *fw = (FWState *)ptr;
    fw->w = w; fw->h = h;
    braille_ensure(&fw->buf, w, h);
}

static void fw_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    FWState *fw = (FWState *)ptr;
    memset(fw->rockets, 0, sizeof(fw->rockets));
    memset(fw->parts, 0, sizeof(fw->parts));
}

static void fw_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    FWState *fw = (FWState *)ptr;
    for (int i = 0; i < 3; i++) fw_launch(fw);
}

static void fw_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn;
    if (release || drag) return;
    FWState *fw = (FWState *)ptr;
    fw_explode(fw, (float)x, (float)y, rand_range(0.32f, 0.98f), cfg->size);
}

static void fw_update(void *ptr, double dt, const Config *cfg) {
    FWState *fw = (FWState *)ptr;
    float s = (float)(dt * cfg->speed);

    fw->launch_timer -= s;
    if (fw->launch_timer <= 0.0f) {
        fw_launch(fw);
        fw->launch_timer = rand_range(0.45f, 1.15f);
    }

    for (int i = 0; i < FW_MAX_ROCKETS; i++) {
        FWRocket *rk = &fw->rockets[i];
        if (!rk->active) continue;
        rk->px = rk->x; rk->py = rk->y;
        rk->x += rk->vx * s;
        rk->y += rk->vy * s;
        rk->vy += 10.0f * s;
        if (rk->y <= rk->target_y || rk->vy >= -1.0f) {
            fw_explode(fw, rk->x, rk->y, rk->hue, cfg->size);
            rk->active = 0;
        }
    }

    float drag = powf(0.28f, s);
    for (int i = 0; i < FW_MAX_PARTICLES; i++) {
        FWParticle *pt = &fw->parts[i];
        if (pt->life <= 0.0f) continue;
        pt->px = pt->x; pt->py = pt->y;
        pt->life -= s;
        pt->x += pt->vx * s;
        pt->y += pt->vy * s;
        pt->vx *= drag;
        pt->vy = pt->vy * drag + 11.0f * s;
    }
}

static void fw_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    FWState *fw = (FWState *)ptr;
    clear_frame(c, cfg);
    if (!braille_ensure(&fw->buf, c->width, view_h)) return;
    braille_clear(&fw->buf);

    for (int i = 0; i < FW_MAX_PARTICLES; i++) {
        const FWParticle *pt = &fw->parts[i];
        if (pt->life <= 0.0f) continue;
        float frac = clamp_f(pt->life / pt->max_life, 0.0f, 1.0f);
        float tone = clamp_f(pt->hue * (0.35f + 0.65f * frac), 0.0f, 1.0f);
        braille_line(&fw->buf, (int)(pt->px * 2.0f), (int)(pt->py * 4.0f),
                     (int)(pt->x * 2.0f), (int)(pt->y * 4.0f), tone * 0.5f, tone);
    }

    for (int i = 0; i < FW_MAX_ROCKETS; i++) {
        const FWRocket *rk = &fw->rockets[i];
        if (!rk->active) continue;
        braille_line(&fw->buf, (int)(rk->px * 2.0f), (int)(rk->py * 4.0f),
                     (int)(rk->x * 2.0f), (int)(rk->y * 4.0f), 0.7f, 1.0f);
    }
    braille_blit(&fw->buf, c, view_h, cfg);
}

static void fw_free(void *ptr) {
    FWState *fw = (FWState *)ptr;
    braille_free(&fw->buf);
    free(fw);
}

/* ============================================================================
 * 12. DONUT - Lit z-buffered 3D torus (Braille default, r toggles ASCII)
 * ============================================================================ */

typedef struct {
    float a, b;
    int ascii_mode;
    int last_mx, last_my;
    float *zbuf;
    int *lbuf;
    int zw, zh;
    BrailleBuf buf;
} DonutState;

static int donut_ensure_z(DonutState *d, int zw, int zh) {
    if (zw < 1) zw = 1;
    if (zh < 1) zh = 1;
    if (d->zbuf && d->zw == zw && d->zh == zh) return 1;
    size_t n = (size_t)zw * (size_t)zh;
    float *nz = (float *)calloc(n, sizeof(float));
    int *nl = (int *)calloc(n, sizeof(int));
    if (!nz || !nl) { free(nz); free(nl); return 0; }
    free(d->zbuf); free(d->lbuf);
    d->zbuf = nz; d->lbuf = nl;
    d->zw = zw; d->zh = zh;
    return 1;
}

static void *donut_create(int w, int h, const Config *cfg) {
    (void)cfg;
    DonutState *d = (DonutState *)calloc(1, sizeof(*d));
    if (!d) return NULL;
    braille_ensure(&d->buf, w, h);
    donut_ensure_z(d, w * 2, h * 4);
    return d;
}

static void donut_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    DonutState *d = (DonutState *)ptr;
    braille_ensure(&d->buf, w, h);
    donut_ensure_z(d, w * 2, h * 4);
}

static void donut_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    DonutState *d = (DonutState *)ptr;
    d->ascii_mode = !d->ascii_mode;
}

static void donut_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)cfg;
    DonutState *d = (DonutState *)ptr;
    if (release) return;
    if (drag) {
        d->b += (float)(x - d->last_mx) * 0.08f;
        d->a += (float)(y - d->last_my) * 0.08f;
    }
    d->last_mx = x;
    d->last_my = y;
}

static void donut_update(void *ptr, double dt, const Config *cfg) {
    DonutState *d = (DonutState *)ptr;
    d->a += (float)(dt * 1.45 * cfg->speed);
    d->b += (float)(dt * 0.72 * cfg->speed);
}

static void donut_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    static const char SHADE[] = ".,-~:;=!*#$@";
    DonutState *d = (DonutState *)ptr;
    clear_frame(c, cfg);

    float cosA = cosf(d->a), sinA = sinf(d->a);
    float cosB = cosf(d->b), sinB = sinf(d->b);
    float size_scale = 0.65f + (float)clamp_i(cfg->size, 1, 12) * 0.08f;
    float K2 = 5.0f;

    if (d->ascii_mode) {
        int w = c->width, h = view_h;
        if (!donut_ensure_z(d, w, h)) return;
        size_t n = (size_t)w * (size_t)h;
        memset(d->zbuf, 0, n * sizeof(float));
        for (size_t i = 0; i < n; i++) d->lbuf[i] = -1;

        float asp = c->cell_aspect > 0.1f ? c->cell_aspect : 0.5f;
        float min_dim = fminf((float)w, (float)h / asp);
        float K1 = min_dim * 0.72f * size_scale;

        for (float theta = 0.0f; theta < 6.28318f; theta += 0.06f) {
            float cost = cosf(theta), sint = sinf(theta);
            for (float phi = 0.0f; phi < 6.28318f; phi += 0.02f) {
                float cosp = cosf(phi), sinp = sinf(phi);
                float cx = 2.0f + cost, cy = sint;
                float x = cx * (cosB * cosp + sinA * sinB * sinp) - cy * cosA * sinB;
                float y = cx * (sinB * cosp - sinA * cosB * sinp) + cy * cosA * cosB;
                float z = K2 + cosA * cx * sinp + cy * sinA;
                float ooz = 1.0f / z;
                int xp = (int)((float)w * 0.5f + K1 * ooz * x);
                int yp = (int)((float)h * 0.5f - K1 * asp * ooz * y);
                float L = cosp * cost * sinB - cosA * cost * sinp - sinA * sint
                        + cosB * (cosA * sint - cost * sinA * sinp);
                if (L > 0.0f && xp >= 0 && xp < w && yp >= 0 && yp < h) {
                    size_t idx = (size_t)yp * (size_t)w + (size_t)xp;
                    if (ooz > d->zbuf[idx]) {
                        d->zbuf[idx] = ooz;
                        d->lbuf[idx] = clamp_i((int)(L * 8.0f), 0, 11);
                    }
                }
            }
        }
        for (int y = 0; y < h; y++) {
            size_t row = (size_t)y * (size_t)w;
            for (int x = 0; x < w; x++) {
                int lum = d->lbuf[row + (size_t)x];
                if (lum < 0) continue;
                ThemeStyle st = sample_style(cfg, 0.15f + 0.85f * ((float)lum / 11.0f));
                canvas_put_ascii(c, x, y, SHADE[lum], st.fg,
                                 lum >= 8 ? CELL_ATTR_BOLD : (lum <= 2 ? CELL_ATTR_DIM : st.attr));
            }
        }
        return;
    }

    /* High-res 2x4 Braille z-buffered torus */
    if (!braille_ensure(&d->buf, c->width, view_h)) return;
    if (!donut_ensure_z(d, d->buf.pw, d->buf.ph)) return;
    braille_clear(&d->buf);

    int pw = d->buf.pw, ph = d->buf.ph;
    size_t n = (size_t)pw * (size_t)ph;
    memset(d->zbuf, 0, n * sizeof(float));
    for (size_t i = 0; i < n; i++) d->lbuf[i] = -1;

    float asp_b = (c->cell_aspect > 0.1f) ? (c->cell_aspect * 2.0f) : 1.0f;
    float min_dim = fminf((float)pw, (float)ph / asp_b);
    float K1 = min_dim * 0.72f * size_scale;

    for (float theta = 0.0f; theta < 6.28318f; theta += 0.045f) {
        float cost = cosf(theta), sint = sinf(theta);
        for (float phi = 0.0f; phi < 6.28318f; phi += 0.016f) {
            float cosp = cosf(phi), sinp = sinf(phi);
            float cx = 2.0f + cost, cy = sint;
            float x = cx * (cosB * cosp + sinA * sinB * sinp) - cy * cosA * sinB;
            float y = cx * (sinB * cosp - sinA * cosB * sinp) + cy * cosA * cosB;
            float z = K2 + cosA * cx * sinp + cy * sinA;
            float ooz = 1.0f / z;
            int xp = (int)((float)pw * 0.5f + K1 * ooz * x);
            int yp = (int)((float)ph * 0.5f - K1 * asp_b * ooz * y);
            float L = cosp * cost * sinB - cosA * cost * sinp - sinA * sint
                    + cosB * (cosA * sint - cost * sinA * sinp);
            if (xp >= 0 && xp < pw && yp >= 0 && yp < ph) {
                size_t idx = (size_t)yp * (size_t)pw + (size_t)xp;
                if (ooz > d->zbuf[idx]) {
                    d->zbuf[idx] = ooz;
                    /* Keep subtle ambient silhouette even on dark side */
                    float shade = clamp_f(0.18f + L * 0.68f, 0.12f, 1.0f);
                    d->lbuf[idx] = (int)(shade * 100.0f);
                }
            }
        }
    }

    for (int py = 0; py < ph; py++) {
        size_t row = (size_t)py * (size_t)pw;
        for (int px = 0; px < pw; px++) {
            int lv = d->lbuf[row + (size_t)px];
            if (lv < 0) continue;
            float s = (float)lv * 0.01f;
            braille_dither_set(&d->buf, px, py, s, s);
        }
    }
    braille_blit(&d->buf, c, view_h, cfg);
}

static void donut_free(void *ptr) {
    DonutState *d = (DonutState *)ptr;
    free(d->zbuf); free(d->lbuf);
    braille_free(&d->buf);
    free(d);
}

/* ============================================================================
 * 13. PIPES - Box-drawing pipes with continuous FIFO aging tail (zero hard wipes)
 * ============================================================================ */

#define PIPES_MAX 16

typedef struct {
    int x, y, dir;
    float hue;
} PipeWalker;

typedef struct {
    uint8_t *glyph;
    float *hue;
    uint32_t *stamp;
    uint32_t tick;
    PipeWalker pipes[PIPES_MAX];
    float step_acc;
    int w, h;
} PipesState;

static const char *const PIPE_CHARS[7] = {
    " ",
    "\xE2\x94\x81", /* 1: ━ */
    "\xE2\x94\x83", /* 2: ┃ */
    "\xE2\x94\x8F", /* 3: ┏ */
    "\xE2\x94\x93", /* 4: ┓ */
    "\xE2\x94\x97", /* 5: ┗ */
    "\xE2\x94\x9B", /* 6: ┛ */
};

static uint8_t pipe_glyph_for_turn(int prev_dir, int next_dir) {
    if (prev_dir == next_dir) return (prev_dir == 0 || prev_dir == 2) ? 1 : 2;
    if ((prev_dir == 0 && next_dir == 1) || (prev_dir == 3 && next_dir == 2)) return 4;
    if ((prev_dir == 0 && next_dir == 3) || (prev_dir == 1 && next_dir == 2)) return 6;
    if ((prev_dir == 2 && next_dir == 1) || (prev_dir == 3 && next_dir == 0)) return 3;
    if ((prev_dir == 2 && next_dir == 3) || (prev_dir == 1 && next_dir == 0)) return 5;
    return 1;
}

static void pipes_seed_walkers(PipesState *ps) {
    for (int i = 0; i < PIPES_MAX; i++) {
        ps->pipes[i].x = rand() % ps->w;
        ps->pipes[i].y = rand() % ps->h;
        ps->pipes[i].dir = rand() % 4;
        ps->pipes[i].hue = 0.22f + 0.72f * ((float)i / (float)PIPES_MAX);
    }
}

static void *pipes_create(int w, int h, const Config *cfg) {
    (void)cfg;
    PipesState *ps = (PipesState *)calloc(1, sizeof(*ps));
    if (!ps) return NULL;
    ps->w = w; ps->h = h;
    size_t n = (size_t)w * (size_t)h;
    ps->glyph = (uint8_t *)calloc(n, 1);
    ps->hue = (float *)calloc(n, sizeof(float));
    ps->stamp = (uint32_t *)calloc(n, sizeof(uint32_t));
    if (!ps->glyph || !ps->hue || !ps->stamp) {
        free(ps->glyph); free(ps->hue); free(ps->stamp); free(ps);
        return NULL;
    }
    pipes_seed_walkers(ps);
    return ps;
}

static void pipes_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    PipesState *ps = (PipesState *)ptr;
    size_t n = (size_t)w * (size_t)h;
    uint8_t *ng = (uint8_t *)calloc(n, 1);
    float *nh = (float *)calloc(n, sizeof(float));
    uint32_t *ns = (uint32_t *)calloc(n, sizeof(uint32_t));
    if (!ng || !nh || !ns) { free(ng); free(nh); free(ns); return; }
    int cw = ps->w < w ? ps->w : w;
    int ch = ps->h < h ? ps->h : h;
    for (int y = 0; y < ch; y++) {
        memcpy(ng + (size_t)y * (size_t)w, ps->glyph + (size_t)y * (size_t)ps->w, (size_t)cw);
        memcpy(nh + (size_t)y * (size_t)w, ps->hue   + (size_t)y * (size_t)ps->w, (size_t)cw * sizeof(float));
        memcpy(ns + (size_t)y * (size_t)w, ps->stamp + (size_t)y * (size_t)ps->w, (size_t)cw * sizeof(uint32_t));
    }
    free(ps->glyph); free(ps->hue); free(ps->stamp);
    ps->glyph = ng; ps->hue = nh; ps->stamp = ns;
    ps->w = w; ps->h = h;
    for (int i = 0; i < PIPES_MAX; i++) {
        ps->pipes[i].x %= w;
        ps->pipes[i].y %= h;
    }
}

static void pipes_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    PipesState *ps = (PipesState *)ptr;
    memset(ps->glyph, 0, (size_t)ps->w * (size_t)ps->h);
    ps->tick = 0;
}

static void pipes_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    pipes_seed_walkers((PipesState *)ptr);
}

static void pipes_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    PipesState *ps = (PipesState *)ptr;
    if (x >= 0 && x < ps->w && y >= 0 && y < ps->h) {
        ps->pipes[0].x = x;
        ps->pipes[0].y = y;
        ps->pipes[0].dir = rand() % 4;
    }
}

static void pipes_update(void *ptr, double dt, const Config *cfg) {
    PipesState *ps = (PipesState *)ptr;
    int count = clamp_i(cfg->size, 1, PIPES_MAX);
    ps->step_acc += (float)(dt * 26.0 * cfg->speed);
    static const int DX[4] = { 1, 0, -1, 0 };
    static const int DY[4] = { 0, 1, 0, -1 };

    while (ps->step_acc >= 1.0f) {
        ps->step_acc -= 1.0f;
        for (int i = 0; i < count; i++) {
            PipeWalker *pw = &ps->pipes[i];
            int prev_dir = pw->dir;
            int next_dir = prev_dir;
            if (rand01() < 0.22f) {
                next_dir = (prev_dir + ((rand() & 1) ? 1 : 3)) & 3;
            }
            size_t idx = (size_t)pw->y * (size_t)ps->w + (size_t)pw->x;
            ps->glyph[idx] = pipe_glyph_for_turn(prev_dir, next_dir);
            ps->hue[idx] = pw->hue;
            ps->stamp[idx] = ++ps->tick;
            pw->dir = next_dir;
            pw->x = (pw->x + DX[next_dir] + ps->w) % ps->w;
            pw->y = (pw->y + DY[next_dir] + ps->h) % ps->h;
        }
    }
}

static void pipes_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const PipesState *ps = (const PipesState *)ptr;
    clear_frame(c, cfg);

    uint32_t max_age = (uint32_t)clamp_i((ps->w * ps->h) / 2, 120, 1600);
    int max_y = view_h < ps->h ? view_h : ps->h;
    int max_x = c->width < ps->w ? c->width : ps->w;
    for (int y = 0; y < max_y; y++) {
        size_t row = (size_t)y * (size_t)ps->w;
        for (int x = 0; x < max_x; x++) {
            size_t idx = row + (size_t)x;
            uint8_t g = ps->glyph[idx];
            if (!g || g > 6) continue;
            uint32_t age = ps->tick - ps->stamp[idx];
            if (age > max_age) continue;
            float freshness = 1.0f - (float)age / (float)max_age;
            ThemeStyle st = sample_style(cfg, ps->hue[idx] * (0.35f + 0.65f * freshness));
            uint8_t attr = (freshness < 0.30f) ? CELL_ATTR_DIM : st.attr;
            canvas_put_utf8(c, x, y, PIPE_CHARS[g], st.fg, attr);
        }
    }
    int count = clamp_i(cfg->size, 1, PIPES_MAX);
    ThemeStyle head = sample_style(cfg, 1.0f);
    for (int i = 0; i < count; i++) {
        const PipeWalker *pw = &ps->pipes[i];
        if (pw->y >= 0 && pw->y < max_y && pw->x >= 0 && pw->x < max_x) {
            canvas_put_utf8(c, pw->x, pw->y, "\xE2\x97\x8F", head.fg, CELL_ATTR_BOLD);
        }
    }
}

static void pipes_free(void *ptr) {
    PipesState *ps = (PipesState *)ptr;
    free(ps->glyph); free(ps->hue); free(ps->stamp); free(ps);
}

/* ============================================================================
 * 14. BOIDS - Toroidal flocking simulation in 2x4 Braille with curved trails
 * ============================================================================ */

#define MAX_BOIDS 140
#define BOID_HIST 4

typedef struct {
    float x, y, vx, vy;
    float hx[BOID_HIST], hy[BOID_HIST];
} Boid;

typedef struct {
    Boid boids[MAX_BOIDS];
    float mx, my;
    int mouse_mode; /* 0=none, 1=attract, -1=repel */
    int w, h;
    BrailleBuf buf;
} BoidsState;

static void boids_seed(BoidsState *bs) {
    float pw = (float)(bs->w * 2);
    float ph = (float)(bs->h * 4);
    for (int i = 0; i < MAX_BOIDS; i++) {
        float ang = rand_range(0.0f, (float)(2.0 * M_PI));
        float spd = rand_range(26.0f, 44.0f);
        bs->boids[i].x = rand_range(0.0f, pw);
        bs->boids[i].y = rand_range(0.0f, ph);
        bs->boids[i].vx = cosf(ang) * spd;
        bs->boids[i].vy = sinf(ang) * spd;
        for (int k = 0; k < BOID_HIST; k++) {
            bs->boids[i].hx[k] = bs->boids[i].x;
            bs->boids[i].hy[k] = bs->boids[i].y;
        }
    }
}

static void *boids_create(int w, int h, const Config *cfg) {
    (void)cfg;
    BoidsState *bs = (BoidsState *)calloc(1, sizeof(*bs));
    if (!bs) return NULL;
    bs->w = w; bs->h = h;
    braille_ensure(&bs->buf, w, h);
    boids_seed(bs);
    return bs;
}

static void boids_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    BoidsState *bs = (BoidsState *)ptr;
    bs->w = w; bs->h = h;
    braille_ensure(&bs->buf, w, h);
    float pw = (float)(w * 2), ph = (float)(h * 4);
    for (int i = 0; i < MAX_BOIDS; i++) {
        bs->boids[i].x = fmodf(bs->boids[i].x, pw);
        bs->boids[i].y = fmodf(bs->boids[i].y, ph);
        if (bs->boids[i].x < 0.0f) bs->boids[i].x += pw;
        if (bs->boids[i].y < 0.0f) bs->boids[i].y += ph;
    }
}

static void boids_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    boids_seed((BoidsState *)ptr);
}

static void boids_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)drag; (void)cfg;
    BoidsState *bs = (BoidsState *)ptr;
    if (release) { bs->mouse_mode = 0; return; }
    bs->mx = (float)(x * 2);
    bs->my = (float)(y * 4);
    bs->mouse_mode = (btn == 2) ? -1 : 1;
}

static void boids_update(void *ptr, double dt, const Config *cfg) {
    BoidsState *bs = (BoidsState *)ptr;
    int count = clamp_i(cfg->size * 22, 18, MAX_BOIDS);
    float pw = (float)(bs->w * 2), ph = (float)(bs->h * 4);
    float half_w = pw * 0.5f, half_h = ph * 0.5f;
    float s = (float)(dt * cfg->speed);

    for (int i = 0; i < count; i++) {
        Boid *b = &bs->boids[i];
        float sep_x = 0, sep_y = 0, ali_x = 0, ali_y = 0, coh_x = 0, coh_y = 0;
        int neighbors = 0;

        for (int j = 0; j < count; j++) {
            if (i == j) continue;
            /* Toroidal shortest vector across screen edges */
            float dx = bs->boids[j].x - b->x;
            float dy = bs->boids[j].y - b->y;
            if (dx >  half_w) dx -= pw;
            if (dx < -half_w) dx += pw;
            if (dy >  half_h) dy -= ph;
            if (dy < -half_h) dy += ph;

            float d2 = dx * dx + dy * dy;
            if (d2 < 1e-4f || d2 > 440.0f) continue;
            if (d2 < 68.0f) {
                sep_x -= dx / d2;
                sep_y -= dy / d2;
            }
            ali_x += bs->boids[j].vx;
            ali_y += bs->boids[j].vy;
            coh_x += dx;
            coh_y += dy;
            neighbors++;
        }

        if (neighbors > 0) {
            float inv = 1.0f / (float)neighbors;
            b->vx += (ali_x * inv - b->vx) * 2.4f * s;
            b->vy += (ali_y * inv - b->vy) * 2.4f * s;
            b->vx += (coh_x * inv) * 1.1f * s;
            b->vy += (coh_y * inv) * 1.1f * s;
        }
        b->vx += sep_x * 52.0f * s;
        b->vy += sep_y * 52.0f * s;

        if (bs->mouse_mode != 0) {
            float mdx = bs->mx - b->x;
            float mdy = bs->my - b->y;
            float md = sqrtf(mdx * mdx + mdy * mdy);
            if (md > 1.0f && md < 120.0f) {
                float force = (float)bs->mouse_mode * 95.0f * s / (1.0f + md * 0.04f);
                b->vx += (mdx / md) * force;
                b->vy += (mdy / md) * force;
            }
        }

        float spd = sqrtf(b->vx * b->vx + b->vy * b->vy);
        if (spd < 22.0f && spd > 1e-4f) { b->vx = b->vx / spd * 22.0f; b->vy = b->vy / spd * 22.0f; }
        if (spd > 58.0f)                { b->vx = b->vx / spd * 58.0f; b->vy = b->vy / spd * 58.0f; }
    }

    for (int i = 0; i < count; i++) {
        Boid *b = &bs->boids[i];
        for (int k = BOID_HIST - 1; k > 0; k--) {
            b->hx[k] = b->hx[k - 1];
            b->hy[k] = b->hy[k - 1];
        }
        b->hx[0] = b->x; b->hy[0] = b->y;
        b->x += b->vx * s;
        b->y += b->vy * s;
        if (b->x < 0.0f) b->x += pw;
        if (b->x >= pw)  b->x -= pw;
        if (b->y < 0.0f) b->y += ph;
        if (b->y >= ph)  b->y -= ph;
    }
}

static void boids_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    BoidsState *bs = (BoidsState *)ptr;
    clear_frame(c, cfg);
    if (!braille_ensure(&bs->buf, c->width, view_h)) return;
    braille_clear(&bs->buf);

    int count = clamp_i(cfg->size * 22, 18, MAX_BOIDS);
    for (int i = 0; i < count; i++) {
        const Boid *b = &bs->boids[i];
        float spd = sqrtf(b->vx * b->vx + b->vy * b->vy);
        float t = clamp_f(0.32f + (spd / 58.0f) * 0.68f, 0.0f, 1.0f);

        float lx = b->x, ly = b->y;
        for (int k = 0; k < BOID_HIST; k++) {
            float nx = b->hx[k], ny = b->hy[k];
            if (fabsf(lx - nx) < 20.0f && fabsf(ly - ny) < 20.0f) {
                float f0 = 1.0f - (float)(k + 1) / (float)(BOID_HIST + 1);
                float f1 = 1.0f - (float)k / (float)(BOID_HIST + 1);
                braille_line(&bs->buf, (int)nx, (int)ny, (int)lx, (int)ly, t * f0, t * f1);
            }
            lx = nx; ly = ny;
        }
        braille_set(&bs->buf, (int)b->x, (int)b->y, t);
    }
    braille_blit(&bs->buf, c, view_h, cfg);
}

static void boids_free(void *ptr) {
    BoidsState *bs = (BoidsState *)ptr;
    braille_free(&bs->buf);
    free(bs);
}

/* ============================================================================
 * 15. SNOW - Flicker-free drifting snowfall accumulating into smooth drifts
 * ============================================================================ */

#define MAX_FLAKES 260

typedef struct {
    float x, y, vy, phase;
    uint8_t kind;
} Flake;

typedef struct {
    Flake flakes[MAX_FLAKES];
    float *pile;
    float time;
    float full_timer;
    int w, h;
} SnowState;

static void flake_reset(Flake *f, int w, int h, int random_y) {
    f->x = rand_range(0.0f, (float)w);
    f->y = random_y ? rand_range(0.0f, (float)h * 0.85f) : rand_range(-3.0f, -0.2f);
    f->vy = rand_range(2.6f, 6.8f);
    f->phase = rand_range(0.0f, 6.28f);
    f->kind = (uint8_t)(rand() % 3);
}

static void *snow_create(int w, int h, const Config *cfg) {
    (void)cfg;
    SnowState *sn = (SnowState *)calloc(1, sizeof(*sn));
    if (!sn) return NULL;
    sn->w = w; sn->h = h;
    sn->pile = (float *)calloc((size_t)w, sizeof(float));
    if (!sn->pile) { free(sn); return NULL; }
    for (int i = 0; i < MAX_FLAKES; i++) flake_reset(&sn->flakes[i], w, h, 1);
    return sn;
}

static void snow_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    SnowState *sn = (SnowState *)ptr;
    float *np = (float *)calloc((size_t)w, sizeof(float));
    if (!np) return;
    int cw = sn->w < w ? sn->w : w;
    memcpy(np, sn->pile, (size_t)cw * sizeof(float));
    free(sn->pile);
    sn->pile = np;
    sn->w = w; sn->h = h;
    for (int i = 0; i < MAX_FLAKES; i++) {
        if (sn->flakes[i].x >= (float)w) sn->flakes[i].x = rand_range(0.0f, (float)w);
        if (sn->flakes[i].y >= (float)h) flake_reset(&sn->flakes[i], w, h, 0);
    }
}

static void snow_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    SnowState *sn = (SnowState *)ptr;
    memset(sn->pile, 0, (size_t)sn->w * sizeof(float));
    sn->full_timer = 0.0f;
}

static void snow_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    SnowState *sn = (SnowState *)ptr;
    for (int i = 0; i < MAX_FLAKES; i++) flake_reset(&sn->flakes[i], sn->w, sn->h, 1);
}

static void snow_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)drag; (void)cfg;
    if (release) return;
    SnowState *sn = (SnowState *)ptr;
    for (int i = 0; i < 8; i++) {
        int idx = rand() % MAX_FLAKES;
        sn->flakes[idx].x = clamp_f((float)x + rand_range(-4.0f, 4.0f), 0.0f, (float)(sn->w - 1));
        sn->flakes[idx].y = clamp_f((float)y + rand_range(-2.0f, 1.0f), 0.0f, (float)(sn->h - 1));
    }
}

static void snow_update(void *ptr, double dt, const Config *cfg) {
    SnowState *sn = (SnowState *)ptr;
    float s = (float)(dt * cfg->speed);
    sn->time += s;
    int count = clamp_i(cfg->size * 34, 24, MAX_FLAKES);

    /* Wait 10 real-time seconds after the entire terminal is 100% filled, then auto-clear */
    int all_full = (sn->w > 0 && sn->h > 0);
    for (int x = 0; x < sn->w; x++) {
        if (sn->pile[x] < (float)sn->h) {
            all_full = 0;
            break;
        }
    }
    if (all_full) {
        sn->full_timer += (float)dt;
        if (sn->full_timer >= 10.0f) {
            memset(sn->pile, 0, (size_t)sn->w * sizeof(float));
            sn->full_timer = 0.0f;
            for (int i = 0; i < MAX_FLAKES; i++) {
                flake_reset(&sn->flakes[i], sn->w, sn->h, 0);
            }
        }
        return;
    }
    sn->full_timer = 0.0f;

    for (int i = 0; i < count; i++) {
        Flake *f = &sn->flakes[i];
        float prev_x = f->x;
        float prev_y = f->y;
        float wind = sinf(sn->time * 0.7f + f->phase) * 2.2f + sinf(sn->time * 0.25f) * 1.4f;
        f->x += wind * s;
        f->y += f->vy * s;
        if (f->x < 0.0f) f->x += (float)sn->w;
        if (f->x >= (float)sn->w) f->x -= (float)sn->w;

        int ix = clamp_i((int)f->x, 0, sn->w - 1);
        float ground_y = (float)sn->h - sn->pile[ix];
        if (f->y >= ground_y) {
            /* If the flake drifted sideways into the wall of a taller drift instead of
             * landing from above, slide down from its previous column so it never
             * builds a feedback-loop pillar straight to the ceiling. */
            int tx = (prev_y >= ground_y) ? clamp_i((int)prev_x, 0, sn->w - 1) : ix;

            /* Roll the newly landing flake downhill (angle of repose) without ever
             * lowering or compacting existing snow. */
            for (;;) {
                float cur = sn->pile[tx];
                int next = tx;
                float best = cur;
                int has_l = (tx > 0 && sn->pile[tx - 1] + 0.5f < best);
                int has_r = (tx + 1 < sn->w && sn->pile[tx + 1] + 0.5f < best);
                if (has_l && has_r) {
                    if (sn->pile[tx - 1] < sn->pile[tx + 1]) {
                        next = tx - 1;
                    } else if (sn->pile[tx + 1] < sn->pile[tx - 1]) {
                        next = tx + 1;
                    } else {
                        next = (rand() & 1) ? tx - 1 : tx + 1;
                    }
                } else if (has_l) {
                    next = tx - 1;
                } else if (has_r) {
                    next = tx + 1;
                }
                if (next == tx) break;
                tx = next;
            }

            if (sn->pile[tx] < (float)sn->h) {
                sn->pile[tx] += 0.25f; /* visible ▂ immediately on first flake */
                if (sn->pile[tx] > (float)sn->h) sn->pile[tx] = (float)sn->h;
            }
            flake_reset(f, sn->w, sn->h, 0);
        }
    }
}

static void snow_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    static const char *const BARS[8] = {
        "\xE2\x96\x81", "\xE2\x96\x82", "\xE2\x96\x83", "\xE2\x96\x84",
        "\xE2\x96\x85", "\xE2\x96\x86", "\xE2\x96\x87", "\xE2\x96\x88"
    };
    const SnowState *sn = (const SnowState *)ptr;
    clear_frame(c, cfg);

    /* Draw falling flakes FIRST, strictly above any snowbank cells so flakes
     * never overwrite or flicker the partial-height ground bar! */
    int count = clamp_i(cfg->size * 34, 24, MAX_FLAKES);
    for (int i = 0; i < count; i++) {
        const Flake *f = &sn->flakes[i];
        int x = (int)f->x;
        int y = (int)f->y;
        if (x < 0 || x >= c->width || x >= sn->w || y < 0 || y >= view_h) continue;

        int bank_rows = (int)ceilf(sn->pile[x] - 0.001f);
        if (y >= view_h - bank_rows) continue;

        const char *g = (f->kind == 0) ? "*" : (f->kind == 1 ? "+" : G_DOT);
        ThemeStyle st = sample_style(cfg, f->kind == 0 ? 0.95f : (f->kind == 1 ? 0.65f : 0.35f));
        canvas_put_utf8(c, x, y, g, st.fg, f->kind == 0 ? CELL_ATTR_BOLD : (f->kind == 2 ? CELL_ATTR_DIM : CELL_ATTR_NONE));
    }

    /* Draw accumulated snowbanks cleanly on top with stable 1/8 quantization */
    ThemeStyle bank_hi = sample_style(cfg, 0.92f);
    ThemeStyle bank_lo = sample_style(cfg, 0.55f);
    for (int x = 0; x < c->width && x < sn->w; x++) {
        int eighths = (int)floorf(sn->pile[x] * 8.0f + 0.001f);
        if (eighths <= 0) continue;
        int full = eighths / 8;
        int rem = eighths % 8;
        for (int k = 0; k < full && k < view_h; k++) {
            int y = view_h - 1 - k;
            int is_top = (rem == 0 && k == full - 1);
            canvas_put_utf8(c, x, y, G_FULL, is_top ? bank_hi.fg : bank_lo.fg,
                            is_top ? CELL_ATTR_BOLD : CELL_ATTR_NONE);
        }
        int partial_y = view_h - 1 - full;
        if (rem > 0 && partial_y >= 0) {
            canvas_put_utf8(c, x, partial_y, BARS[rem - 1], bank_hi.fg, CELL_ATTR_NONE);
        }
    }
}

static void snow_free(void *ptr) {
    SnowState *sn = (SnowState *)ptr;
    free(sn->pile); free(sn);
}

/* ============================================================================
 * 16. SAND - 2x4 Braille sub-cell falling-sand automata forming silky dunes
 * ============================================================================ */

typedef struct {
    int pw, ph; /* virtual Braille pixel grid = w*2 x h*4 */
    uint8_t *occ;
    float *hue;
    float emitter_t;
    float acc;
    BrailleBuf buf;
} SandState;

static void *sand_create(int w, int h, const Config *cfg) {
    (void)cfg;
    SandState *sd = (SandState *)calloc(1, sizeof(*sd));
    if (!sd) return NULL;
    sd->pw = w * 2; sd->ph = h * 4;
    size_t n = (size_t)sd->pw * (size_t)sd->ph;
    sd->occ = (uint8_t *)calloc(n, 1);
    sd->hue = (float *)calloc(n, sizeof(float));
    if (!sd->occ || !sd->hue) { free(sd->occ); free(sd->hue); free(sd); return NULL; }
    braille_ensure(&sd->buf, w, h);
    return sd;
}

static void sand_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    SandState *sd = (SandState *)ptr;
    int pw = w * 2, ph = h * 4;
    size_t n = (size_t)pw * (size_t)ph;
    uint8_t *no = (uint8_t *)calloc(n, 1);
    float *nh = (float *)calloc(n, sizeof(float));
    if (!no || !nh) { free(no); free(nh); return; }
    /* Preserve dunes anchored at the bottom */
    int cpw = sd->pw < pw ? sd->pw : pw;
    int cph = sd->ph < ph ? sd->ph : ph;
    for (int k = 0; k < cph; k++) {
        int dy = ph - 1 - k;
        int sy = sd->ph - 1 - k;
        memcpy(no + (size_t)dy * (size_t)pw, sd->occ + (size_t)sy * (size_t)sd->pw, (size_t)cpw);
        memcpy(nh + (size_t)dy * (size_t)pw, sd->hue + (size_t)sy * (size_t)sd->pw, (size_t)cpw * sizeof(float));
    }
    free(sd->occ); free(sd->hue);
    sd->occ = no; sd->hue = nh;
    sd->pw = pw; sd->ph = ph;
    braille_ensure(&sd->buf, w, h);
}

static void sand_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    SandState *sd = (SandState *)ptr;
    memset(sd->occ, 0, (size_t)sd->pw * (size_t)sd->ph);
}

static void sand_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    SandState *sd = (SandState *)ptr;
    sd->emitter_t += rand_range(0.8f, 3.2f);
}

static void sand_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)drag; (void)cfg;
    if (release) return;
    SandState *sd = (SandState *)ptr;
    int cx = x * 2, cy = y * 4;
    float h = 0.25f + 0.72f * (0.5f + 0.5f * sinf(sd->emitter_t * 0.45f));
    for (int dy = -3; dy <= 3; dy++) {
        for (int dx = -3; dx <= 3; dx++) {
            int px = cx + dx, py = cy + dy;
            if (px < 0 || px >= sd->pw || py < 0 || py >= sd->ph) continue;
            size_t idx = (size_t)py * (size_t)sd->pw + (size_t)px;
            if (btn == 2) {
                sd->occ[idx] = 0;
            } else if (rand01() < 0.7f) {
                sd->occ[idx] = 1;
                sd->hue[idx] = clamp_f(h + rand_range(-0.06f, 0.06f), 0.15f, 1.0f);
            }
        }
    }
}

static void sand_step(SandState *sd, int size_opt) {
    int w = sd->pw, h = sd->ph;
    if (w < 1 || h < 2) return;

    int spouts = clamp_i((size_opt + 1) / 2, 1, 5);
    float grain_hue = 0.20f + 0.78f * (0.5f + 0.5f * sinf(sd->emitter_t * 0.18f));
    for (int s = 0; s < spouts; s++) {
        float phase = sd->emitter_t * (0.42f + 0.16f * (float)s) + (float)s * 2.1f;
        int ex = clamp_i((int)((0.5f + 0.42f * sinf(phase)) * (float)w), 0, w - 1);
        for (int dx = -2; dx <= 2; dx++) {
            int px = ex + dx;
            if (px >= 0 && px < w && rand01() < 0.55f && !sd->occ[px]) {
                sd->occ[px] = 1;
                sd->hue[px] = clamp_f(grain_hue + rand_range(-0.06f, 0.06f), 0.12f, 1.0f);
            }
        }
    }

    for (int y = h - 2; y >= 0; y--) {
        int left_first = rand() & 1;
        for (int xi = 0; xi < w; xi++) {
            int x = left_first ? xi : (w - 1 - xi);
            size_t idx = (size_t)y * (size_t)w + (size_t)x;
            if (!sd->occ[idx]) continue;
            size_t below = (size_t)(y + 1) * (size_t)w + (size_t)x;
            if (!sd->occ[below]) {
                sd->occ[below] = 1; sd->hue[below] = sd->hue[idx]; sd->occ[idx] = 0;
                continue;
            }
            int d0 = (rand() & 1) ? -1 : 1;
            int d1 = -d0;
            int nx0 = x + d0, nx1 = x + d1;
            if (nx0 >= 0 && nx0 < w && !sd->occ[(size_t)(y + 1) * (size_t)w + (size_t)nx0]) {
                size_t dst = (size_t)(y + 1) * (size_t)w + (size_t)nx0;
                sd->occ[dst] = 1; sd->hue[dst] = sd->hue[idx]; sd->occ[idx] = 0;
            } else if (nx1 >= 0 && nx1 < w && !sd->occ[(size_t)(y + 1) * (size_t)w + (size_t)nx1]) {
                size_t dst = (size_t)(y + 1) * (size_t)w + (size_t)nx1;
                sd->occ[dst] = 1; sd->hue[dst] = sd->hue[idx]; sd->occ[idx] = 0;
            }
        }
    }

    int filled = 0;
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) filled += sd->occ[i];
    if (filled > (int)(n * 65 / 100)) {
        memset(sd->occ, 0, n);
    }
}

static void sand_update(void *ptr, double dt, const Config *cfg) {
    SandState *sd = (SandState *)ptr;
    sd->emitter_t += (float)(dt * cfg->speed);
    sd->acc += (float)(dt * 52.0 * cfg->speed);
    int steps = (int)sd->acc;
    if (steps > 6) steps = 6;
    sd->acc -= (float)steps;
    for (int i = 0; i < steps; i++) sand_step(sd, cfg->size);
}

static void sand_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    SandState *sd = (SandState *)ptr;
    clear_frame(c, cfg);
    if (!braille_ensure(&sd->buf, c->width, view_h)) return;
    braille_clear(&sd->buf);

    int max_py = sd->buf.ph < sd->ph ? sd->buf.ph : sd->ph;
    int max_px = sd->buf.pw < sd->pw ? sd->buf.pw : sd->pw;
    for (int py = 0; py < max_py; py++) {
        size_t row = (size_t)py * (size_t)sd->pw;
        for (int px = 0; px < max_px; px++) {
            size_t idx = row + (size_t)px;
            if (!sd->occ[idx]) continue;
            braille_set(&sd->buf, px, py, sd->hue[idx]);
        }
    }
    braille_blit(&sd->buf, c, view_h, cfg);
}

static void sand_free(void *ptr) {
    SandState *sd = (SandState *)ptr;
    free(sd->occ); free(sd->hue);
    braille_free(&sd->buf);
    free(sd);
}

/* ============================================================================
 * 17. CUBE - Spinning 3D wireframe cube in aspect-corrected Unicode Braille
 * ============================================================================ */

typedef struct {
    float rx, ry, rz;
    int last_mx, last_my;
    BrailleBuf buf;
} CubeState;

static void *cube_create(int w, int h, const Config *cfg) {
    (void)cfg;
    CubeState *cb = (CubeState *)calloc(1, sizeof(*cb));
    if (cb) braille_ensure(&cb->buf, w, h);
    return cb;
}

static void cube_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    braille_ensure(&((CubeState *)ptr)->buf, w, h);
}

static void cube_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    CubeState *cb = (CubeState *)ptr;
    cb->rx = rand_range(0.0f, 6.28f);
    cb->ry = rand_range(0.0f, 6.28f);
    cb->rz = rand_range(0.0f, 6.28f);
}

static void cube_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)btn; (void)cfg;
    if (release) return;
    CubeState *cb = (CubeState *)ptr;
    if (drag) {
        cb->ry += (float)(x - cb->last_mx) * 0.08f;
        cb->rx += (float)(y - cb->last_my) * 0.08f;
    }
    cb->last_mx = x; cb->last_my = y;
}

static void cube_update(void *ptr, double dt, const Config *cfg) {
    CubeState *cb = (CubeState *)ptr;
    float s = (float)(dt * cfg->speed);
    cb->rx += 0.95f * s;
    cb->ry += 1.25f * s;
    cb->rz += 0.42f * s;
}

static void cube_project(float vx, float vy, float vz,
                         float cx_a, float sx_a, float cy_a, float sy_a, float cz_a, float sz_a,
                         float scale, float asp_b, float ox, float oy, int *px, int *py, float *depth) {
    float y1 = vy * cx_a - vz * sx_a;
    float z1 = vy * sx_a + vz * cx_a;
    float x2 = vx * cy_a + z1 * sy_a;
    float z2 = -vx * sy_a + z1 * cy_a;
    float x3 = x2 * cz_a - y1 * sz_a;
    float y3 = x2 * sz_a + y1 * cz_a;

    float dist = 3.8f + z2;
    float inv = 1.0f / (dist > 0.5f ? dist : 0.5f);
    *px = (int)(ox + x3 * scale * inv);
    *py = (int)(oy - y3 * scale * asp_b * inv);
    *depth = clamp_f(1.0f - (z2 + 1.8f) / 3.6f, 0.18f, 1.0f);
}

static void cube_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    static const float VERTS[8][3] = {
        {-1,-1,-1}, { 1,-1,-1}, { 1, 1,-1}, {-1, 1,-1},
        {-1,-1, 1}, { 1,-1, 1}, { 1, 1, 1}, {-1, 1, 1},
    };
    static const int EDGES[12][2] = {
        {0,1},{1,2},{2,3},{3,0},
        {4,5},{5,6},{6,7},{7,4},
        {0,4},{1,5},{2,6},{3,7},
    };
    CubeState *cb = (CubeState *)ptr;
    clear_frame(c, cfg);
    if (!braille_ensure(&cb->buf, c->width, view_h)) return;
    braille_clear(&cb->buf);

    float cx_a = cosf(cb->rx), sx_a = sinf(cb->rx);
    float cy_a = cosf(cb->ry), sy_a = sinf(cb->ry);
    float cz_a = cosf(cb->rz), sz_a = sinf(cb->rz);

    float asp_b = (c->cell_aspect > 0.1f) ? (c->cell_aspect * 2.0f) : 1.0f;
    float min_dim = fminf((float)cb->buf.pw, (float)cb->buf.ph / asp_b);
    float scale = min_dim * (0.95f + (float)clamp_i(cfg->size, 1, 12) * 0.12f);
    float ox = (float)cb->buf.pw * 0.5f;
    float oy = (float)cb->buf.ph * 0.5f;

    int px[8], py[8];
    float dp[8];
    for (int i = 0; i < 8; i++) {
        cube_project(VERTS[i][0], VERTS[i][1], VERTS[i][2],
                     cx_a, sx_a, cy_a, sy_a, cz_a, sz_a,
                     scale, asp_b, ox, oy, &px[i], &py[i], &dp[i]);
    }
    for (int e = 0; e < 12; e++) {
        int a = EDGES[e][0], b = EDGES[e][1];
        braille_line(&cb->buf, px[a], py[a], px[b], py[b], dp[a], dp[b]);
    }

    float icx = cosf(-cb->rx * 1.4f), isx = sinf(-cb->rx * 1.4f);
    float icy = cosf(-cb->ry * 1.1f), isy = sinf(-cb->ry * 1.1f);
    int ipx[8], ipy[8];
    float idp[8];
    for (int i = 0; i < 8; i++) {
        cube_project(VERTS[i][0] * 0.48f, VERTS[i][1] * 0.48f, VERTS[i][2] * 0.48f,
                     icx, isx, icy, isy, cz_a, sz_a,
                     scale, asp_b, ox, oy, &ipx[i], &ipy[i], &idp[i]);
    }
    for (int e = 0; e < 12; e++) {
        int a = EDGES[e][0], b = EDGES[e][1];
        braille_line(&cb->buf, ipx[a], ipy[a], ipx[b], ipy[b], idp[a] * 0.65f, idp[b] * 0.65f);
    }

    braille_blit(&cb->buf, c, view_h, cfg);
}

static void cube_free(void *ptr) {
    CubeState *cb = (CubeState *)ptr;
    braille_free(&cb->buf);
    free(cb);
}

/* ============================================================================
 * 18. ATTRACTOR - Rotating 3D Lorenz chaotic attractor in Unicode Braille
 * ============================================================================ */

#define ATTR_POINTS 900

typedef struct {
    float pts[ATTR_POINTS][3];
    int head, count;
    float x, y, z, angle, acc;
    int last_mx;
    BrailleBuf buf;
} AttractorState;

static void attr_reset(AttractorState *at) {
    at->x = 0.1f + rand_range(-0.05f, 0.05f);
    at->y = rand_range(-0.05f, 0.05f);
    at->z = rand_range(-0.05f, 0.05f);
    at->head = 0; at->count = 0;
    const float h = 0.008f;
    for (int i = 0; i < 240; i++) {
        float dx = 10.0f * (at->y - at->x);
        float dy = at->x * (28.0f - at->z) - at->y;
        float dz = at->x * at->y - (8.0f / 3.0f) * at->z;
        at->x += dx * h; at->y += dy * h; at->z += dz * h;
        at->pts[at->head][0] = at->x;
        at->pts[at->head][1] = at->y;
        at->pts[at->head][2] = at->z - 25.0f;
        at->head = (at->head + 1) % ATTR_POINTS;
        if (at->count < ATTR_POINTS) at->count++;
    }
}

static void *attr_create(int w, int h, const Config *cfg) {
    (void)cfg;
    AttractorState *at = (AttractorState *)calloc(1, sizeof(*at));
    if (!at) return NULL;
    braille_ensure(&at->buf, w, h);
    attr_reset(at);
    return at;
}

static void attr_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    braille_ensure(&((AttractorState *)ptr)->buf, w, h);
}

static void attr_clear(void *ptr, const Config *cfg) {
    (void)cfg;
    attr_reset((AttractorState *)ptr);
}

static void attr_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    AttractorState *at = (AttractorState *)ptr;
    at->angle += rand_range(0.6f, 2.2f);
    attr_reset(at);
}

static void attr_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)y; (void)btn; (void)cfg;
    if (release) return;
    AttractorState *at = (AttractorState *)ptr;
    if (drag) at->angle += (float)(x - at->last_mx) * 0.07f;
    at->last_mx = x;
}

static void attr_update(void *ptr, double dt, const Config *cfg) {
    AttractorState *at = (AttractorState *)ptr;
    at->angle += (float)(dt * 0.35 * cfg->speed);
    at->acc += (float)(dt * 120.0 * cfg->speed);
    int steps = (int)at->acc;
    if (steps > 10) steps = 10;
    at->acc -= (float)steps;

    const float h = 0.008f;
    for (int i = 0; i < steps; i++) {
        float dx = 10.0f * (at->y - at->x);
        float dy = at->x * (28.0f - at->z) - at->y;
        float dz = at->x * at->y - (8.0f / 3.0f) * at->z;
        at->x += dx * h; at->y += dy * h; at->z += dz * h;
        at->pts[at->head][0] = at->x;
        at->pts[at->head][1] = at->y;
        at->pts[at->head][2] = at->z - 25.0f;
        at->head = (at->head + 1) % ATTR_POINTS;
        if (at->count < ATTR_POINTS) at->count++;
    }
}

static void attr_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    AttractorState *at = (AttractorState *)ptr;
    clear_frame(c, cfg);
    if (!braille_ensure(&at->buf, c->width, view_h)) return;
    braille_clear(&at->buf);

    float ca = cosf(at->angle), sa = sinf(at->angle);
    float asp_b = (c->cell_aspect > 0.1f) ? (c->cell_aspect * 2.0f) : 1.0f;
    float min_dim = fminf((float)at->buf.pw, (float)at->buf.ph / asp_b);
    float scale = (min_dim / 52.0f) * (0.68f + (float)clamp_i(cfg->size, 1, 12) * 0.08f);
    float ox = (float)at->buf.pw * 0.5f;
    float oy = (float)at->buf.ph * 0.52f;

    int prev_x = 0, prev_y = 0;
    for (int i = 0; i < at->count; i++) {
        int idx = (at->head - at->count + i + ATTR_POINTS) % ATTR_POINTS;
        float rx = at->pts[idx][0] * ca - at->pts[idx][1] * sa;
        float ry = at->pts[idx][2];
        int sx = (int)(ox + rx * scale);
        int sy = (int)(oy - ry * scale * asp_b);
        float t = (float)(i + 1) / (float)(at->count > 0 ? at->count : 1);
        if (i > 0) braille_line(&at->buf, prev_x, prev_y, sx, sy, t * 0.9f, t);
        else       braille_set(&at->buf, sx, sy, t);
        prev_x = sx; prev_y = sy;
    }

    braille_blit(&at->buf, c, view_h, cfg);
}

static void attr_free(void *ptr) {
    AttractorState *at = (AttractorState *)ptr;
    braille_free(&at->buf);
    free(at);
}

/* ============================================================================
 * 19. CLOCK - Scalable live clock with selectable ambient background
 * ============================================================================ */

#define CLOCK_PARTICLES 100

typedef struct {
    float x, y, z, vy, phase;
} ClockParticle;

typedef struct {
    ClockParticle pts[CLOCK_PARTICLES];
    float time;
    int is_24h;
    int bg_mode; /* 0=snow, 1=rain, 2=starfield, 3=clean */
    int w, h;
} ClockState;

static const uint8_t FONT_5X7[12][7] = {
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E},
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F},
    {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E},
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
    {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E},
    {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C},
    {0x00,0x04,0x04,0x00,0x04,0x04,0x00},
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00},
};

static void clock_init_pts(ClockState *cs) {
    for (int i = 0; i < CLOCK_PARTICLES; i++) {
        cs->pts[i].x = rand_range(0.0f, (float)cs->w);
        cs->pts[i].y = rand_range(0.0f, (float)cs->h);
        cs->pts[i].z = rand_range(0.15f, 1.0f);
        cs->pts[i].vy = rand_range(1.6f, 5.2f);
        cs->pts[i].phase = rand_range(0.0f, 6.28f);
    }
}

static void *clock_create(int w, int h, const Config *cfg) {
    (void)cfg;
    ClockState *cs = (ClockState *)calloc(1, sizeof(*cs));
    if (!cs) return NULL;
    cs->w = w; cs->h = h;
    cs->is_24h = 1;
    cs->bg_mode = 0;
    clock_init_pts(cs);
    return cs;
}

static void clock_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    ClockState *cs = (ClockState *)ptr;
    cs->w = w; cs->h = h;
    clock_init_pts(cs);
}

static void clock_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    ClockState *cs = (ClockState *)ptr;
    cs->bg_mode = (cs->bg_mode + 1) % 4;
}

static void clock_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)x; (void)y; (void)btn; (void)cfg;
    if (release || drag) return;
    ClockState *cs = (ClockState *)ptr;
    cs->is_24h = !cs->is_24h;
}

static void clock_update(void *ptr, double dt, const Config *cfg) {
    ClockState *cs = (ClockState *)ptr;
    float s = (float)(dt * cfg->speed);
    cs->time += s;
    for (int i = 0; i < CLOCK_PARTICLES; i++) {
        ClockParticle *p = &cs->pts[i];
        if (cs->bg_mode == 0) { /* snow */
            p->x += sinf(cs->time * 0.6f + p->phase) * 1.4f * s;
            p->y += p->vy * s;
        } else if (cs->bg_mode == 1) { /* rain */
            p->y += p->vy * 3.0f * s;
        } else if (cs->bg_mode == 2) { /* starfield */
            p->z -= 0.35f * s;
            if (p->z <= 0.05f) {
                p->x = rand_range(-1.0f, 1.0f);
                p->y = rand_range(-1.0f, 1.0f);
                p->z = 1.0f;
            }
            continue;
        }
        if (p->x < 0.0f) p->x += (float)cs->w;
        if (p->x >= (float)cs->w) p->x -= (float)cs->w;
        if (p->y >= (float)cs->h) {
            p->y = -1.0f;
            p->x = rand_range(0.0f, (float)cs->w);
        }
    }
}

static void clock_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    const ClockState *cs = (const ClockState *)ptr;
    clear_frame(c, cfg);

    if (cs->bg_mode != 3) {
        ThemeStyle bg_st = sample_style(cfg, 0.28f);
        for (int i = 0; i < CLOCK_PARTICLES; i++) {
            const ClockParticle *p = &cs->pts[i];
            int x, y;
            const char *g = G_DOT;
            if (cs->bg_mode == 2) {
                float nx = (p->x > 1.0f || p->x < -1.0f) ? (p->x / (float)(cs->w > 0 ? cs->w : 1) * 2.0f - 1.0f) : p->x;
                float ny = (p->y > 1.0f || p->y < -1.0f) ? (p->y / (float)(cs->h > 0 ? cs->h : 1) * 2.0f - 1.0f) : p->y;
                x = (int)((float)c->width * 0.5f + (nx / p->z) * (float)c->width * 0.45f);
                y = (int)((float)view_h * 0.5f + (ny / p->z) * (float)view_h * 0.45f);
                g = (p->z < 0.35f) ? "+" : G_DOT;
            } else {
                x = (int)p->x; y = (int)p->y;
                if (cs->bg_mode == 1) g = "|";
            }
            if (x >= 0 && x < c->width && y >= 0 && y < view_h) {
                canvas_put_utf8(c, x, y, g, bg_st.fg, CELL_ATTR_DIM);
            }
        }
    }

    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);
    int hr = tm_info ? tm_info->tm_hour : 0;
    const char *ampm = "";
    if (!cs->is_24h) {
        ampm = (hr >= 12) ? "PM" : "AM";
        hr = hr % 12;
        if (hr == 0) hr = 12;
    }
    char tbuf[16];
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d",
             hr, tm_info ? tm_info->tm_min : 0, tm_info ? tm_info->tm_sec : 0);

    int show_colon = tm_info ? ((tm_info->tm_sec & 1) == 0) : 1;
    /* Scale 1 = compact text, 2 = 5x7 blocks, >=3 = 2x-wide bold blocks */
    int px_w = (cfg->size >= 3) ? 2 : 1;
    int total_w = 8 * (5 * px_w + px_w) - px_w;
    if (cfg->size <= 1 || total_w > c->width - 2 || view_h < 9) {
        int tx = (c->width - (int)strlen(tbuf)) / 2;
        int ty = view_h / 2;
        ThemeStyle st = sample_style(cfg, 0.85f);
        canvas_put_text(c, tx, ty, tbuf, st.fg, CELL_ATTR_BOLD);
        return;
    }

    int ox = (c->width - total_w) / 2;
    int oy = (view_h - 9) / 2;
    if (oy < 0) oy = 0;

    for (int ci = 0; ci < 8; ci++) {
        int gi = 11;
        if (tbuf[ci] >= '0' && tbuf[ci] <= '9') gi = tbuf[ci] - '0';
        else if (tbuf[ci] == ':') gi = show_colon ? 10 : 11;

        for (int row = 0; row < 7; row++) {
            ThemeStyle st = sample_style(cfg, 0.95f - (float)row * 0.08f);
            uint8_t bits = FONT_5X7[gi][row];
            for (int col = 0; col < 5; col++) {
                if (bits & (1u << (4 - col))) {
                    int y = oy + row;
                    if (y < 0 || y >= view_h) continue;
                    for (int k = 0; k < px_w; k++) {
                        int x = ox + ci * (6 * px_w) + col * px_w + k;
                        canvas_put_utf8(c, x, y, G_FULL, st.fg, CELL_ATTR_BOLD);
                    }
                }
            }
        }
    }

    if (tm_info && oy + 8 < view_h) {
        char dbuf[64];
        strftime(dbuf, sizeof(dbuf), "%A  %Y-%m-%d", tm_info);
        if (!cs->is_24h) {
            size_t len = strlen(dbuf);
            snprintf(dbuf + len, sizeof(dbuf) - len, "  %s", ampm);
        }
        int dx = (c->width - (int)strlen(dbuf)) / 2;
        ThemeStyle dst = sample_style(cfg, 0.55f);
        canvas_put_text(c, dx, oy + 8, dbuf, dst.fg, CELL_ATTR_DIM);
    }
}

static void clock_free(void *ptr) { free(ptr); }

/* ============================================================================
 * 20. MANDELBROT / JULIA - 2x4 Braille-dithered smooth zooming fractal
 * ============================================================================ */

typedef struct {
    double zoom_t;
    int zoom_dir;    /* +1 zooming in, -1 zooming out smoothly */
    int target_idx;
    int julia_mode;  /* r or click toggles real-time morphing Julia set */
    double julia_t;
    BrailleBuf buf;
} MandelbrotState;

static void *mandel_create(int w, int h, const Config *cfg) {
    (void)cfg;
    MandelbrotState *ms = (MandelbrotState *)calloc(1, sizeof(*ms));
    if (ms) { ms->zoom_dir = 1; braille_ensure(&ms->buf, w, h); }
    return ms;
}

static void mandel_resize(void *ptr, int w, int h, const Config *cfg) {
    (void)cfg;
    braille_ensure(&((MandelbrotState *)ptr)->buf, w, h);
}

static void mandel_randomize(void *ptr, const Config *cfg) {
    (void)cfg;
    MandelbrotState *ms = (MandelbrotState *)ptr;
    ms->julia_mode = !ms->julia_mode;
}

static void mandel_mouse(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg) {
    (void)x; (void)y; (void)btn; (void)cfg;
    if (release || drag) return;
    MandelbrotState *ms = (MandelbrotState *)ptr;
    ms->julia_mode = !ms->julia_mode;
}

static void mandel_update(void *ptr, double dt, const Config *cfg) {
    MandelbrotState *ms = (MandelbrotState *)ptr;
    if (ms->julia_mode) {
        ms->julia_t += dt * 0.45 * cfg->speed;
        return;
    }
    ms->zoom_t += (double)ms->zoom_dir * dt * 0.42 * cfg->speed;
    if (ms->zoom_t >= 12.5) {
        ms->zoom_t = 12.5;
        ms->zoom_dir = -1;
    } else if (ms->zoom_t <= 0.0) {
        ms->zoom_t = 0.0;
        ms->zoom_dir = 1;
        ms->target_idx = (ms->target_idx + 1) % 3;
    }
}

static float fractal_sample(double zr, double zi, double cr, double ci, int max_iter) {
    int iter = 0;
    while (zr * zr + zi * zi <= 4.0 && iter < max_iter) {
        double tmp = zr * zr - zi * zi + cr;
        zi = 2.0 * zr * zi + ci;
        zr = tmp;
        iter++;
    }
    if (iter >= max_iter) return 0.0f;
    double zn = sqrt(zr * zr + zi * zi);
    double smooth = (double)iter + 1.0 - log(log(zn > 1.0001 ? zn : 1.0001)) / log(2.0);
    return clamp_f((float)(smooth / (double)max_iter), 0.0f, 1.0f);
}

static void mandel_render(const void *ptr, Canvas *c, int view_h, const Config *cfg) {
    static const double TARGETS[3][2] = {
        { -0.743643887037151,  0.131825904205330 },
        { -0.10109636384562,   0.95628651080914  },
        { -1.7497591451303665, 0.000000003685138 },
    };
    MandelbrotState *ms = (MandelbrotState *)ptr;
    double tx = ms->julia_mode ? 0.0 : TARGETS[ms->target_idx][0];
    double ty = ms->julia_mode ? 0.0 : TARGETS[ms->target_idx][1];
    double scale = ms->julia_mode ? 1.8 : (2.8 / pow(2.2, ms->zoom_t));
    double jr = 0.7885 * cos(ms->julia_t);
    double ji = 0.7885 * sin(ms->julia_t);
    int max_iter = clamp_i(28 + cfg->size * 7 + (int)(ms->zoom_t * 8.0), 32, 160);
    double asp_b = (c->cell_aspect > 0.1f) ? (double)(c->cell_aspect * 2.0f) : 1.0;

    canvas_clear(c);
    if (!braille_ensure(&ms->buf, c->width, view_h)) return;
    braille_clear(&ms->buf);

    double pw = (double)ms->buf.pw, ph = (double)ms->buf.ph;
    double rx_scale = scale;
    double ry_scale = scale * (ph / (pw > 1.0 ? pw : 1.0)) / asp_b;

    for (int py = 0; py < ms->buf.ph; py++) {
        double yv = ty + ((double)py / ph - 0.5) * 2.0 * ry_scale;
        for (int px = 0; px < ms->buf.pw; px++) {
            double xv = tx + ((double)px / pw - 0.5) * 2.0 * rx_scale;
            float v = ms->julia_mode ? fractal_sample(xv, yv, jr, ji, max_iter)
                                     : fractal_sample(0.0, 0.0, xv, yv, max_iter);
            if (v <= 0.01f) continue;
            float banded = 0.5f + 0.5f * sinf(v * 20.0f);
            braille_dither_set(&ms->buf, px, py, 0.20f + 0.80f * banded, banded);
        }
    }
    braille_blit(&ms->buf, c, view_h, cfg);
}

static void mandel_free(void *ptr) {
    MandelbrotState *ms = (MandelbrotState *)ptr;
    braille_free(&ms->buf);
    free(ms);
}

/* ============================================================================
 * Mode Dispatch Table
 * ============================================================================ */

typedef struct {
    void *(*create)(int w, int h, const Config *cfg);
    void (*resize)(void *ptr, int w, int h, const Config *cfg);
    void (*clear)(void *ptr, const Config *cfg);
    void (*randomize)(void *ptr, const Config *cfg);
    void (*mouse)(void *ptr, int x, int y, int btn, int drag, int release, const Config *cfg);
    void (*update)(void *ptr, double dt, const Config *cfg);
    void (*render)(const void *ptr, Canvas *c, int view_h, const Config *cfg);
    void (*destroy)(void *ptr);
} ModeVTable;

static const ModeVTable MODE_VTABLES[MODE_COUNT] = {
    [MODE_SNAKE]      = { snake_create,  snake_resize,  snake_clear,  NULL,             snake_mouse,  snake_update,  snake_render,  snake_free  },
    [MODE_RANDOM]     = { random_create, random_resize, random_clear, random_randomize, random_mouse, random_update, random_render, random_free },
    [MODE_RAIN]       = { rain_create,   rain_resize,   rain_clear,   rain_randomize,   rain_mouse,   rain_update,   rain_render,   rain_free   },
    [MODE_BOUNCE]     = { bounce_create, bounce_resize, bounce_clear, bounce_randomize, bounce_mouse, bounce_update, bounce_render, bounce_free },
    [MODE_TRAIL]      = { trail_create,  trail_resize,  trail_clear,  trail_randomize,  trail_mouse,  trail_update,  trail_render,  trail_free  },
    [MODE_PLASMA]     = { plasma_create, plasma_resize, NULL,         plasma_randomize, plasma_mouse, plasma_update, plasma_render, plasma_free },
    [MODE_FIRE]       = { fire_create,   fire_resize,   fire_clear,   fire_randomize,   fire_mouse,   fire_update,   fire_render,   fire_free   },
    [MODE_STARFIELD]  = { star_create,   star_resize,   NULL,         star_randomize,   star_mouse,   star_update,   star_render,   star_free   },
    [MODE_LIFE]       = { life_create,   life_resize,   life_clear,   life_randomize,   life_mouse,   life_update,   life_render,   life_free   },
    [MODE_WAVE]       = { wave_create,   wave_resize,   NULL,         wave_randomize,   wave_mouse,   wave_update,   wave_render,   wave_free   },
    [MODE_FIREWORKS]  = { fw_create,     fw_resize,     fw_clear,     fw_randomize,     fw_mouse,     fw_update,     fw_render,     fw_free     },
    [MODE_DONUT]      = { donut_create,  donut_resize,  NULL,         donut_randomize,  donut_mouse,  donut_update,  donut_render,  donut_free  },
    [MODE_PIPES]      = { pipes_create,  pipes_resize,  pipes_clear,  pipes_randomize,  pipes_mouse,  pipes_update,  pipes_render,  pipes_free  },
    [MODE_BOIDS]      = { boids_create,  boids_resize,  NULL,         boids_randomize,  boids_mouse,  boids_update,  boids_render,  boids_free  },
    [MODE_SNOW]       = { snow_create,   snow_resize,   snow_clear,   snow_randomize,   snow_mouse,   snow_update,   snow_render,   snow_free   },
    [MODE_SAND]       = { sand_create,   sand_resize,   sand_clear,   sand_randomize,   sand_mouse,   sand_update,   sand_render,   sand_free   },
    [MODE_CUBE]       = { cube_create,   cube_resize,   NULL,         cube_randomize,   cube_mouse,   cube_update,   cube_render,   cube_free   },
    [MODE_ATTRACTOR]  = { attr_create,   attr_resize,   attr_clear,   attr_randomize,   attr_mouse,   attr_update,   attr_render,   attr_free   },
    [MODE_CLOCK]      = { clock_create,  clock_resize,  NULL,         clock_randomize,  clock_mouse,  clock_update,  clock_render,  clock_free  },
    [MODE_MANDELBROT] = { mandel_create, mandel_resize, NULL,         mandel_randomize, mandel_mouse, mandel_update, mandel_render, mandel_free },
};

int mode_init(ModeInstance *inst, ModeId id, int width, int height, const Config *cfg) {
    memset(inst, 0, sizeof(*inst));
    if (id < 0 || id >= MODE_COUNT) id = MODE_PLASMA;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    inst->id = id;
    inst->width = width;
    inst->height = height;
    inst->state = MODE_VTABLES[id].create(width, height, cfg);
    return inst->state != NULL;
}

void mode_resize(ModeInstance *inst, int width, int height, const Config *cfg) {
    if (!inst->state) return;
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    inst->width = width;
    inst->height = height;
    if (MODE_VTABLES[inst->id].resize) {
        MODE_VTABLES[inst->id].resize(inst->state, width, height, cfg);
    }
}

void mode_clear(ModeInstance *inst, const Config *cfg) {
    if (!inst->state) return;
    if (MODE_VTABLES[inst->id].clear) {
        MODE_VTABLES[inst->id].clear(inst->state, cfg);
    }
}

void mode_randomize(ModeInstance *inst, const Config *cfg) {
    if (!inst->state) return;
    if (MODE_VTABLES[inst->id].randomize) {
        MODE_VTABLES[inst->id].randomize(inst->state, cfg);
    }
}

void mode_on_mouse(ModeInstance *inst, int x, int y, int btn, int drag, int release, const Config *cfg) {
    if (!inst->state) return;
    if (MODE_VTABLES[inst->id].mouse) {
        MODE_VTABLES[inst->id].mouse(inst->state, x, y, btn, drag, release, cfg);
    }
}

void mode_update(ModeInstance *inst, double dt, const Config *cfg) {
    if (!inst->state) return;
    MODE_VTABLES[inst->id].update(inst->state, dt, cfg);
}

void mode_render(const ModeInstance *inst, Canvas *c, int view_h, const Config *cfg) {
    if (!inst->state) return;
    MODE_VTABLES[inst->id].render(inst->state, c, view_h, cfg);
}

void mode_free(ModeInstance *inst) {
    if (!inst->state) return;
    MODE_VTABLES[inst->id].destroy(inst->state);
    memset(inst, 0, sizeof(*inst));
}
