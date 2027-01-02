#ifndef TERM_H
#define TERM_H

#include "palette.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int width;
    int height;
    float cell_aspect; /* cell_width / cell_height, ~0.5 for typical monospace */
} TermSize;

typedef enum {
    KEY_NONE = 0,
    KEY_CHAR,
    KEY_ENTER,
    KEY_ESC,
    KEY_BACKSPACE,
    KEY_TAB,
    KEY_SHIFT_TAB,
    KEY_UP,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_CTRL_U,
    KEY_CTRL_W,
    KEY_CTRL_N,
    KEY_CTRL_P,
    KEY_CTRL_K,
    KEY_MOUSE,
} KeyKind;

typedef struct {
    KeyKind kind;
    char ch;       /* valid when kind == KEY_CHAR */
    int mx, my;    /* 0-based cell coords when kind == KEY_MOUSE */
    int mbtn;      /* 0=left, 1=mid, 2=right, 64=wheel_up, 65=wheel_down */
    int mdrag;     /* 1 if motion event */
    int mrelease;  /* 1 if button released */
} KeyEvent;

typedef enum {
    COLOR_MODE_AUTO = 0,
    COLOR_MODE_TRUECOLOR,
    COLOR_MODE_256,
    COLOR_MODE_ANSI16,
} ColorMode;

void term_install_signals(void);
int term_enter(int enable_mouse);
void term_restore(void);
int term_is_active(void);
void term_set_mouse(int enable);

int term_should_quit(void);
int term_consume_resize(void);
int term_handle_suspend(void); /* returns 1 if resumed from SIGTSTP */
TermSize term_get_size(void);
ColorMode term_detect_color_mode(void);

/* Query terminal's live ANSI 0..15 + default fg/bg via OSC 4/10/11 (short timeout). */
int term_query_osc_palette(RGB ansi[16], RGB *fg_out, RGB *bg_out);

int term_poll_key(KeyEvent *out);
void term_write_all(const char *data, size_t len);

double term_now_sec(void);
void term_sleep_sec(double seconds);

#endif
