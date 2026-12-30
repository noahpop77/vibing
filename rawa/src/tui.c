#if defined(__APPLE__)
#  define _DARWIN_C_SOURCE
#else
#  define _XOPEN_SOURCE 700
#  define _DEFAULT_SOURCE
#endif

#include "rawa.h"

#include <ctype.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* ---- Frame Buffer ---- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} fbuf_t;

static void fb_init(fbuf_t *b) { b->data = NULL; b->len = 0; b->cap = 0; }
static void fb_free(fbuf_t *b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }

static void fb_append(fbuf_t *b, const void *src, size_t n) {
    if (n == 0) return;
    if (n > SIZE_MAX - b->len - 1u) return;
    size_t need = b->len + n + 1u;
    if (need > b->cap) {
        size_t nc = b->cap ? b->cap : 4096u;
        while (nc < need) {
            nc = (nc > SIZE_MAX / 2u) ? need : (nc * 2u);
        }
        char *p = realloc(b->data, nc);
        if (!p) return;
        b->data = p;
        b->cap = nc;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void fb_puts(fbuf_t *b, const char *s) {
    fb_append(b, s, strlen(s));
}

static void fb_printf(fbuf_t *b, const char *fmt, ...) {
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(tmp) ? (size_t)n : (sizeof(tmp) - 1u);
        fb_append(b, tmp, len);
    }
}

static void fb_repeat(fbuf_t *b, const char *s, int count) {
    size_t slen = strlen(s);
    for (int i = 0; i < count; i++) fb_append(b, s, slen);
}

static void write_all_stdout(const char *data, size_t len) {
    while (len > 0) {
        ssize_t n = write(STDOUT_FILENO, data, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        data += (size_t)n;
        len -= (size_t)n;
    }
}

/* ---- UTF-8 & Control-Character Sanitization Helpers ---- */

/* Validate next UTF-8 sequence at s[0..rem).
 * Returns byte length (>0) and sets *printable=true if safe to emit to terminal
 * (blocks C0 < 0x20, DEL 0x7F, invalid UTF-8, and C1 U+0080..U+009F). */
static size_t utf8_inspect(const char *s, size_t rem, bool *printable) {
    *printable = false;
    if (rem == 0) return 0;
    unsigned char b0 = (unsigned char)s[0];
    if (b0 < 0x80u) {
        *printable = (b0 >= 0x20u && b0 != 0x7fu);
        return 1;
    }
    if ((b0 & 0xe0u) == 0xc0u) {
        if (rem < 2 || (((unsigned char)s[1] & 0xc0u) != 0x80u) || b0 < 0xc2u) return 1;
        /* Block UTF-8 encoded C1 controls U+0080..U+009F (0xC2 0x80..0x9F). */
        if (b0 == 0xc2u && (unsigned char)s[1] < 0xa0u) return 2;
        *printable = true;
        return 2;
    }
    if ((b0 & 0xf0u) == 0xe0u) {
        if (rem < 3 || (((unsigned char)s[1] & 0xc0u) != 0x80u) ||
            (((unsigned char)s[2] & 0xc0u) != 0x80u)) return 1;
        *printable = true;
        return 3;
    }
    if ((b0 & 0xf8u) == 0xf0u && b0 <= 0xf4u) {
        if (rem < 4 || (((unsigned char)s[1] & 0xc0u) != 0x80u) ||
            (((unsigned char)s[2] & 0xc0u) != 0x80u) ||
            (((unsigned char)s[3] & 0xc0u) != 0x80u)) return 1;
        *printable = true;
        return 4;
    }
    return 1;
}

static size_t utf8_char_len(unsigned char c) {
    if ((c & 0x80u) == 0) return 1;
    if ((c & 0xe0u) == 0xc0u) return 2;
    if ((c & 0xf0u) == 0xe0u) return 3;
    if ((c & 0xf8u) == 0xf0u) return 4;
    return 1;
}

/* Emit sanitized UTF-8 text (strips C0, DEL, C1 controls, and invalid bytes). */
static void fb_append_sanitized(fbuf_t *b, const char *s, size_t n) {
    size_t i = 0;
    while (i < n && s[i]) {
        if (s[i] == '\t') { fb_puts(b, "  "); i++; continue; }
        bool ok = false;
        size_t cl = utf8_inspect(s + i, n - i, &ok);
        if (ok) fb_append(b, s + i, cl);
        i += cl;
    }
}

/* Count printable UTF-8 codepoints in [s, s+n) (tabs count as 2 spaces). */
static int utf8_cols_n(const char *s, size_t n) {
    int cols = 0;
    size_t i = 0;
    while (i < n && s[i]) {
        if (s[i] == '\t') { cols += 2; i++; continue; }
        bool ok = false;
        size_t cl = utf8_inspect(s + i, n - i, &ok);
        if (ok) cols++;
        i += cl;
    }
    return cols;
}

/* Append up to `max_cols` columns of sanitized UTF-8 text (expanding tabs,
   stripping C0/DEL/C1 controls). Appends "..." if truncated and `ellipsis` is true. */
static int fb_append_trunc(fbuf_t *b, const char *s, size_t slen, int max_cols, bool ellipsis) {
    if (max_cols <= 0) return 0;
    int total = utf8_cols_n(s, slen);
    bool need_ell = ellipsis && (total > max_cols) && (max_cols >= 4);
    int limit = need_ell ? (max_cols - 3) : max_cols; /* 3 cols for "..." */

    int written = 0;
    size_t i = 0;
    while (i < slen && s[i] && written < limit) {
        if (s[i] == '\t') {
            int sp = (limit - written >= 2) ? 2 : 1;
            fb_repeat(b, " ", sp);
            written += sp;
            i++;
        } else {
            bool ok = false;
            size_t cl = utf8_inspect(s + i, slen - i, &ok);
            if (ok) {
                fb_append(b, s + i, cl);
                written++;
            }
            i += cl;
        }
    }
    if (need_ell) {
        fb_puts(b, "...");
        written += 3;
    }
    return written;
}

/* Append single-line editable input text with a visible cursor at byte offset `cursor`.
 * Scrolls horizontally so the cursor stays inside `max_cols`.
 * - When cursor < len: highlights the character under the cursor in reverse video.
 * - When cursor == len: draws a trailing colored block cursor. */
static void fb_append_input_cursor(fbuf_t *b, const char *s, size_t len, size_t cursor,
                                   int max_cols, const char *text_sgr, const char *cursor_sgr) {
    if (max_cols <= 0) return;
    if (cursor > len) cursor = len;

    int cur_col = utf8_cols_n(s, cursor);
    int start_col = 0;
    if (cur_col >= max_cols) {
        start_col = cur_col - max_cols + 1;
    }

    if (text_sgr && text_sgr[0]) fb_puts(b, text_sgr);

    int col = 0;
    int emitted = 0;
    bool drew_cursor = false;
    size_t i = 0;

    while (i < len && s[i] && emitted < max_cols) {
        if (s[i] == '\t') {
            if (i == cursor && col >= start_col) {
                fb_puts(b, "\033[0m");
                if (cursor_sgr && cursor_sgr[0]) fb_puts(b, cursor_sgr);
                fb_puts(b, "\033[7m \033[0m");
                if (text_sgr && text_sgr[0]) fb_puts(b, text_sgr);
                drew_cursor = true;
                emitted++;
                if (emitted < max_cols) {
                    fb_puts(b, " ");
                    emitted++;
                }
            } else {
                for (int k = 0; k < 2 && emitted < max_cols; k++) {
                    if (col + k >= start_col) {
                        fb_puts(b, " ");
                        emitted++;
                    }
                }
            }
            col += 2;
            i++;
            continue;
        }

        bool ok = false;
        size_t cl = utf8_inspect(s + i, len - i, &ok);
        if (ok) {
            if (col >= start_col) {
                if (i == cursor) {
                    fb_puts(b, "\033[0m");
                    if (cursor_sgr && cursor_sgr[0]) fb_puts(b, cursor_sgr);
                    fb_puts(b, "\033[7m");
                    fb_append(b, s + i, cl);
                    fb_puts(b, "\033[0m");
                    if (text_sgr && text_sgr[0]) fb_puts(b, text_sgr);
                    drew_cursor = true;
                } else {
                    fb_append(b, s + i, cl);
                }
                emitted++;
            }
            col++;
        }
        i += cl;
    }

    fb_puts(b, "\033[0m");
    if (!drew_cursor && emitted < max_cols) {
        if (cursor_sgr && cursor_sgr[0]) fb_puts(b, cursor_sgr);
        fb_puts(b, "█\033[0m");
    }
}

/* ---- Terminal Lifecycle & Signal Handling ---- */

static struct termios g_orig_tio;
static bool g_tui_active = false;
static volatile sig_atomic_t g_resized = 0;
static volatile sig_atomic_t g_terminated = 0;

static void on_winch(int sig) { (void)sig; g_resized = 1; }
static void on_term(int sig)  { (void)sig; g_terminated = 1; }

/* Forward decl for note cache cleanup in zd_tui_shutdown(). */
static void note_cache_clear(void);

void zd_tui_shutdown(void) {
    note_cache_clear();
    if (!g_tui_active) return;
    g_tui_active = false;
    /* Disable mouse tracking, reset attributes, show cursor, exit alt screen. */
    const char *exit_seq = "\033[?1006l\033[?1000l\033[0m\033[?25h\033[?1049l";
    write_all_stdout(exit_seq, strlen(exit_seq));
    (void)tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_tio);
}

void zd_tui_update_size(zd_app_t *app) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
        app->term_rows = ws.ws_row;
        app->term_cols = ws.ws_col;
    } else {
        app->term_rows = 24;
        app->term_cols = 80;
    }
}

bool zd_tui_init(zd_app_t *app) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        return false;
    }
    if (tcgetattr(STDIN_FILENO, &g_orig_tio) != 0) {
        return false;
    }

    struct termios raw = g_orig_tio;
    cfmakeraw(&raw);
    raw.c_oflag |= OPOST | ONLCR;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        return false;
    }

    g_tui_active = true;
    static bool atexit_done = false;
    if (!atexit_done) {
        atexit(zd_tui_shutdown);
        atexit_done = true;
    }

    struct sigaction sa_w = {0}, sa_t = {0};
    sa_w.sa_handler = on_winch;
    (void)sigaction(SIGWINCH, &sa_w, NULL);
    sa_t.sa_handler = on_term;
    (void)sigaction(SIGTERM, &sa_t, NULL);
    (void)sigaction(SIGHUP, &sa_t, NULL);

    /* Alt screen + hide cursor + enable SGR mouse click & wheel. */
    const char *enter_seq = "\033[?1049h\033[?25l\033[?1000h\033[?1006h\033[2J\033[H";
    write_all_stdout(enter_seq, strlen(enter_seq));

    zd_tui_update_size(app);
    return true;
}

/* ---- Input / Mouse Decoder ---- */

static bool read_byte_timeout(unsigned char *out, int timeout_ms) {
    struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc <= 0) return false;
    ssize_t n = read(STDIN_FILENO, out, 1);
    return n == 1;
}

zd_event_t zd_tui_poll_event(int timeout_ms) {
    zd_event_t ev = { EV_NONE, 0, 0, 0 };

    if (g_terminated) { ev.kind = EV_CTRL_C; return ev; }
    if (g_resized)    { g_resized = 0; ev.kind = EV_RESIZE; return ev; }

    struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
    int rc = poll(&pfd, 1, timeout_ms);
    if (rc < 0) {
        if (g_terminated) { ev.kind = EV_CTRL_C; return ev; }
        if (g_resized)    { g_resized = 0; ev.kind = EV_RESIZE; return ev; }
        return ev;
    }
    if (rc == 0) return ev;

    unsigned char c = 0;
    ssize_t n = read(STDIN_FILENO, &c, 1);
    if (n <= 0) {
        if (n == 0) ev.kind = EV_CTRL_C;
        return ev;
    }

    if (c == 0x01) { ev.kind = EV_CTRL_A; return ev; }
    if (c == 0x03) { ev.kind = EV_CTRL_C; return ev; }
    if (c == 0x04) { ev.kind = EV_CTRL_D; return ev; }
    if (c == 0x05) { ev.kind = EV_CTRL_E; return ev; }
    if (c == 0x15) { ev.kind = EV_CTRL_U; return ev; }
    if (c == '\r' || c == '\n') { ev.kind = EV_ENTER; return ev; }
    if (c == '\t') { ev.kind = EV_TAB; return ev; }
    if (c == 0x7f || c == 0x08) { ev.kind = EV_BACKSPACE; return ev; }

    if (c == 0x1b) {
        unsigned char b1 = 0;
        if (!read_byte_timeout(&b1, 25)) {
            ev.kind = EV_ESC;
            return ev;
        }
        if (b1 == '[') {
            unsigned char seq[48];
            size_t slen = 0;
            unsigned char fin = 0;
            while (slen + 1u < sizeof(seq)) {
                unsigned char b = 0;
                if (!read_byte_timeout(&b, 25)) break;
                seq[slen++] = b;
                if (b >= 0x40 && b <= 0x7e) { fin = b; break; }
            }
            seq[slen] = '\0';

            /* SGR mouse: ESC [ < btn ; col ; row M/m */
            if (slen >= 4 && seq[0] == '<' && (fin == 'M' || fin == 'm')) {
                int btn = 0, col = 0, row = 0;
                if (sscanf((const char *)seq + 1, "%d;%d;%d", &btn, &col, &row) == 3) {
                    if (fin == 'M') {
                        if (btn == 0) {
                            ev.kind = EV_MOUSE_CLICK;
                            ev.mouse_col = col;
                            ev.mouse_row = row;
                        } else if (btn == 64) {
                            ev.kind = EV_MOUSE_SCROLL_UP;
                        } else if (btn == 65) {
                            ev.kind = EV_MOUSE_SCROLL_DOWN;
                        }
                    }
                }
                return ev;
            }

            if (fin == 'A') ev.kind = EV_UP;
            else if (fin == 'B') ev.kind = EV_DOWN;
            else if (fin == 'C') ev.kind = EV_RIGHT;
            else if (fin == 'D') ev.kind = EV_LEFT;
            else if (fin == 'H') ev.kind = EV_HOME;
            else if (fin == 'F') ev.kind = EV_END;
            else if (fin == 'Z') ev.kind = EV_BTAB;
            else if (fin == '~' && slen >= 2) {
                if (seq[0] == '3' && (slen == 2 || seq[1] == ';')) ev.kind = EV_DELETE;
                else if (seq[0] == '5') ev.kind = EV_PGUP;
                else if (seq[0] == '6') ev.kind = EV_PGDN;
                else if (seq[0] == '1' || seq[0] == '7') ev.kind = EV_HOME;
                else if (seq[0] == '4' || seq[0] == '8') ev.kind = EV_END;
            }
            return ev;
        }
        if (b1 == 'O') {
            unsigned char b2 = 0;
            if (read_byte_timeout(&b2, 25)) {
                if (b2 == 'A') ev.kind = EV_UP;
                else if (b2 == 'B') ev.kind = EV_DOWN;
                else if (b2 == 'C') ev.kind = EV_RIGHT;
                else if (b2 == 'D') ev.kind = EV_LEFT;
                else if (b2 == 'H') ev.kind = EV_HOME;
                else if (b2 == 'F') ev.kind = EV_END;
            }
            return ev;
        }
        ev.kind = EV_ESC;
        return ev;
    }

    if (c >= 0x20 && c < 0x7f) {
        ev.kind = EV_CHAR;
        ev.ch = c;
    }
    return ev;
}

/* ---- Markdown Renderer (Pre-wrapped Lines for Note View) ---- */

typedef struct {
    char **lines;
    size_t count;
    size_t cap;
} rdoc_t;

static void rdoc_init(rdoc_t *d) { d->lines = NULL; d->count = d->cap = 0; }

static void rdoc_free(rdoc_t *d) {
    for (size_t i = 0; i < d->count; i++) free(d->lines[i]);
    free(d->lines);
    d->lines = NULL;
    d->count = d->cap = 0;
}

static void rdoc_push(rdoc_t *d, const char *s) {
    if (d->count == d->cap) {
        size_t nc = d->cap ? d->cap * 2u : 64u;
        char **p = realloc(d->lines, nc * sizeof(char *));
        if (!p) return;
        d->lines = p;
        d->cap = nc;
    }
    size_t n = strlen(s);
    char *copy = malloc(n + 1u);
    if (!copy) return;
    memcpy(copy, s, n + 1u);
    d->lines[d->count++] = copy;
}

/* Append inline-formatted markdown (`code` in cyan, **bold** in bold) to fbuf.
   Strictly O(len) even on lines with thousands of unmatched backticks or asterisks,
   and sanitizes all C0/DEL/C1 control sequences. */
static void append_inline_md(fbuf_t *b, const char *s, size_t len, const char *base_sgr) {
    bool no_more_bt = false;
    bool no_more_bold = false;
    size_t i = 0;
    while (i < len) {
        if (!no_more_bt && s[i] == '`') {
            const char *end = memchr(s + i + 1, '`', len - i - 1);
            if (!end) {
                no_more_bt = true;
            } else if (end > s + i + 1) {
                fb_puts(b, "\033[0;36m");
                fb_append_sanitized(b, s + i + 1, (size_t)(end - (s + i + 1)));
                fb_puts(b, "\033[0m");
                if (base_sgr && base_sgr[0]) fb_puts(b, base_sgr);
                i = (size_t)(end - s) + 1u;
                continue;
            }
        }
        if (!no_more_bold && i + 1u < len && s[i] == '*' && s[i + 1u] == '*') {
            const char *end = NULL;
            for (size_t j = i + 2u; j + 1u < len; j++) {
                if (s[j] == '*' && s[j + 1u] == '*') { end = s + j; break; }
            }
            if (!end) {
                no_more_bold = true;
            } else if (end > s + i + 2u) {
                fb_puts(b, "\033[1m");
                fb_append_sanitized(b, s + i + 2u, (size_t)(end - (s + i + 2u)));
                fb_puts(b, "\033[0m");
                if (base_sgr && base_sgr[0]) fb_puts(b, base_sgr);
                i = (size_t)(end - s) + 2u;
                continue;
            }
        }
        if (s[i] == '\t') {
            fb_puts(b, "  ");
            i++;
        } else {
            bool ok = false;
            size_t cl = utf8_inspect(s + i, len - i, &ok);
            if (ok) fb_append(b, s + i, cl);
            i += cl;
        }
    }
}

/* Word-wrap a paragraph line into rdoc with prefix on first line and cont_prefix on wrapped lines. */
static void wrap_and_push(rdoc_t *doc, const char *text, size_t len, int max_w,
                          const char *first_prefix, const char *cont_prefix,
                          int prefix_cols, const char *base_sgr) {
    int avail = max_w - prefix_cols;
    if (avail < 12) avail = 12;

    if (len == 0) {
        rdoc_push(doc, "");
        return;
    }

    size_t pos = 0;
    bool first = true;
    while (pos < len) {
        while (pos < len && !first && text[pos] == ' ') pos++;
        if (pos >= len) break;

        /* Find how many bytes fit within `avail` display columns. */
        size_t i = pos;
        size_t last_space = (size_t)-1;
        int cols = 0;
        while (i < len) {
            unsigned char c = (unsigned char)text[i];
            if (c == ' ') last_space = i;
            size_t cl = utf8_char_len(c);
            if (i + cl > len) break;
            if (cols + 1 > avail) break;
            cols++;
            i += cl;
        }

        size_t end = i;
        if (end < len && last_space != (size_t)-1 && last_space > pos) {
            end = last_space;
        }
        if (end == pos) {
            size_t cl = utf8_char_len((unsigned char)text[pos]);
            end = (pos + cl <= len) ? (pos + cl) : len;
        }

        fbuf_t lb;
        fb_init(&lb);
        fb_puts(&lb, first ? first_prefix : cont_prefix);
        if (base_sgr && base_sgr[0]) fb_puts(&lb, base_sgr);
        append_inline_md(&lb, text + pos, end - pos, base_sgr);
        fb_puts(&lb, "\033[0m");
        rdoc_push(doc, lb.data ? lb.data : "");
        fb_free(&lb);

        pos = end;
        if (pos < len && text[pos] == ' ') pos++;
        first = false;
    }
}

static void build_markdown_doc(const zd_note_t *note, int width, rdoc_t *doc) {
    int max_w = width - 4; /* 2-col left margin + right margin/scrollbar */
    if (max_w < 20) max_w = 20;

    bool in_fence = false;
    int box_inner = max_w - 4; /* "│ " + content + " │" */
    if (box_inner < 16) box_inner = 16;

    const char *p = note->content ? note->content : "";
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char *next = eol ? (eol + 1) : (p + len);

        /* Trim up to 3 leading spaces for block markers. */
        const char *s = p;
        size_t slen = len;
        size_t lead = 0;
        while (lead < 3 && slen > 0 && *s == ' ') { s++; slen--; lead++; }

        /* Fenced code block delimiter */
        if (slen >= 3 && s[0] == '`' && s[1] == '`' && s[2] == '`') {
            fbuf_t lb;
            fb_init(&lb);
            if (!in_fence) {
                in_fence = true;
                const char *lang = s + 3;
                size_t llen = slen - 3;
                while (llen > 0 && isspace((unsigned char)*lang)) { lang++; llen--; }
                while (llen > 0 && isspace((unsigned char)lang[llen - 1u])) llen--;

                fb_puts(&lb, "  \033[2m╭─");
                int used = 0;
                if (llen > 0 && (int)llen < box_inner - 4) {
                    fb_puts(&lb, " \033[0;2;36m");
                    used = fb_append_trunc(&lb, lang, llen, box_inner - 4, false) + 2;
                    fb_puts(&lb, "\033[0;2m ");
                }
                int dashes = box_inner + 1 - used;
                if (dashes < 1) dashes = 1;
                fb_repeat(&lb, "─", dashes);
                fb_puts(&lb, "╮\033[0m");
            } else {
                in_fence = false;
                fb_puts(&lb, "  \033[2m╰");
                fb_repeat(&lb, "─", box_inner + 2);
                fb_puts(&lb, "╯\033[0m");
            }
            rdoc_push(doc, lb.data ? lb.data : "");
            fb_free(&lb);
            p = next;
            continue;
        }

        if (in_fence) {
            /* Wrap long code lines cleanly inside the rounded code box. */
            size_t pos = 0;
            do {
                fbuf_t lb;
                fb_init(&lb);
                fb_puts(&lb, "  \033[2m│\033[0m \033[32m");
                size_t start = pos;
                int cols = 0;
                while (pos < len && cols < box_inner) {
                    unsigned char c = (unsigned char)p[pos];
                    if (c == '\t') {
                        if (cols + 2 > box_inner) break;
                        cols += 2;
                        pos++;
                    } else if (c < 0x20u) {
                        pos++;
                    } else {
                        size_t cl = utf8_char_len(c);
                        if (pos + cl > len) break;
                        cols++;
                        pos += cl;
                    }
                }
                int w = fb_append_trunc(&lb, p + start, pos - start, box_inner, false);
                fb_puts(&lb, "\033[0m");
                if (w < box_inner) fb_repeat(&lb, " ", box_inner - w);
                fb_puts(&lb, " \033[2m│\033[0m");
                rdoc_push(doc, lb.data ? lb.data : "");
                fb_free(&lb);
            } while (pos < len);
            p = next;
            continue;
        }

        /* Blank line */
        if (slen == 0) {
            rdoc_push(doc, "");
            p = next;
            continue;
        }

        /* Headings (#, ##, ###) */
        if (s[0] == '#') {
            size_t h = 0;
            while (h < slen && h < 6 && s[h] == '#') h++;
            if (h < slen && s[h] == ' ') {
                const char *t = s + h + 1;
                size_t tlen = slen - h - 1;
                while (tlen > 0 && isspace((unsigned char)*t)) { t++; tlen--; }
                const char *color = (h == 1) ? "\033[1;36m"
                                  : (h == 2) ? "\033[1;33m"
                                             : "\033[1;35m";
                wrap_and_push(doc, t, tlen, max_w, "  ", "  ", 2, color);
                if (h == 1) {
                    fbuf_t rule;
                    fb_init(&rule);
                    int rlen = utf8_cols_n(t, tlen);
                    if (rlen > max_w - 2) rlen = max_w - 2;
                    if (rlen < 4) rlen = 4;
                    fb_puts(&rule, "  \033[2;36m");
                    fb_repeat(&rule, "─", rlen);
                    fb_puts(&rule, "\033[0m");
                    rdoc_push(doc, rule.data ? rule.data : "");
                    fb_free(&rule);
                }
                p = next;
                continue;
            }
        }

        /* Horizontal rule (--- or ***) */
        if (slen >= 3 && (s[0] == '-' || s[0] == '*' || s[0] == '_')) {
            bool all_same = true;
            for (size_t i = 0; i < slen; i++) {
                if (s[i] != s[0] && s[i] != ' ') { all_same = false; break; }
            }
            if (all_same) {
                fbuf_t rule;
                fb_init(&rule);
                fb_puts(&rule, "  \033[2m");
                fb_repeat(&rule, "─", max_w - 2);
                fb_puts(&rule, "\033[0m");
                rdoc_push(doc, rule.data ? rule.data : "");
                fb_free(&rule);
                p = next;
                continue;
            }
        }

        /* Blockquote (> ...) */
        if (s[0] == '>' && (slen == 1 || s[1] == ' ')) {
            const char *t = (slen > 1) ? (s + 2) : "";
            size_t tlen = (slen > 1) ? (slen - 2) : 0;
            wrap_and_push(doc, t, tlen, max_w,
                          "  \033[2;36m│\033[0m ", "  \033[2;36m│\033[0m ", 4, "\033[3m");
            p = next;
            continue;
        }

        /* Bullet list (- / * / +) */
        if (slen >= 2 && (s[0] == '-' || s[0] == '*' || s[0] == '+') && s[1] == ' ') {
            wrap_and_push(doc, s + 2, slen - 2, max_w,
                          "  \033[36m•\033[0m ", "    ", 4, "");
            p = next;
            continue;
        }

        /* Regular paragraph text */
        wrap_and_push(doc, p, len, max_w, "  ", "  ", 2, "");
        p = next;
    }

    if (in_fence) {
        fbuf_t lb;
        fb_init(&lb);
        fb_puts(&lb, "  \033[2m╰");
        fb_repeat(&lb, "─", box_inner + 2);
        fb_puts(&lb, "╯\033[0m");
        rdoc_push(doc, lb.data ? lb.data : "");
        fb_free(&lb);
    }
}

/* ---- Scrollbar Helper ---- */

static void draw_scrollbar_cell(fbuf_t *fb, int row_idx, int view_h,
                                size_t total, size_t scroll) {
    if (total <= (size_t)view_h || view_h <= 0) return;
    int thumb_h = (int)(((size_t)view_h * (size_t)view_h) / total);
    if (thumb_h < 1) thumb_h = 1;
    if (thumb_h > view_h) thumb_h = view_h;

    size_t max_scroll = total - (size_t)view_h;
    int thumb_top = (max_scroll > 0)
        ? (int)((scroll * (size_t)(view_h - thumb_h)) / max_scroll)
        : 0;

    if (row_idx >= thumb_top && row_idx < thumb_top + thumb_h) {
        fb_puts(fb, "\033[36m┃\033[0m");
    } else {
        fb_puts(fb, "\033[2m│\033[0m");
    }
}

/* ---- List View Renderer ---- */

static void render_list_view(zd_app_t *app, fbuf_t *fb) {
    int rows = app->term_rows;
    int cols = app->term_cols;
    int list_h = rows - 4; /* top bar + divider + bottom divider + footer */
    if (list_h < 1) list_h = 1;

    /* Clamp cursor and scroll window over visible rows[] */
    if (app->row_count == 0) {
        app->list_cursor = 0;
        app->list_scroll = 0;
    } else {
        if (app->list_cursor >= app->row_count) {
            app->list_cursor = app->row_count - 1u;
        }
        if (app->list_cursor < app->list_scroll) {
            app->list_scroll = app->list_cursor;
        } else if (app->list_cursor >= app->list_scroll + (size_t)list_h) {
            app->list_scroll = app->list_cursor - (size_t)list_h + 1u;
        }
    }

    /* Row 1: Header */
    fb_puts(fb, "\033[1;1H\033[2K");
    fb_puts(fb, " \033[1;36m" RAWA_NAME "\033[0m");

    char right_hdr[128];
    if (app->query[0]) {
        snprintf(right_hdr, sizeof(right_hdr), "%zu / %zu notes",
                 app->filtered_count, app->notes.count);
    } else if (app->row_count > 0 && app->rows[app->list_cursor].kind == ROW_NOTE) {
        snprintf(right_hdr, sizeof(right_hdr), "%zu / %zu",
                 app->rows[app->list_cursor].filtered_idx + 1u, app->filtered_count);
    } else if (app->filtered_count > 0) {
        snprintf(right_hdr, sizeof(right_hdr), "%zu groups · %zu notes",
                 app->group_count, app->filtered_count);
    } else {
        snprintf(right_hdr, sizeof(right_hdr), "0 notes");
    }
    int rlen = (int)strlen(right_hdr);
    int pad = cols - (1 + (int)strlen(RAWA_NAME)) - rlen - 1;
    if (pad > 1) {
        fb_repeat(fb, " ", pad);
        fb_printf(fb, "\033[2m%s\033[0m", right_hdr);
    }

    /* Row 2: Divider or Search Bar */
    fb_puts(fb, "\033[2;1H\033[2K");
    if (app->searching || app->query[0]) {
        fb_puts(fb, " \033[1;33m/\033[0m ");
        if (app->searching) {
            fb_append_input_cursor(fb, app->query, app->query_len, app->query_cursor,
                                   cols - 5, "", "\033[36m");
        } else {
            fb_append_trunc(fb, app->query, app->query_len, cols - 6, false);
        }
    } else {
        fb_puts(fb, "\033[2m");
        fb_repeat(fb, "─", cols);
        fb_puts(fb, "\033[0m");
    }

    /* Rows 3 .. rows-2: Scrollable Accordion / Note List */
    bool need_sb = app->row_count > (size_t)list_h;
    int content_w = cols - (need_sb ? 2 : 0);

    if (app->row_count == 0) {
        for (int r = 0; r < list_h; r++) {
            fb_printf(fb, "\033[%d;1H\033[2K", r + 3);
        }
        int mid = 3 + (list_h / 3);
        if (app->notes.count == 0) {
            fb_printf(fb, "\033[%d;3H\033[2mNo markdown notes found in %s\033[0m",
                      mid, app->cfg.note_dir);
            if (mid + 2 < rows - 1) {
                fb_printf(fb, "\033[%d;3H\033[2mAdd .md files there and press 'r' to reload.\033[0m",
                          mid + 2);
            }
        } else {
            fb_printf(fb, "\033[%d;3H\033[2mNo notes match '%s' (press Esc to clear).\033[0m",
                      mid, app->query);
        }
    } else {
        for (int r = 0; r < list_h; r++) {
            fb_printf(fb, "\033[%d;1H\033[2K", r + 3);
            size_t idx = app->list_scroll + (size_t)r;
            if (idx < app->row_count) {
                const zd_list_row_t *row = &app->rows[idx];
                bool sel = (idx == app->list_cursor);

                if (row->kind == ROW_GROUP && row->group_idx < app->group_count) {
                    const zd_group_t *g = &app->groups[row->group_idx];
                    bool is_open = (app->query[0] != '\0') ? !g->search_collapsed : g->expanded;
                    const char *arrow = is_open ? "▾" : "▸";
                    char cnt[32];
                    int cnt_w = snprintf(cnt, sizeof(cnt), "  (%zu)", row->note_count);
                    if (cnt_w < 0) cnt_w = 0;

                    int used = 4;
                    int name_budget = content_w - used - cnt_w - 1;
                    if (name_budget < 4) name_budget = 4;

                    if (sel) {
                        fb_puts(fb, " \033[1;7m ");
                        fb_puts(fb, arrow);
                        fb_puts(fb, " ");
                        used += fb_append_trunc(fb, g->category, strlen(g->category), name_budget, true);
                        if (used + cnt_w < content_w) {
                            fb_puts(fb, cnt);
                            used += cnt_w;
                        }
                        if (used < content_w) fb_repeat(fb, " ", content_w - used);
                        fb_puts(fb, "\033[0m");
                    } else {
                        fb_puts(fb, "  \033[1;33m");
                        fb_puts(fb, arrow);
                        fb_puts(fb, " ");
                        used += fb_append_trunc(fb, g->category, strlen(g->category), name_budget, true);
                        fb_puts(fb, "\033[0;2m");
                        if (used + cnt_w < content_w) {
                            fb_puts(fb, cnt);
                        }
                        fb_puts(fb, "\033[0m");
                    }
                } else if (row->filtered_idx < app->filtered_count) {
                    const zd_note_t *n = &app->notes.items[app->filtered[row->filtered_idx]];
                    bool in_group = (row->group_idx != (size_t)-1);

                    /* Render full left side first; only truncate the right-side command
                       preview if it would otherwise clip into the title. */
                    int prefix_w = in_group ? 7 : 4;
                    int left_budget = content_w - prefix_w - 1;
                    if (left_budget < 4) left_budget = 4;

                    int used = prefix_w;
                    if (in_group) {
                        fb_puts(fb, "  \033[2m│\033[0m");
                        if (sel) fb_puts(fb, " \033[1;7m ▸ ");
                        else     fb_puts(fb, "    ");
                    } else {
                        if (sel) fb_puts(fb, " \033[1;7m ▸ ");
                        else     fb_puts(fb, "    ");
                    }

                    /* In flat search mode, keep [category] prefix visible on matching rows. */
                    if (!in_group && app->cfg.show_categories && n->category[0] && left_budget > 12) {
                        int cat_w = utf8_cols_n(n->category, strlen(n->category)) + 3;
                        int max_cat = left_budget / 2;
                        if (cat_w > max_cat) cat_w = max_cat;
                        if (cat_w >= 6) {
                            if (!sel) fb_puts(fb, "\033[2;33m");
                            fb_puts(fb, "[");
                            int cw = fb_append_trunc(fb, n->category, strlen(n->category),
                                                     cat_w - 3, true);
                            fb_puts(fb, "] ");
                            if (!sel) fb_puts(fb, "\033[0m");
                            used += cw + 3;
                            left_budget -= (cw + 3);
                        }
                    }

                    int tw = fb_append_trunc(fb, n->title, strlen(n->title), left_budget, true);
                    used += tw;

                    /* Right-aligned first-line command preview: full command unless
                       it would clip into the title (keeping a 3-space gap). */
                    const char *cmd = n->first_cmd;
                    size_t cmd_len = 0;
                    if (cmd && cmd[0]) {
                        const char *nl = strchr(cmd, '\n');
                        cmd_len = nl ? (size_t)(nl - cmd) : strlen(cmd);
                    }
                    if (cmd_len > 0) {
                        int min_gap = 3;
                        int avail_cmd = content_w - used - min_gap - 1;
                        if (avail_cmd >= 4) {
                            int cmd_actual = utf8_cols_n(cmd, cmd_len);
                            int draw_w = (cmd_actual <= avail_cmd) ? cmd_actual : avail_cmd;
                            int gap = content_w - used - draw_w - 1;
                            fb_repeat(fb, " ", gap);
                            used += gap;
                            if (!sel) fb_puts(fb, "\033[2;36m");
                            used += fb_append_trunc(fb, cmd, cmd_len, draw_w, true);
                            if (!sel) fb_puts(fb, "\033[0m");
                        }
                    }

                    if (sel) {
                        if (used < content_w) fb_repeat(fb, " ", content_w - used);
                        fb_puts(fb, "\033[0m");
                    }
                }
            }

            if (need_sb) {
                fb_printf(fb, "\033[%d;%dH", r + 3, cols);
                draw_scrollbar_cell(fb, r, list_h, app->row_count, app->list_scroll);
            }
        }
    }

    /* Row rows-1: Bottom divider (or delete/new-note hint) */
    fb_printf(fb, "\033[%d;1H\033[2K", rows - 1);
    if (app->confirm_delete && app->filtered_count > 0) {
        const zd_note_t *dn = &app->notes.items[app->filtered[app->selected]];
        char msg[320];
        if (app->status_msg[0]) {
            snprintf(msg, sizeof(msg), "%s", app->status_msg);
        } else {
            snprintf(msg, sizeof(msg),
                     "Type \"%s\" and press Enter to delete  (Esc cancel)", dn->title);
        }
        fb_puts(fb, " \033[31m");
        fb_append_trunc(fb, msg, strlen(msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else if (app->creating_note || app->moving_note || app->renaming_tag) {
        char def_buf[320];
        const char *def_hint;
        if (app->renaming_tag && app->rename_old_tag[0]) {
            snprintf(def_buf, sizeof(def_buf),
                     "Rename tag \"%s\" (renames folder on disk)  (Esc cancel)", app->rename_old_tag);
            def_hint = def_buf;
        } else if (app->moving_note) {
            def_hint = "Move/retag note (Tab completes tags, e.g. tools/ or tools/name)  (Esc cancel)";
        } else {
            def_hint = "Enter note name (Tab completes tags, e.g. tools/name)  (Esc cancel)";
        }
        const char *msg = app->status_msg[0]
            ? app->status_msg
            : (app->new_hint[0] ? app->new_hint : def_hint);
        const char *sgr = app->status_msg[0] ? " \033[31m"
                        : (app->new_hint[0]  ? " \033[36m" : " \033[2m");
        fb_puts(fb, sgr);
        fb_append_trunc(fb, msg, strlen(msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else {
        fb_puts(fb, "\033[2m");
        fb_repeat(fb, "─", cols);
        fb_puts(fb, "\033[0m");
    }

    /* Row rows: Footer / status (or delete / new / move / rename-tag input box) */
    fb_printf(fb, "\033[%d;1H\033[2K", rows);
    if (app->confirm_delete && app->filtered_count > 0) {
        const zd_note_t *dn = &app->notes.items[app->filtered[app->selected]];
        bool match = (strcmp(app->delete_input, dn->title) == 0);
        fb_puts(fb, " \033[1;31mDelete:\033[0m ");
        fb_append_input_cursor(fb, app->delete_input, app->delete_len, app->delete_cursor,
                               cols - 11, match ? "\033[32m" : "", "\033[31m");
    } else if (app->creating_note || app->moving_note || app->renaming_tag) {
        const char *lbl = app->renaming_tag ? " \033[1;35mRename tag:\033[0m "
                        : (app->moving_note ? " \033[1;33mMove to:\033[0m "
                                            : " \033[1;36mNew note:\033[0m ");
        const char *cur = app->renaming_tag ? "\033[35m"
                        : (app->moving_note ? "\033[33m" : "\033[36m");
        int lbl_w = app->renaming_tag ? 13 : (app->moving_note ? 10 : 11);
        fb_puts(fb, lbl);
        fb_append_input_cursor(fb, app->new_input, app->new_len, app->new_cursor,
                               cols - lbl_w - 2, "", cur);
    } else if (app->status_msg[0]) {
        fb_puts(fb, " \033[32m");
        fb_append_trunc(fb, app->status_msg, strlen(app->status_msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else if (app->searching) {
        const char *hint = " Type to filter (@tag for tags only)  Enter open  Esc cancel";
        fb_puts(fb, "\033[2m");
        fb_append_trunc(fb, hint, strlen(hint), cols - 1, true);
        fb_puts(fb, "\033[0m");
    } else {
        const char *hint = " ↑/↓ move  h help  q quit";
        fb_puts(fb, "\033[2m");
        fb_append_trunc(fb, hint, strlen(hint), cols - 1, true);
        fb_puts(fb, "\033[0m");
    }
}

/* ---- Note Reader View Renderer (with Cached Rendered Document) ---- */

typedef struct {
    bool          valid;
    size_t        note_idx;
    int           cols;
    unsigned long reload_gen;
    rdoc_t        doc;
} note_cache_t;

static note_cache_t g_note_cache = {0};

static void note_cache_clear(void) {
    if (g_note_cache.valid) {
        rdoc_free(&g_note_cache.doc);
        g_note_cache.valid = false;
    }
}

static void render_note_view(zd_app_t *app, fbuf_t *fb) {
    int rows = app->term_rows;
    int cols = app->term_cols;
    int body_h = rows - 4;
    if (body_h < 1) body_h = 1;

    if (app->filtered_count == 0 || app->selected >= app->filtered_count) {
        app->view = VIEW_LIST;
        render_list_view(app, fb);
        return;
    }

    size_t note_idx = app->filtered[app->selected];
    const zd_note_t *note = &app->notes.items[note_idx];

    if (!g_note_cache.valid ||
        g_note_cache.note_idx != note_idx ||
        g_note_cache.cols != cols ||
        g_note_cache.reload_gen != app->reload_gen) {
        note_cache_clear();
        rdoc_init(&g_note_cache.doc);
        build_markdown_doc(note, cols, &g_note_cache.doc);
        g_note_cache.valid = true;
        g_note_cache.note_idx = note_idx;
        g_note_cache.cols = cols;
        g_note_cache.reload_gen = app->reload_gen;
    }

    const rdoc_t *doc = &g_note_cache.doc;
    app->note_lines = doc->count;

    size_t max_scroll = (doc->count > (size_t)body_h) ? (doc->count - (size_t)body_h) : 0;
    if (app->note_scroll > max_scroll) app->note_scroll = max_scroll;

    /* Row 1: Header with clickable [← Back] and position counter */
    fb_puts(fb, "\033[1;1H\033[2K");
    fb_puts(fb, " \033[36m← Back\033[0m  \033[2m│\033[0m  \033[1m");
    char right_meta[256];
    snprintf(right_meta, sizeof(right_meta), "%s  (%zu/%zu)",
             note->rel_path, app->selected + 1u, app->filtered_count);
    int right_w = utf8_cols_n(right_meta, strlen(right_meta));
    int title_budget = cols - 14 - (cols >= 60 ? (right_w + 3) : 0);
    if (title_budget < 8) title_budget = cols - 14;
    int tw = fb_append_trunc(fb, note->title, strlen(note->title), title_budget, true);
    fb_puts(fb, "\033[0m");

    if (cols >= 60 && 12 + tw + 2 + right_w < cols) {
        int gap = cols - (12 + tw) - right_w - 1;
        if (gap >= 2) {
            fb_repeat(fb, " ", gap);
            fb_puts(fb, "\033[2m");
            fb_append_trunc(fb, right_meta, strlen(right_meta), right_w, true);
            fb_puts(fb, "\033[0m");
        }
    }

    /* Row 2: Divider */
    fb_puts(fb, "\033[2;1H\033[2K\033[2m");
    fb_repeat(fb, "─", cols);
    fb_puts(fb, "\033[0m");

    /* Rows 3 .. rows-2: Rendered Markdown Body */
    bool need_sb = doc->count > (size_t)body_h;
    for (int r = 0; r < body_h; r++) {
        fb_printf(fb, "\033[%d;1H\033[2K", r + 3);
        size_t li = app->note_scroll + (size_t)r;
        if (li < doc->count) {
            fb_puts(fb, doc->lines[li]);
        }
        if (need_sb) {
            fb_printf(fb, "\033[%d;%dH", r + 3, cols);
            draw_scrollbar_cell(fb, r, body_h, doc->count, app->note_scroll);
        }
    }

    /* Row rows-1: Bottom divider (or delete / move hint) */
    fb_printf(fb, "\033[%d;1H\033[2K", rows - 1);
    if (app->confirm_delete) {
        char msg[320];
        if (app->status_msg[0]) {
            snprintf(msg, sizeof(msg), "%s", app->status_msg);
        } else {
            snprintf(msg, sizeof(msg),
                     "Type \"%s\" and press Enter to delete  (Esc cancel)", note->title);
        }
        fb_puts(fb, " \033[31m");
        fb_append_trunc(fb, msg, strlen(msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else if (app->moving_note || app->renaming_tag) {
        char def_buf[320];
        const char *def_hint;
        if (app->renaming_tag) {
            snprintf(def_buf, sizeof(def_buf),
                     "Rename tag \"%s\" (renames folder on disk)  (Esc cancel)",
                     app->rename_old_tag[0] ? app->rename_old_tag : note->category);
            def_hint = def_buf;
        } else {
            def_hint = "Move/retag note (Tab completes tags, e.g. tools/ or tools/name)  (Esc cancel)";
        }
        const char *msg = app->status_msg[0]
            ? app->status_msg
            : (app->new_hint[0] ? app->new_hint : def_hint);
        const char *sgr = app->status_msg[0] ? " \033[31m"
                        : (app->new_hint[0]  ? " \033[36m" : " \033[2m");
        fb_puts(fb, sgr);
        fb_append_trunc(fb, msg, strlen(msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else {
        fb_puts(fb, "\033[2m");
        fb_repeat(fb, "─", cols);
        fb_puts(fb, "\033[0m");
    }

    /* Row rows: Footer (or delete / move / rename-tag input box) */
    fb_printf(fb, "\033[%d;1H\033[2K", rows);
    if (app->confirm_delete) {
        bool match = (strcmp(app->delete_input, note->title) == 0);
        fb_puts(fb, " \033[1;31mDelete:\033[0m ");
        fb_append_input_cursor(fb, app->delete_input, app->delete_len, app->delete_cursor,
                               cols - 11, match ? "\033[32m" : "", "\033[31m");
    } else if (app->moving_note || app->renaming_tag) {
        const char *lbl = app->renaming_tag ? " \033[1;35mRename tag:\033[0m "
                                            : " \033[1;33mMove to:\033[0m ";
        const char *cur = app->renaming_tag ? "\033[35m" : "\033[33m";
        int lbl_w = app->renaming_tag ? 13 : 10;
        fb_puts(fb, lbl);
        fb_append_input_cursor(fb, app->new_input, app->new_len, app->new_cursor,
                               cols - lbl_w - 2, "", cur);
    } else if (app->status_msg[0]) {
        fb_puts(fb, " \033[32m");
        fb_append_trunc(fb, app->status_msg, strlen(app->status_msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else {
        const char *hint = " ↑/↓ move  h help  q back";
        char pct[32] = "";
        if (need_sb) {
            unsigned p = max_scroll ? (unsigned)((app->note_scroll * 100u) / max_scroll) : 100u;
            snprintf(pct, sizeof(pct), "%u%%", p);
        }
        int plen = (int)strlen(pct);
        fb_puts(fb, "\033[2m");
        int hw = fb_append_trunc(fb, hint, strlen(hint), cols - plen - 2, true);
        if (plen > 0 && hw + plen + 2 <= cols) {
            fb_repeat(fb, " ", cols - hw - plen - 1);
            fb_puts(fb, pct);
        }
        fb_puts(fb, "\033[0m");
    }
}

/* ---- Centered Help Popup Overlay ---- */

typedef struct {
    const char *key;  /* NULL => section header or blank */
    const char *desc;
} help_row_t;

static const help_row_t g_help_rows[] = {
    { NULL,                "Navigation" },
    { "↑ / ↓",             "Move selection / flip notes (wraps)" },
    { "Enter / → / Click", "Open note or toggle category group" },
    { "←",                 "Collapse group (list) / Back (note)" },
    { "Tab / z",           "Expand or collapse all category groups" },
    { "q / Esc",           "Back to list (in note) / Quit (in list)" },
    { "j / k",             "Scroll note (or move in list)" },
    { "PgUp / PgDn",       "Jump by page (also Ctrl+U / Ctrl+D)" },
    { "g / G",             "Jump to top / bottom (Home / End)" },
    { NULL,                "" },
    { NULL,                "Search & Notes" },
    { "/",                 "Live search (@tag or #tag for tags only)" },
    { "n",                 "New note (Tab / Shift+Tab completes tags)" },
    { "e",                 "Edit note in configured editor" },
    { "m",                 "Move / retag note (Tab completes tags)" },
    { "Shift+M",           "Rename entire tag folder on disk" },
    { "Shift+R",           "Delete note (type title to confirm)" },
    { NULL,                "" },
    { NULL,                "Actions" },
    { "c",                 "Copy first code block command (in note)" },
    { "r",                 "Reload notes from disk" },
    { "h",                 "Toggle this help menu" },
    { NULL,                "" },
    { NULL,                "Config (~/.config/" RAWA_NAME "/config)" },
    { "note-location",     "[Required] Directory containing your .md notes" },
    { "editor",            "[Optional] Editor command for new/edit (default: $VISUAL, $EDITOR, vi)" },
    { "template",          "[Optional] Template .md for new notes (default: ~/.config/" RAWA_NAME "/template.md)" },
    { "show-categories",   "[Optional] Group subfolders as categories (true/false, default: true)" },
    { "collapse-groups",   "[Optional] Start category groups collapsed (true/false, default: true)" },
    { "sort",              "[Optional] Sort order inside categories (title or filename, default: title)" },
};

typedef struct {
    const char *key;     /* NULL => section header or blank; "" => wrapped continuation */
    const char *text;
    size_t      text_len;
} help_vrow_t;

static void render_help_popup(zd_app_t *app, fbuf_t *fb) {
    int rows = app->term_rows;
    int cols = app->term_cols;
    size_t n_src = sizeof(g_help_rows) / sizeof(g_help_rows[0]);

    int box_w = 64;
    if (box_w > cols - 4) box_w = cols - 4;
    if (box_w < 28) return;
    int inner_w = box_w - 2;
    int key_col_w = (inner_w >= 46) ? 18 : 13;
    int desc_w = inner_w - 2 - key_col_w - 2 - 2; /* left pad + key + gap + right pad */
    if (desc_w < 10) desc_w = 10;

    /* Word-wrap descriptions strictly inside the right-hand description column. */
    help_vrow_t vrows[128];
    size_t total = 0;
    for (size_t i = 0; i < n_src && total < 128; i++) {
        const help_row_t *hr = &g_help_rows[i];
        if (!hr->key) {
            vrows[total].key = NULL;
            vrows[total].text = hr->desc;
            vrows[total].text_len = strlen(hr->desc);
            total++;
            continue;
        }
        const char *d = hr->desc;
        size_t dlen = strlen(d);
        size_t pos = 0;
        bool first = true;
        while (pos < dlen && total < 128) {
            while (pos < dlen && !first && d[pos] == ' ') pos++;
            if (pos >= dlen) break;

            size_t j = pos;
            size_t last_sp = (size_t)-1;
            int c = 0;
            while (j < dlen) {
                if (d[j] == ' ') last_sp = j;
                size_t cl = utf8_char_len((unsigned char)d[j]);
                if (j + cl > dlen || c + 1 > desc_w) break;
                c++;
                j += cl;
            }
            size_t end = j;
            if (end < dlen && last_sp != (size_t)-1 && last_sp > pos) {
                end = last_sp;
            }
            if (end == pos) {
                size_t cl = utf8_char_len((unsigned char)d[pos]);
                end = (pos + cl <= dlen) ? (pos + cl) : dlen;
            }

            vrows[total].key = first ? hr->key : "";
            vrows[total].text = d + pos;
            vrows[total].text_len = end - pos;
            total++;

            pos = end;
            if (pos < dlen && d[pos] == ' ') pos++;
            first = false;
        }
    }

    int max_body = rows - 4;
    if (max_body < 3) return;
    int body_h = ((int)total < max_body) ? (int)total : max_body;
    int box_h = body_h + 2;

    size_t max_scroll = (total > (size_t)body_h) ? (total - (size_t)body_h) : 0;
    if (app->help_scroll > max_scroll) app->help_scroll = max_scroll;

    int top  = (rows - box_h) / 2 + 1;
    int left = (cols - box_w) / 2 + 1;
    if (top < 1) top = 1;
    if (left < 1) left = 1;

    /* Use ANSI color 0 (\x1b[40m) for the modal surface: matches the terminal's
       own theme palette while rendering more opaque than the default background. */
    const char *bg_border = "\033[0;2;36;40m";
    const char *bg_title  = "\033[0;1;36;40m";
    const char *bg_sec    = "\033[0;1;33;40m";
    const char *bg_key    = "\033[0;1;36;40m";
    const char *bg_text   = "\033[0;39;40m";
    const char *bg_dim    = "\033[0;2;39;40m";

    /* Top border */
    fb_printf(fb, "\033[%d;%dH%s╭─ %sHelp%s ", top, left, bg_border, bg_title, bg_border);
    int top_dashes = inner_w - 7;
    if (top_dashes > 0) fb_repeat(fb, "─", top_dashes);
    fb_puts(fb, "╮\033[0m");

    /* Body rows */
    for (int r = 0; r < body_h; r++) {
        size_t idx = app->help_scroll + (size_t)r;
        fb_printf(fb, "\033[%d;%dH%s│%s", top + 1 + r, left, bg_border, bg_text);

        int used = 0;
        if (idx < total) {
            const help_vrow_t *vr = &vrows[idx];
            if (!vr->key) {
                if (vr->text_len > 0) {
                    fb_puts(fb, "  ");
                    fb_puts(fb, bg_sec);
                    used = 2 + fb_append_trunc(fb, vr->text, vr->text_len, inner_w - 4, true);
                    fb_puts(fb, bg_text);
                }
            } else {
                fb_puts(fb, "  ");
                int kw = 0;
                if (vr->key[0]) {
                    fb_puts(fb, bg_key);
                    kw = fb_append_trunc(fb, vr->key, strlen(vr->key), key_col_w, true);
                    fb_puts(fb, bg_text);
                }
                used = 2 + kw;
                int kpad = key_col_w - kw + 2;
                if (kpad < 1) kpad = 1;
                if (used + kpad < inner_w) {
                    fb_repeat(fb, " ", kpad);
                    used += kpad;
                    int dw = fb_append_trunc(fb, vr->text, vr->text_len, desc_w, false);
                    used += dw;
                }
            }
        }
        if (used < inner_w) fb_repeat(fb, " ", inner_w - used);
        fb_printf(fb, "%s│\033[0m", bg_border);
    }

    /* Bottom border */
    const char *foot = (max_scroll > 0) ? " ↑/↓ scroll · h/Esc close " : " h or Esc to close ";
    int flen = utf8_cols_n(foot, strlen(foot));
    int left_d = (inner_w - flen) / 2;
    if (left_d < 1) left_d = 1;
    int right_d = inner_w - flen - left_d;
    if (right_d < 0) right_d = 0;

    fb_printf(fb, "\033[%d;%dH%s╰", top + box_h - 1, left, bg_border);
    fb_repeat(fb, "─", left_d);
    if (flen <= inner_w - 2) {
        fb_puts(fb, bg_dim);
        fb_puts(fb, foot);
        fb_puts(fb, bg_border);
        fb_repeat(fb, "─", right_d);
    } else {
        fb_repeat(fb, "─", inner_w - left_d);
    }
    fb_puts(fb, "╯\033[0m");
}

void zd_tui_render(zd_app_t *app) {
    if (app->term_rows < 5 || app->term_cols < 12) {
        const char *tiny = "\033[2J\033[H\033[2mTerminal too small\033[0m";
        write_all_stdout(tiny, strlen(tiny));
        return;
    }

    fbuf_t fb;
    fb_init(&fb);

    /* Synchronized output prevents flicker on Ghostty and modern terminals. */
    fb_puts(&fb, "\033[?2026h\033[0m");
    if (app->view == VIEW_LIST) {
        render_list_view(app, &fb);
    } else {
        render_note_view(app, &fb);
    }
    if (app->show_help) {
        render_help_popup(app, &fb);
    }
    fb_puts(&fb, "\033[?2026l");

    if (fb.data && fb.len > 0) {
        write_all_stdout(fb.data, fb.len);
    }
    fb_free(&fb);
}
