#include "term.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static struct termios g_orig_term;
static int g_term_active = 0;
static int g_mouse_enabled = 0;
static volatile sig_atomic_t g_should_quit = 0;
static volatile sig_atomic_t g_resized = 0;
static volatile sig_atomic_t g_suspended = 0;
static volatile sig_atomic_t g_continued = 0;

static void handle_quit_signal(int sig) {
    (void)sig;
    g_should_quit = 1;
}

static void handle_winch_signal(int sig) {
    (void)sig;
    g_resized = 1;
}

static void handle_tstp_signal(int sig) {
    (void)sig;
    g_suspended = 1;
}

static void handle_cont_signal(int sig) {
    (void)sig;
    g_continued = 1;
    g_resized = 1;
}

void term_install_signals(void) {
    struct sigaction sa_quit;
    memset(&sa_quit, 0, sizeof(sa_quit));
    sa_quit.sa_handler = handle_quit_signal;
    sigemptyset(&sa_quit.sa_mask);
    sigaction(SIGINT, &sa_quit, NULL);
    sigaction(SIGTERM, &sa_quit, NULL);
    sigaction(SIGHUP, &sa_quit, NULL);

    struct sigaction sa_winch;
    memset(&sa_winch, 0, sizeof(sa_winch));
    sa_winch.sa_handler = handle_winch_signal;
    sigemptyset(&sa_winch.sa_mask);
    sa_winch.sa_flags = SA_RESTART;
    sigaction(SIGWINCH, &sa_winch, NULL);

    struct sigaction sa_tstp;
    memset(&sa_tstp, 0, sizeof(sa_tstp));
    sa_tstp.sa_handler = handle_tstp_signal;
    sigemptyset(&sa_tstp.sa_mask);
    sigaction(SIGTSTP, &sa_tstp, NULL);

    struct sigaction sa_cont;
    memset(&sa_cont, 0, sizeof(sa_cont));
    sa_cont.sa_handler = handle_cont_signal;
    sigemptyset(&sa_cont.sa_mask);
    sa_cont.sa_flags = SA_RESTART;
    sigaction(SIGCONT, &sa_cont, NULL);
}

void term_write_all(const char *data, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(STDOUT_FILENO, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        written += (size_t)n;
    }
}

void term_set_mouse(int enable) {
    g_mouse_enabled = enable ? 1 : 0;
    if (!g_term_active || !isatty(STDOUT_FILENO)) return;
    if (g_mouse_enabled) {
        const char on[] = "\x1b[?1000h\x1b[?1002h\x1b[?1006h";
        term_write_all(on, sizeof(on) - 1);
    } else {
        const char off[] = "\x1b[?1006l\x1b[?1002l\x1b[?1000l";
        term_write_all(off, sizeof(off) - 1);
    }
}

static void apply_raw_mode(void) {
    if (!isatty(STDIN_FILENO)) return;
    struct termios raw = g_orig_term;
    raw.c_iflag &= (tcflag_t)~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= (tcflag_t)~(OPOST);
    raw.c_cflag |= (CS8);
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN);
    /* Keep ISIG enabled so Ctrl+C / Ctrl+Z raise signals cleanly. */
    raw.c_lflag |= ISIG;
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}

static void enter_screen_seq(void) {
    const char enter_seq[] = "\x1b[0m\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H";
    term_write_all(enter_seq, sizeof(enter_seq) - 1);
    if (g_mouse_enabled && isatty(STDOUT_FILENO)) {
        const char on[] = "\x1b[?1000h\x1b[?1002h\x1b[?1006h";
        term_write_all(on, sizeof(on) - 1);
    }
}

static void leave_screen_seq(void) {
    if (g_mouse_enabled && isatty(STDOUT_FILENO)) {
        const char off[] = "\x1b[?1006l\x1b[?1002l\x1b[?1000l";
        term_write_all(off, sizeof(off) - 1);
    }
    const char exit_seq[] = "\x1b[0m\x1b[?25h\x1b[?1049l";
    term_write_all(exit_seq, sizeof(exit_seq) - 1);
}

int term_enter(int enable_mouse) {
    if (g_term_active) return 1;
    g_mouse_enabled = enable_mouse ? 1 : 0;

    if (isatty(STDIN_FILENO)) {
        if (tcgetattr(STDIN_FILENO, &g_orig_term) != 0) {
            return 0;
        }
        apply_raw_mode();
    }

    enter_screen_seq();
    g_term_active = 1;
    atexit(term_restore);
    return 1;
}

void term_restore(void) {
    if (!g_term_active) return;
    g_term_active = 0;
    leave_screen_seq();
    if (isatty(STDIN_FILENO)) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_term);
    }
}

int term_handle_suspend(void) {
    if (!g_suspended) return 0;
    g_suspended = 0;
    g_continued = 0;

    /* Cleanly restore terminal before stopping process */
    leave_screen_seq();
    if (isatty(STDIN_FILENO)) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_orig_term);
    }

    signal(SIGTSTP, SIG_DFL);
    raise(SIGTSTP);

    /* Execution resumes here after SIGCONT (fg) */
    struct sigaction sa_tstp;
    memset(&sa_tstp, 0, sizeof(sa_tstp));
    sa_tstp.sa_handler = handle_tstp_signal;
    sigemptyset(&sa_tstp.sa_mask);
    sigaction(SIGTSTP, &sa_tstp, NULL);

    apply_raw_mode();
    enter_screen_seq();
    g_resized = 1;
    return 1;
}

int term_is_active(void) {
    return g_term_active;
}

int term_should_quit(void) {
    return g_should_quit != 0;
}

int term_consume_resize(void) {
    if (!g_resized) return 0;
    g_resized = 0;
    return 1;
}

TermSize term_get_size(void) {
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) != 0 || ws.ws_col == 0 || ws.ws_row == 0) {
        const char *cols = getenv("COLUMNS");
        const char *rows = getenv("LINES");
        ws.ws_col = cols ? (unsigned short)atoi(cols) : 80;
        ws.ws_row = rows ? (unsigned short)atoi(rows) : 24;
    }

    TermSize size;
    size.width = ws.ws_col > 0 ? ws.ws_col : 80;
    size.height = ws.ws_row > 0 ? ws.ws_row : 24;
    size.cell_aspect = 0.5f;

    if (ws.ws_xpixel > 0 && ws.ws_ypixel > 0 && size.width > 0 && size.height > 0) {
        float cw = (float)ws.ws_xpixel / (float)size.width;
        float ch = (float)ws.ws_ypixel / (float)size.height;
        if (cw > 2.0f && ch > 4.0f) {
            float asp = cw / ch;
            if (asp >= 0.30f && asp <= 0.85f) {
                size.cell_aspect = asp;
            }
        }
    }
    return size;
}

ColorMode term_detect_color_mode(void) {
    const char *ct = getenv("COLORTERM");
    if (ct && (strstr(ct, "truecolor") || strstr(ct, "24bit"))) {
        return COLOR_MODE_TRUECOLOR;
    }
    const char *term = getenv("TERM");
    if (term && strstr(term, "256color")) {
        return COLOR_MODE_256;
    }
    if (term && (strstr(term, "xterm") || strstr(term, "kitty") ||
                 strstr(term, "alacritty") || strstr(term, "wezterm") ||
                 strstr(term, "foot") || strstr(term, "ghostty") ||
                 strstr(term, "tmux"))) {
        return COLOR_MODE_TRUECOLOR;
    }
    return COLOR_MODE_ANSI16;
}

/* Parse xparsecolor "rgb:RRRR/GGGG/BBBB" or "rgb:RR/GG/BB" */
static int parse_osc_rgb(const char *p, RGB *out) {
    const char *rgb = strstr(p, "rgb:");
    if (!rgb) return 0;
    rgb += 4;

    unsigned int comps[3] = {0, 0, 0};
    int lens[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        unsigned int val = 0;
        int len = 0;
        while (*rgb && ((*rgb >= '0' && *rgb <= '9') ||
                        (*rgb >= 'a' && *rgb <= 'f') ||
                        (*rgb >= 'A' && *rgb <= 'F'))) {
            unsigned int d;
            if (*rgb >= '0' && *rgb <= '9') d = (unsigned int)(*rgb - '0');
            else if (*rgb >= 'a' && *rgb <= 'f') d = (unsigned int)(*rgb - 'a' + 10);
            else d = (unsigned int)(*rgb - 'A' + 10);
            val = (val << 4) | d;
            len++;
            rgb++;
        }
        if (len == 0 || len > 4) return 0;
        comps[i] = val;
        lens[i] = len;
        if (i < 2) {
            if (*rgb != '/') return 0;
            rgb++;
        }
    }

    uint8_t c8[3];
    for (int i = 0; i < 3; i++) {
        unsigned int maxv = (1u << (lens[i] * 4)) - 1u;
        c8[i] = (uint8_t)((comps[i] * 255u + maxv / 2u) / maxv);
    }
    *out = rgb_make(c8[0], c8[1], c8[2]);
    return 1;
}

int term_query_osc_palette(RGB ansi[16], RGB *fg_out, RGB *bg_out) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return 0;
    /* Skip inside dumb terminals */
    const char *term = getenv("TERM");
    if (!term || strcmp(term, "dumb") == 0) return 0;

    /* Query OSC 4;0..15, OSC 10 (fg), OSC 11 (bg), plus DA1 sentinel (\x1b[c) */
    char req[512];
    int len = 0;
    for (int i = 0; i < 16; i++) {
        len += snprintf(req + len, sizeof(req) - (size_t)len, "\x1b]4;%d;?\x1b\\", i);
    }
    len += snprintf(req + len, sizeof(req) - (size_t)len, "\x1b]10;?\x1b\\\x1b]11;?\x1b\\\x1b[c");
    term_write_all(req, (size_t)len);

    char resp[4096];
    size_t rlen = 0;
    double deadline = term_now_sec() + 0.045; /* 45ms max wait */

    while (term_now_sec() < deadline && rlen + 1 < sizeof(resp)) {
        double rem = deadline - term_now_sec();
        if (rem <= 0.0) break;
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(STDIN_FILENO, &rfds);
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = (suseconds_t)(rem * 1e6);
        int rv = select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv);
        if (rv <= 0) break;

        ssize_t n = read(STDIN_FILENO, resp + rlen, sizeof(resp) - 1 - rlen);
        if (n <= 0) break;
        rlen += (size_t)n;
        resp[rlen] = '\0';

        /* DA1 reply ends with 'c' after "\x1b[?" */
        const char *da = strstr(resp, "\x1b[?");
        if (da && strchr(da, 'c')) break;
    }

    if (rlen == 0) return 0;

    int got_ansi = 0;
    int got_fg = 0;
    int got_bg = 0;
    RGB tmp_fg = rgb_make(220, 224, 236);
    RGB tmp_bg = rgb_make(16, 18, 26);

    const char *p = resp;
    while ((p = strstr(p, "\x1b]")) != NULL) {
        p += 2;
        const char *end_bel = strchr(p, '\x07');
        const char *end_st = strstr(p, "\x1b\\");
        const char *end = end_bel;
        if (end_st && (!end || end_st < end)) end = end_st;
        if (!end) break;

        size_t seglen = (size_t)(end - p);
        char seg[128];
        if (seglen >= sizeof(seg)) seglen = sizeof(seg) - 1;
        memcpy(seg, p, seglen);
        seg[seglen] = '\0';

        if (strncmp(seg, "4;", 2) == 0) {
            char *semi = NULL;
            long idx = strtol(seg + 2, &semi, 10);
            if (semi && *semi == ';' && idx >= 0 && idx < 16) {
                RGB c;
                if (parse_osc_rgb(semi + 1, &c)) {
                    ansi[idx] = c;
                    got_ansi |= (1 << idx);
                }
            }
        } else if (strncmp(seg, "10;", 3) == 0) {
            if (parse_osc_rgb(seg + 3, &tmp_fg)) got_fg = 1;
        } else if (strncmp(seg, "11;", 3) == 0) {
            if (parse_osc_rgb(seg + 3, &tmp_bg)) got_bg = 1;
        }
        p = end + 1;
    }

    /* Require at least the 8 base ANSI colors (0..7) to enable OSC interpolation */
    if ((got_ansi & 0xFF) != 0xFF) return 0;

    /* Fill bright variants (8..15) if terminal only answered 0..7 */
    for (int i = 8; i < 16; i++) {
        if (!(got_ansi & (1 << i))) {
            ansi[i] = rgb_lerp(ansi[i - 8], rgb_make(255, 255, 255), 0.28f);
        }
    }
    if (fg_out) *fg_out = got_fg ? tmp_fg : ansi[7];
    if (bg_out) *bg_out = got_bg ? tmp_bg : ansi[0];
    return 1;
}

static int read_byte_nonblock(unsigned char *out) {
    ssize_t n = read(STDIN_FILENO, out, 1);
    return (n == 1) ? 1 : 0;
}

static int parse_sgr_mouse(KeyEvent *out) {
    char buf[48];
    int len = 0;
    unsigned char ch = 0;
    while (len < (int)sizeof(buf) - 1 && read_byte_nonblock(&ch)) {
        buf[len++] = (char)ch;
        if (ch == 'M' || ch == 'm') break;
    }
    buf[len] = '\0';
    if (len < 6 || (buf[len - 1] != 'M' && buf[len - 1] != 'm')) return 0;

    int b = 0, x = 0, y = 0;
    char kind = 0;
    if (sscanf(buf, "%d;%d;%d%c", &b, &x, &y, &kind) != 4) return 0;

    out->kind = KEY_MOUSE;
    out->mx = x > 0 ? x - 1 : 0;
    out->my = y > 0 ? y - 1 : 0;
    out->mrelease = (kind == 'm') ? 1 : 0;
    out->mdrag = (b & 32) ? 1 : 0;
    if (b >= 64) {
        out->mbtn = (b & 1) ? 65 : 64; /* 64=wheel up, 65=wheel down */
    } else {
        out->mbtn = b & 3; /* 0=left, 1=mid, 2=right */
    }
    return 1;
}

int term_poll_key(KeyEvent *out) {
    if (!out || !isatty(STDIN_FILENO)) return 0;

    unsigned char ch;
    if (!read_byte_nonblock(&ch)) return 0;

    memset(out, 0, sizeof(*out));
    out->kind = KEY_NONE;

    if (ch == '\x1b') {
        unsigned char seq1, seq2;
        if (!read_byte_nonblock(&seq1)) {
            out->kind = KEY_ESC;
            return 1;
        }
        if (seq1 == '[' && read_byte_nonblock(&seq2)) {
            if (seq2 == '<') {
                return parse_sgr_mouse(out);
            }
            switch (seq2) {
                case 'A': out->kind = KEY_UP;        return 1;
                case 'B': out->kind = KEY_DOWN;      return 1;
                case 'C': out->kind = KEY_RIGHT;     return 1;
                case 'D': out->kind = KEY_LEFT;      return 1;
                case 'Z': out->kind = KEY_SHIFT_TAB; return 1;
                default:
                    while (seq2 >= 0x20 && seq2 <= 0x3F) {
                        if (!read_byte_nonblock(&seq2)) break;
                    }
                    return 0;
            }
        }
        return 0;
    }

    if (ch == '\r' || ch == '\n') { out->kind = KEY_ENTER;     return 1; }
    if (ch == 127 || ch == 8)     { out->kind = KEY_BACKSPACE; return 1; }
    if (ch == '\t')               { out->kind = KEY_TAB;       return 1; }
    if (ch == 21)                 { out->kind = KEY_CTRL_U;    return 1; }
    if (ch == 23)                 { out->kind = KEY_CTRL_W;    return 1; }
    if (ch == 14)                 { out->kind = KEY_CTRL_N;    return 1; }
    if (ch == 16)                 { out->kind = KEY_CTRL_P;    return 1; }
    if (ch == 11)                 { out->kind = KEY_CTRL_K;    return 1; }

    if (ch >= 32 && ch <= 126) {
        out->kind = KEY_CHAR;
        out->ch = (char)ch;
        return 1;
    }
    return 0;
}

double term_now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

void term_sleep_sec(double seconds) {
    if (seconds <= 0.0) return;
    struct timespec req;
    req.tv_sec = (time_t)seconds;
    req.tv_nsec = (long)((seconds - (double)req.tv_sec) * 1e9);
    if (req.tv_nsec < 0) req.tv_nsec = 0;
    if (req.tv_nsec >= 1000000000L) {
        req.tv_sec += 1;
        req.tv_nsec -= 1000000000L;
    }
    nanosleep(&req, NULL);
}
