#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "zdrive.h"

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

    if (c == 0x03) { ev.kind = EV_CTRL_C; return ev; }
    if (c == 0x15) { ev.kind = EV_CTRL_U; return ev; }
    if (c == 0x04) { ev.kind = EV_CTRL_D; return ev; }
    if (c == '\r' || c == '\n') { ev.kind = EV_ENTER; return ev; }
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
            else if (fin == '~' && slen >= 2) {
                if (seq[0] == '5') ev.kind = EV_PGUP;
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

    /* Clamp selection and scroll window */
    if (app->filtered_count == 0) {
        app->selected = 0;
        app->list_scroll = 0;
    } else {
        if (app->selected >= app->filtered_count) {
            app->selected = app->filtered_count - 1u;
        }
        if (app->selected < app->list_scroll) {
            app->list_scroll = app->selected;
        } else if (app->selected >= app->list_scroll + (size_t)list_h) {
            app->list_scroll = app->selected - (size_t)list_h + 1u;
        }
    }

    /* Row 1: Header */
    fb_puts(fb, "\033[1;1H\033[2K");
    fb_puts(fb, " \033[1;36mzdrive\033[0m");

    char right_hdr[128];
    if (app->query[0]) {
        snprintf(right_hdr, sizeof(right_hdr), "%zu / %zu notes",
                 app->filtered_count, app->notes.count);
    } else if (app->filtered_count > 0) {
        snprintf(right_hdr, sizeof(right_hdr), "%zu / %zu",
                 app->selected + 1u, app->filtered_count);
    } else {
        snprintf(right_hdr, sizeof(right_hdr), "0 notes");
    }
    int rlen = (int)strlen(right_hdr);
    int pad = cols - 7 - rlen - 1;
    if (pad > 1) {
        fb_repeat(fb, " ", pad);
        fb_printf(fb, "\033[2m%s\033[0m", right_hdr);
    }

    /* Row 2: Divider or Search Bar */
    fb_puts(fb, "\033[2;1H\033[2K");
    if (app->searching || app->query[0]) {
        fb_puts(fb, " \033[1;33m/\033[0m ");
        fb_append_trunc(fb, app->query, app->query_len, cols - 6, false);
        if (app->searching) fb_puts(fb, "\033[36m█\033[0m");
    } else {
        fb_puts(fb, "\033[2m");
        fb_repeat(fb, "─", cols);
        fb_puts(fb, "\033[0m");
    }

    /* Rows 3 .. rows-2: Scrollable Note List */
    bool need_sb = app->filtered_count > (size_t)list_h;
    int content_w = cols - (need_sb ? 2 : 0);

    if (app->filtered_count == 0) {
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
            if (idx < app->filtered_count) {
                const zd_note_t *n = &app->notes.items[app->filtered[idx]];
                bool sel = (idx == app->selected);

                /* Render full left side first; only truncate the right-side command
                   preview if it would otherwise clip into the title. */
                int left_budget = content_w - 5; /* 4-col prefix + 1-col right pad */
                if (left_budget < 4) left_budget = 4;

                int used = 0;
                if (sel) {
                    fb_puts(fb, " \033[1;7m ▸ ");
                    used += 4;
                } else {
                    fb_puts(fb, "    ");
                    used += 4;
                }

                /* Optional category prefix [subdir] */
                if (app->cfg.show_categories && n->category[0] && left_budget > 12) {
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

            if (need_sb) {
                fb_printf(fb, "\033[%d;%dH", r + 3, cols);
                draw_scrollbar_cell(fb, r, list_h, app->filtered_count, app->list_scroll);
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
    } else if (app->creating_note) {
        const char *msg = app->status_msg[0]
            ? app->status_msg
            : "Enter note name (e.g. tools/ripgrep or my-note)  (Esc cancel)";
        fb_puts(fb, app->status_msg[0] ? " \033[31m" : " \033[2m");
        fb_append_trunc(fb, msg, strlen(msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else {
        fb_puts(fb, "\033[2m");
        fb_repeat(fb, "─", cols);
        fb_puts(fb, "\033[0m");
    }

    /* Row rows: Footer / status (or delete / new-note input box) */
    fb_printf(fb, "\033[%d;1H\033[2K", rows);
    if (app->confirm_delete && app->filtered_count > 0) {
        const zd_note_t *dn = &app->notes.items[app->filtered[app->selected]];
        bool match = (strcmp(app->delete_input, dn->title) == 0);
        fb_puts(fb, " \033[1;31mDelete:\033[0m ");
        if (match) fb_puts(fb, "\033[32m");
        fb_append_trunc(fb, app->delete_input, app->delete_len, cols - 12, false);
        if (match) fb_puts(fb, "\033[0m");
        fb_puts(fb, "\033[31m█\033[0m");
    } else if (app->creating_note) {
        fb_puts(fb, " \033[1;36mNew note:\033[0m ");
        fb_append_trunc(fb, app->new_input, app->new_len, cols - 14, false);
        fb_puts(fb, "\033[36m█\033[0m");
    } else if (app->status_msg[0]) {
        fb_puts(fb, " \033[32m");
        fb_append_trunc(fb, app->status_msg, strlen(app->status_msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else if (app->searching) {
        const char *hint = " Type to filter  Enter open  Esc cancel";
        fb_puts(fb, "\033[2m");
        fb_append_trunc(fb, hint, strlen(hint), cols - 1, true);
        fb_puts(fb, "\033[0m");
    } else {
        const char *hint = " ↑/↓ move  Enter open  n new  e edit  / search  r reload  R del  q quit";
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

    /* Row rows-1: Bottom divider (or delete warning when confirming delete) */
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
    } else {
        fb_puts(fb, "\033[2m");
        fb_repeat(fb, "─", cols);
        fb_puts(fb, "\033[0m");
    }

    /* Row rows: Footer (or delete input box) */
    fb_printf(fb, "\033[%d;1H\033[2K", rows);
    if (app->confirm_delete) {
        bool match = (strcmp(app->delete_input, note->title) == 0);
        fb_puts(fb, " \033[1;31mDelete:\033[0m ");
        if (match) fb_puts(fb, "\033[32m");
        fb_append_trunc(fb, app->delete_input, app->delete_len, cols - 12, false);
        if (match) fb_puts(fb, "\033[0m");
        fb_puts(fb, "\033[31m█\033[0m");
    } else if (app->status_msg[0]) {
        fb_puts(fb, " \033[32m");
        fb_append_trunc(fb, app->status_msg, strlen(app->status_msg), cols - 2, true);
        fb_puts(fb, "\033[0m");
    } else {
        const char *hint = note->first_cmd[0]
            ? " ↑/↓ prev/next  j/k scroll  c copy  e edit  R del  Esc/← back  q quit"
            : " ↑/↓ prev/next  j/k scroll  e edit  R del  Esc/← back  q quit";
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
    fb_puts(&fb, "\033[?2026l");

    if (fb.data && fb.len > 0) {
        write_all_stdout(fb.data, fb.len);
    }
    fb_free(&fb);
}
