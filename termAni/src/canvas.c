#include "canvas.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline int same_style(const Cell *a, const Cell *b) {
    return a->attr == b->attr && tc_eq(a->fg, b->fg);
}

static inline int cell_eq(const Cell *a, const Cell *b) {
    return same_style(a, b) && strcmp(a->glyph, b->glyph) == 0;
}

static void out_reserve(Canvas *c, size_t extra) {
    if (c->out_len + extra + 1 <= c->out_cap) return;
    size_t new_cap = c->out_cap ? c->out_cap * 2 : 16384;
    while (new_cap < c->out_len + extra + 1) {
        new_cap *= 2;
    }
    char *buf = (char *)realloc(c->out, new_cap);
    if (!buf) return;
    c->out = buf;
    c->out_cap = new_cap;
}

static void out_append(Canvas *c, const char *s, size_t n) {
    out_reserve(c, n);
    if (c->out_len + n + 1 > c->out_cap) return;
    memcpy(c->out + c->out_len, s, n);
    c->out_len += n;
}

static void out_printf(Canvas *c, const char *fmt, ...) {
    char tmp[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) {
        out_append(c, tmp, (size_t)n < sizeof(tmp) ? (size_t)n : sizeof(tmp) - 1);
    }
}

static Cell make_blank_cell(void) {
    Cell cell;
    cell.glyph[0] = ' ';
    cell.glyph[1] = '\0';
    cell.fg = tc_default();
    cell.attr = CELL_ATTR_NONE;
    return cell;
}

int canvas_init(Canvas *c, int width, int height, float cell_aspect, ColorMode color_mode) {
    memset(c, 0, sizeof(*c));
    c->color_mode = (color_mode == COLOR_MODE_AUTO) ? term_detect_color_mode() : color_mode;
    return canvas_resize(c, width, height, cell_aspect);
}

int canvas_resize(Canvas *c, int width, int height, float cell_aspect) {
    if (width < 1) width = 1;
    if (height < 1) height = 1;
    if (cell_aspect <= 0.1f) cell_aspect = 0.5f;

    size_t count = (size_t)width * (size_t)height;
    Cell *new_curr = (Cell *)malloc(sizeof(Cell) * count);
    Cell *new_prev = (Cell *)malloc(sizeof(Cell) * count);
    if (!new_curr || !new_prev) {
        free(new_curr);
        free(new_prev);
        return 0;
    }

    Cell blank = make_blank_cell();
    for (size_t i = 0; i < count; i++) {
        new_curr[i] = blank;
        new_prev[i] = blank;
    }

    free(c->curr);
    free(c->prev);
    c->curr = new_curr;
    c->prev = new_prev;
    c->width = width;
    c->height = height;
    c->cell_aspect = cell_aspect;
    c->force_full = 1;
    return 1;
}

void canvas_free(Canvas *c) {
    free(c->curr);
    free(c->prev);
    free(c->out);
    memset(c, 0, sizeof(*c));
}

void canvas_invalidate(Canvas *c) {
    c->force_full = 1;
}

void canvas_clear(Canvas *c) {
    if (!c->curr) return;
    Cell blank = make_blank_cell();
    size_t count = (size_t)c->width * (size_t)c->height;
    for (size_t i = 0; i < count; i++) {
        c->curr[i] = blank;
    }
}

static inline Cell *cell_at(Canvas *c, int x, int y) {
    if (!c->curr || x < 0 || y < 0 || x >= c->width || y >= c->height) return NULL;
    return &c->curr[(size_t)y * (size_t)c->width + (size_t)x];
}

void canvas_put_ascii(Canvas *c, int x, int y, char ch, TermColor fg, uint8_t attr) {
    Cell *cell = cell_at(c, x, y);
    if (!cell) return;
    cell->glyph[0] = (ch >= 32 && ch <= 126) ? ch : ' ';
    cell->glyph[1] = '\0';
    cell->fg = fg;
    cell->attr = attr;
}

void canvas_put_utf8(Canvas *c, int x, int y, const char *utf8, TermColor fg, uint8_t attr) {
    Cell *cell = cell_at(c, x, y);
    if (!cell || !utf8) return;
    size_t len = strlen(utf8);
    if (len == 0) {
        cell->glyph[0] = ' ';
        cell->glyph[1] = '\0';
    } else {
        if (len > 4) len = 4;
        memcpy(cell->glyph, utf8, len);
        cell->glyph[len] = '\0';
    }
    cell->fg = fg;
    cell->attr = attr;
}

void canvas_put_text(Canvas *c, int x, int y, const char *text, TermColor fg, uint8_t attr) {
    if (!text) return;
    for (int i = 0; text[i] != '\0'; i++) {
        canvas_put_ascii(c, x + i, y, text[i], fg, attr);
    }
}

void canvas_apply_dissolve(Canvas *c, float progress, uint32_t seed) {
    if (!c->curr || progress >= 1.0f) return;
    if (progress < 0.0f) progress = 0.0f;
    uint32_t threshold = (uint32_t)(progress * 65535.0f);
    Cell blank = make_blank_cell();
    size_t count = (size_t)c->width * (size_t)c->height;
    for (size_t i = 0; i < count; i++) {
        uint32_t h = (uint32_t)i ^ (seed * 2654435761u);
        h ^= h >> 16;
        h *= 0x7feb352du;
        h ^= h >> 15;
        if ((h & 0xFFFFu) > threshold) {
            c->curr[i] = blank;
        }
    }
}

static void emit_fg(Canvas *c, TermColor col) {
    if (col.kind == TC_DEFAULT) return;

    if (col.kind == TC_ANSI) {
        int code = (col.ansi < 8) ? (30 + col.ansi) : (90 + (col.ansi - 8));
        out_printf(c, ";%d", code);
        return;
    }

    RGB rgb = { col.r, col.g, col.b };
    if (c->color_mode == COLOR_MODE_TRUECOLOR) {
        out_printf(c, ";38;2;%u;%u;%u", rgb.r, rgb.g, rgb.b);
    } else if (c->color_mode == COLOR_MODE_256) {
        out_printf(c, ";38;5;%u", rgb_to_ansi256(rgb));
    } else {
        out_printf(c, ";%u", rgb_to_ansi16(rgb, 0));
    }
}

static void emit_style(Canvas *c, const Cell *cell) {
    out_append(c, "\x1b[0", 3);
    if (cell->attr & CELL_ATTR_BOLD) out_append(c, ";1", 2);
    if (cell->attr & CELL_ATTR_DIM)  out_append(c, ";2", 2);
    emit_fg(c, cell->fg);
    out_append(c, "m", 1);
}

void canvas_present(Canvas *c) {
    if (!c->curr || !c->prev) return;

    c->out_len = 0;
    out_append(c, "\x1b[?2026h", 8);

    int cursor_row = -1;
    int cursor_col = -1;
    int has_style = 0;
    Cell last_style;
    memset(&last_style, 0, sizeof(last_style));

    int any_change = c->force_full;
    for (int y = 0; y < c->height; y++) {
        size_t row_off = (size_t)y * (size_t)c->width;
        for (int x = 0; x < c->width; x++) {
            Cell *cur = &c->curr[row_off + (size_t)x];
            Cell *prv = &c->prev[row_off + (size_t)x];

            if (!c->force_full && cell_eq(cur, prv)) continue;
            any_change = 1;

            if (cursor_row != y || cursor_col != x) {
                out_printf(c, "\x1b[%d;%dH", y + 1, x + 1);
                cursor_row = y;
                cursor_col = x;
            }
            if (!has_style || !same_style(&last_style, cur)) {
                emit_style(c, cur);
                last_style = *cur;
                has_style = 1;
            }

            out_append(c, cur->glyph, strlen(cur->glyph));
            cursor_col++;
            *prv = *cur;
        }
    }

    if (!any_change) return;

    out_append(c, "\x1b[0m\x1b[?2026l", 12);
    c->force_full = 0;
    term_write_all(c->out, c->out_len);
}
