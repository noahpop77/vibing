#ifndef CANVAS_H
#define CANVAS_H

#include "palette.h"
#include "term.h"

#include <stddef.h>
#include <stdint.h>

enum {
    CELL_ATTR_NONE = 0,
    CELL_ATTR_BOLD = 1 << 0,
    CELL_ATTR_DIM  = 1 << 1,
};

typedef struct {
    char glyph[5];
    TermColor fg;
    uint8_t attr;
} Cell;

typedef struct {
    int width;
    int height;
    float cell_aspect; /* cell_width / cell_height */
    int force_full;
    ColorMode color_mode;
    Cell *curr;
    Cell *prev;
    char *out;
    size_t out_len;
    size_t out_cap;
} Canvas;

int canvas_init(Canvas *c, int width, int height, float cell_aspect, ColorMode color_mode);
int canvas_resize(Canvas *c, int width, int height, float cell_aspect);
void canvas_free(Canvas *c);
void canvas_invalidate(Canvas *c);

/* Always transparent terminal background */
void canvas_clear(Canvas *c);
void canvas_put_ascii(Canvas *c, int x, int y, char ch, TermColor fg, uint8_t attr);
void canvas_put_utf8(Canvas *c, int x, int y, const char *utf8, TermColor fg, uint8_t attr);
void canvas_put_text(Canvas *c, int x, int y, const char *text, TermColor fg, uint8_t attr);

/* Dissolve reveal mask for smooth mode transitions (progress 0..1). */
void canvas_apply_dissolve(Canvas *c, float progress, uint32_t seed);

void canvas_present(Canvas *c);

#endif
