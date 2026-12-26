#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- Low-level Helpers ---- */

static bool write_all(int fd, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

static bool find_in_path(const char *exe) {
    if (!exe || !exe[0]) return false;
    if (strchr(exe, '/')) return access(exe, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path) return false;
    for (const char *p = path; *p; ) {
        const char *c = strchr(p, ':');
        size_t dlen = c ? (size_t)(c - p) : strlen(p);
        char cand[1024];
        if (dlen == 0) snprintf(cand, sizeof(cand), "./%s", exe);
        else if (dlen + strlen(exe) + 2u < sizeof(cand)) {
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            strcpy(cand + dlen + 1u, exe);
        } else {
            cand[0] = '\0';
        }
        if (cand[0] && access(cand, X_OK) == 0) return true;
        if (!c) break;
        p = c + 1;
    }
    return false;
}

static bool mkdir_private(const char *path) {
    if (mkdir(path, 0700) == 0) return true;
    if (errno != EEXIST) return false;
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
        return false;
    }
    (void)chmod(path, 0700);
    return true;
}

static bool write_file_atomic(const char *path, const char *data, size_t len) {
    char tmp[1100];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%lu", path, (unsigned long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    bool ok = write_all(fd, data, len);
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

bool clc_plat_read_file(const char *path, size_t max_bytes, clc_buf_t *out) {
    out->len = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && max_bytes > 0 &&
        (uint64_t)st.st_size > (uint64_t)max_bytes) {
        (void)lseek(fd, st.st_size - (off_t)max_bytes, SEEK_SET);
    }
    char chunk[8192];
    size_t total = 0;
    for (;;) {
        size_t req = sizeof(chunk);
        if (max_bytes > 0 && total + req > max_bytes) {
            req = max_bytes - total;
            if (req == 0) break;
        }
        ssize_t n = read(fd, chunk, req);
        if (n < 0) { if (errno == EINTR) continue; close(fd); return false; }
        if (n == 0) break;
        if (!clc_buf_append(out, chunk, (size_t)n)) { close(fd); return false; }
        total += (size_t)n;
    }
    close(fd);
    return out->data ? true : clc_buf_append(out, "", 0);
}

bool clc_plat_self_exe(char *buf, size_t buf_sz) {
    if (!buf || buf_sz < 2) return false;
    ssize_t n = readlink("/proc/self/exe", buf, buf_sz - 1u);
    if (n <= 0 || (size_t)n >= buf_sz) { buf[0] = '\0'; return false; }
    buf[n] = '\0';
    return true;
}

/* ---- Clipboard (Wayland wl-copy / X11 xclip & xsel / OSC 52) ---- */

static bool run_clip_cmd(const char *const argv[], const char *data, size_t len) {
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return false; }
    if (pid == 0) {
        if (dup2(pfd[0], STDIN_FILENO) < 0) _exit(126);
        close(pfd[0]);
        close(pfd[1]);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            (void)dup2(dn, STDOUT_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pfd[0]);
    struct sigaction ign = {0}, old;
    ign.sa_handler = SIG_IGN;
    (void)sigaction(SIGPIPE, &ign, &old);
    bool wrote = write_all(pfd[1], data, len);
    close(pfd[1]);
    (void)sigaction(SIGPIPE, &old, NULL);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return wrote && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool copy_osc52(const char *data, size_t len) {
    clc_buf_t b64, seq;
    clc_buf_init(&b64);
    clc_buf_init(&seq);
    if (!clc_base64_encode((const unsigned char *)data, len, &b64)) {
        clc_buf_free(&b64);
        return false;
    }
    int fd = open("/dev/tty", O_WRONLY | O_NOCTTY);
    bool close_fd = true;
    if (fd < 0) {
        if (isatty(STDOUT_FILENO)) { fd = STDOUT_FILENO; close_fd = false; }
        else { clc_buf_free(&b64); return false; }
    }
    const char *tmux = getenv("TMUX");
    bool ok = (tmux && tmux[0])
        ? (clc_buf_append(&seq, "\033Ptmux;\033\033]52;c;", 15) &&
           clc_buf_append(&seq, b64.data, b64.len) &&
           clc_buf_append(&seq, "\007\033\\", 3))
        : (clc_buf_append(&seq, "\033]52;c;", 7) &&
           clc_buf_append(&seq, b64.data, b64.len) &&
           clc_buf_append(&seq, "\007", 1));
    if (ok) ok = write_all(fd, seq.data, seq.len);
    if (close_fd) close(fd);
    clc_buf_free(&seq);
    clc_buf_free(&b64);
    return ok;
}

bool clc_plat_clipboard_copy(const char *data, size_t len, bool force_osc52,
                             char *errbuf, size_t errbuf_sz) {
    if (force_osc52) {
        if (copy_osc52(data, len)) return true;
        snprintf(errbuf, errbuf_sz, "failed to write OSC 52 sequence to terminal");
        return false;
    }
    const char *wl = getenv("WAYLAND_DISPLAY");
    if (wl && wl[0] && find_in_path("wl-copy")) {
        if (len == 0) {
            const char *const av[] = { "wl-copy", "--clear", NULL };
            if (run_clip_cmd(av, "", 0)) return true;
        } else {
            const char *const av[] = { "wl-copy", "--type", "text/plain;charset=utf-8", NULL };
            if (run_clip_cmd(av, data, len)) return true;
        }
    }
    const char *x11 = getenv("DISPLAY");
    if (x11 && x11[0]) {
        if (find_in_path("xclip")) {
            const char *const av[] = { "xclip", "-selection", "clipboard", NULL };
            if (run_clip_cmd(av, data, len)) return true;
        }
        if (find_in_path("xsel")) {
            const char *const av[] = { "xsel", "--clipboard", "--input", NULL };
            if (run_clip_cmd(av, data, len)) return true;
        }
    }
    if (copy_osc52(data, len)) return true;
    snprintf(errbuf, errbuf_sz,
             "no clipboard tool found (install wl-clipboard for Wayland, or xclip/xsel for X11)");
    return false;
}

/* ---- Bounded Ring Buffer + OSC 7770 PTY Capture ---- */

typedef struct {
    char  *data;
    size_t cap, max_bytes, head, len;
    bool   wrapped;
} ring_t;

static void ring_reset(ring_t *r, bool shrink) {
    r->head = r->len = 0;
    r->wrapped = false;
    if (shrink && r->cap > 65536u) {
        char *p = realloc(r->data, 16384u);
        if (p) { r->data = p; r->cap = 16384u; }
    }
}

static void ring_append(ring_t *r, const char *src, size_t n) {
    if (n == 0 || r->max_bytes == 0) return;
    if (n >= r->max_bytes) {
        src += (n - r->max_bytes);
        n = r->max_bytes;
        if (r->cap < r->max_bytes) {
            char *p = realloc(r->data, r->max_bytes);
            if (!p) return;
            r->data = p; r->cap = r->max_bytes;
        }
        memcpy(r->data, src, n);
        r->head = 0; r->len = n; r->wrapped = true;
        return;
    }
    if (!r->wrapped && r->len + n <= r->max_bytes) {
        size_t need = r->len + n;
        if (need > r->cap) {
            size_t nc = r->cap ? r->cap : 4096u;
            while (nc < need) nc = (nc * 2u > r->max_bytes) ? r->max_bytes : (nc * 2u);
            char *p = realloc(r->data, nc);
            if (!p) return;
            r->data = p; r->cap = nc;
        }
        memcpy(r->data + r->len, src, n);
        r->len += n;
        return;
    }
    if (r->cap < r->max_bytes) {
        char *p = realloc(r->data, r->max_bytes);
        if (!p) return;
        r->data = p; r->cap = r->max_bytes;
    }
    for (size_t i = 0; i < n; i++) {
        size_t pos;
        if (r->len < r->max_bytes) {
            pos = (r->head + r->len) % r->max_bytes;
            r->len++;
        } else {
            pos = r->head;
            r->head = (r->head + 1u) % r->max_bytes;
            r->wrapped = true;
        }
        r->data[pos] = src[i];
    }
}

static void ring_save(const ring_t *r, const char *dir) {
    char path[1040], tmp[1100];
    snprintf(path, sizeof(path), "%s/last_out", dir);
    snprintf(tmp, sizeof(tmp), "%s/last_out.tmp.%lu", dir, (unsigned long)getpid());
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    bool ok = true;
    if (r->len > 0 && r->data) {
        if (!r->wrapped || r->head == 0) {
            ok = write_all(fd, r->data, r->len);
        } else {
            size_t first = r->max_bytes - r->head;
            if (first > r->len) first = r->len;
            ok = write_all(fd, r->data + r->head, first) &&
                 (r->len == first || write_all(fd, r->data, r->len - first));
        }
    }
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) (void)unlink(tmp);
}

typedef enum { P_NORM = 0, P_ESC, P_PREF, P_PAY, P_PAY_ESC } pstate_t;

typedef struct {
    pstate_t  st;
    char      hold[16];
    size_t    hold_len;
    clc_buf_t payload, out_batch, pending_cmd;
    ring_t    ring;
    bool      capturing;
    char      token[32], session_dir[1024];
} pty_cap_t;

static void cap_emit(pty_cap_t *c, const char *s, size_t n) {
    (void)clc_buf_append(&c->out_batch, s, n);
    if (c->capturing) ring_append(&c->ring, s, n);
}

static void cap_flush_hold(pty_cap_t *c) {
    if (c->hold_len > 0) { cap_emit(c, c->hold, c->hold_len); c->hold_len = 0; }
    c->st = P_NORM;
}

static void cap_handle_osc(pty_cap_t *c) {
    size_t tlen = strlen(c->token);
    if (!c->payload.data || c->payload.len < tlen + 2u ||
        memcmp(c->payload.data, c->token, tlen) != 0 || c->payload.data[tlen] != ';') {
        return;
    }
    const char *body = c->payload.data + tlen + 1u;
    size_t blen = c->payload.len - (tlen + 1u);
    if (blen >= 2u && body[0] == 'C' && body[1] == ';') {
        clc_buf_t tmp;
        clc_buf_init(&tmp);
        size_t clen = clc_trim_trailing_newlines(body + 2u, blen - 2u);
        if (clc_buf_append(&tmp, body + 2u, clen)) {
            char *tr = clc_trim_inplace(tmp.data);
            if (tr[0] && !clc_is_self_command(tr)) {
                c->pending_cmd.len = 0;
                if (clc_buf_append(&c->pending_cmd, tr, strlen(tr))) {
                    ring_reset(&c->ring, false);
                    c->capturing = true;
                }
            } else {
                c->capturing = false;
            }
        }
        clc_buf_free(&tmp);
    } else if (blen >= 1u && body[0] == 'D' && c->capturing) {
        char p[1040];
        snprintf(p, sizeof(p), "%s/last_cmd", c->session_dir);
        (void)write_file_atomic(p, c->pending_cmd.data ? c->pending_cmd.data : "",
                                c->pending_cmd.len);
        ring_save(&c->ring, c->session_dir);
        c->capturing = false;
        ring_reset(&c->ring, true);
    }
}

static void cap_feed(pty_cap_t *c, const char *buf, size_t len) {
    static const char pref[] = "7770;";
    c->out_batch.len = 0;
    for (size_t i = 0; i < len; i++) {
        char ch = buf[i];
        switch (c->st) {
        case P_NORM:
            if (ch == 0x1b) { c->hold[0] = ch; c->hold_len = 1; c->st = P_ESC; }
            else cap_emit(c, &ch, 1);
            break;
        case P_ESC:
            if (ch == ']') { c->hold[c->hold_len++] = ch; c->st = P_PREF; }
            else {
                cap_flush_hold(c);
                if (ch == 0x1b) { c->hold[0] = ch; c->hold_len = 1; c->st = P_ESC; }
                else cap_emit(c, &ch, 1);
            }
            break;
        case P_PREF: {
            size_t idx = c->hold_len - 2u;
            if (idx < 5u && ch == pref[idx]) {
                c->hold[c->hold_len++] = ch;
                if (idx == 4u) { c->hold_len = 0; c->payload.len = 0; c->st = P_PAY; }
            } else {
                cap_flush_hold(c);
                if (ch == 0x1b) { c->hold[0] = ch; c->hold_len = 1; c->st = P_ESC; }
                else cap_emit(c, &ch, 1);
            }
            break;
        }
        case P_PAY:
            if (ch == 0x07) { cap_handle_osc(c); c->payload.len = 0; c->st = P_NORM; }
            else if (ch == 0x1b) c->st = P_PAY_ESC;
            else if (c->payload.len < 65536u) (void)clc_buf_push(&c->payload, ch);
            else { c->payload.len = 0; c->st = P_NORM; }
            break;
        case P_PAY_ESC:
            if (ch == '\\') { cap_handle_osc(c); c->payload.len = 0; c->st = P_NORM; }
            else {
                if (c->payload.len + 2u < 65536u) {
                    (void)clc_buf_push(&c->payload, 0x1b);
                    (void)clc_buf_push(&c->payload, ch);
                }
                c->st = P_PAY;
            }
            break;
        }
    }
    if (c->out_batch.len > 0) (void)write_all(STDOUT_FILENO, c->out_batch.data, c->out_batch.len);
}

/* ---- PTY Shell Session ---- */

static volatile sig_atomic_t g_winch = 0, g_term = 0;
static void on_winch(int s) { (void)s; g_winch = 1; }
static void on_term(int s) { g_term = s; }

static void random_token(char *buf, size_t sz) {
    unsigned char raw[8] = {0};
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        if (read(fd, raw, sizeof(raw)) != (ssize_t)sizeof(raw)) {
            uint64_t s = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32);
            memcpy(raw, &s, sizeof(raw));
        }
        close(fd);
    }
    static const char hex[] = "0123456789abcdef";
    size_t pos = 0;
    for (size_t i = 0; i < sizeof(raw) && pos + 2u < sz; i++) {
        buf[pos++] = hex[(raw[i] >> 4) & 0xf];
        buf[pos++] = hex[raw[i] & 0xf];
    }
    buf[pos] = '\0';
}

static bool is_bash(const char *sh) {
    if (!sh || !sh[0]) return false;
    const char *b = strrchr(sh, '/');
    return strcmp(b ? b + 1 : sh, "bash") == 0;
}

static bool write_bash_rc(const char *dir, bool login, char *out_path, size_t sz) {
    snprintf(out_path, sz, "%s/bashrc", dir);
    char self_exe[1024];
    if (!clc_plat_self_exe(self_exe, sizeof(self_exe))) snprintf(self_exe, sizeof(self_exe), "clc");
    clc_buf_t rc;
    clc_buf_init(&rc);
    const char *hdr = login
        ? "[ -r /etc/profile ] && source /etc/profile\n"
          "if [ -r \"$HOME/.bash_profile\" ]; then source \"$HOME/.bash_profile\"\n"
          "elif [ -r \"$HOME/.bash_login\" ]; then source \"$HOME/.bash_login\"\n"
          "elif [ -r \"$HOME/.profile\" ]; then source \"$HOME/.profile\"; fi\n"
        : "[ -r /etc/bash.bashrc ] && source /etc/bash.bashrc\n"
          "[ -r \"$HOME/.bashrc\" ] && source \"$HOME/.bashrc\"\n";
    (void)clc_buf_append(&rc, hdr, strlen(hdr));
    (void)clc_buf_append(&rc, "eval \"$('", 9);
    for (const char *p = self_exe; *p; p++) {
        if (*p == '\'') (void)clc_buf_append(&rc, "'\\''", 4);
        else (void)clc_buf_push(&rc, *p);
    }
    (void)clc_buf_append(&rc, "' init bash)\"\n", 14);
    bool ok = write_file_atomic(out_path, rc.data ? rc.data : "", rc.len);
    clc_buf_free(&rc);
    return ok;
}

static void cleanup_dir(const char *dir) {
    char p[1100];
    snprintf(p, sizeof(p), "%s/last_cmd", dir); (void)unlink(p);
    snprintf(p, sizeof(p), "%s/last_out", dir); (void)unlink(p);
    snprintf(p, sizeof(p), "%s/bashrc", dir);   (void)unlink(p);
    (void)rmdir(dir);
}

static void exec_fallback(int argc, char **argv) {
    setenv("CLC_NO_WRAP", "1", 1);
    if (argc > 0 && argv[0] && argv[0][0]) execvp(argv[0], argv);
    const char *sh = getenv("SHELL");
    if (!sh || !sh[0]) sh = "/bin/sh";
    char *av[] = { (char *)sh, NULL };
    execvp(sh, av);
    _exit(127);
}

int clc_plat_pty_shell(int argc, char **argv) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    char base[900], sdir[1024];
    if (xdg && xdg[0] == '/') snprintf(base, sizeof(base), "%s/clc", xdg);
    else snprintf(base, sizeof(base), "/tmp/clc-%lu", (unsigned long)getuid());
    snprintf(sdir, sizeof(sdir), "%s/s-%lu-%lu", base, (unsigned long)getpid(), (unsigned long)time(NULL));
    if (!mkdir_private(base) || !mkdir_private(sdir)) exec_fallback(argc, argv);

    char token[32];
    random_token(token, sizeof(token));

    int mfd = posix_openpt(O_RDWR | O_NOCTTY);
    char *sname_p = (mfd >= 0 && grantpt(mfd) == 0 && unlockpt(mfd) == 0) ? ptsname(mfd) : NULL;
    if (!sname_p) {
        if (mfd >= 0) close(mfd);
        cleanup_dir(sdir);
        exec_fallback(argc, argv);
    }
    char sname[256];
    snprintf(sname, sizeof(sname), "%s", sname_p);

    bool is_tty = (isatty(STDIN_FILENO) == 1);
    struct termios orig_tio;
    struct winsize ws;
    bool have_tio = is_tty && (tcgetattr(STDIN_FILENO, &orig_tio) == 0);
    bool have_ws  = is_tty && (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0);

    pid_t child = fork();
    if (child < 0) { close(mfd); cleanup_dir(sdir); exec_fallback(argc, argv); }

    if (child == 0) {
        close(mfd);
        if (setsid() < 0) _exit(126);
        int sfd = open(sname, O_RDWR);
        if (sfd < 0) _exit(126);
#ifdef TIOCSCTTY
        (void)ioctl(sfd, TIOCSCTTY, 0);
#endif
        if (have_tio) (void)tcsetattr(sfd, TCSANOW, &orig_tio);
        if (have_ws)  (void)ioctl(sfd, TIOCSWINSZ, &ws);
        (void)dup2(sfd, STDIN_FILENO);
        (void)dup2(sfd, STDOUT_FILENO);
        (void)dup2(sfd, STDERR_FILENO);
        if (sfd > STDERR_FILENO) close(sfd);

        setenv("CLC_ACTIVE", "1", 1);
        setenv("CLC_SESSION", sdir, 1);
        setenv("CLC_TOKEN", token, 1);

        const char *tsh = (argc > 0 && argv[0] && argv[0][0]) ? argv[0] : getenv("SHELL");
        if (!tsh || !tsh[0]) tsh = "/bin/sh";
        bool bash_login = (argc == 2 && (strcmp(argv[1], "-l") == 0 || strcmp(argv[1], "--login") == 0));
        if (is_bash(tsh) && (argc <= 1 || bash_login)) {
            char rc[1100];
            if (write_bash_rc(sdir, bash_login, rc, sizeof(rc))) {
                char *av[] = { (char *)tsh, "--rcfile", rc, "-i", NULL };
                execvp(tsh, av);
            }
        }
        if (argc > 0 && argv[0] && argv[0][0]) execvp(argv[0], argv);
        char *av[] = { (char *)tsh, NULL };
        execvp(tsh, av);
        _exit(127);
    }

    if (have_tio) { struct termios raw = orig_tio; cfmakeraw(&raw); (void)tcsetattr(STDIN_FILENO, TCSANOW, &raw); }
    if (have_ws)  (void)ioctl(mfd, TIOCSWINSZ, &ws);

    struct sigaction sa_w = {0}, sa_t = {0};
    sa_w.sa_handler = on_winch; (void)sigaction(SIGWINCH, &sa_w, NULL);
    sa_t.sa_handler = on_term;  (void)sigaction(SIGTERM, &sa_t, NULL);
    (void)sigaction(SIGHUP, &sa_t, NULL);

    pty_cap_t cap = {0};
    cap.ring.max_bytes = CLC_MAX_OUTPUT;
    const char *emax = getenv("CLC_MAX_BYTES");
    if (emax && emax[0]) {
        unsigned long long v = strtoull(emax, NULL, 10);
        if (v >= 1024ull && v <= 128ull * 1024ull * 1024ull) cap.ring.max_bytes = (size_t)v;
    }
    snprintf(cap.token, sizeof(cap.token), "%s", token);
    snprintf(cap.session_dir, sizeof(cap.session_dir), "%s", sdir);

    struct pollfd fds[2] = { { STDIN_FILENO, POLLIN, 0 }, { mfd, POLLIN, 0 } };
    char io[8192];
    for (;;) {
        if (g_winch) {
            g_winch = 0;
            if (is_tty && ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0) (void)ioctl(mfd, TIOCSWINSZ, &ws);
        }
        if (g_term) { int s = (int)g_term; g_term = 0; (void)kill(child, s); }

        int rc = poll(fds, 2, (cap.st == P_ESC || cap.st == P_PREF) ? 20 : -1);
        if (rc < 0) { if (errno == EINTR) continue; break; }
        if (rc == 0) {
            cap.out_batch.len = 0;
            cap_flush_hold(&cap);
            if (cap.out_batch.len > 0) (void)write_all(STDOUT_FILENO, cap.out_batch.data, cap.out_batch.len);
            continue;
        }
        if (fds[0].fd >= 0 && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(STDIN_FILENO, io, sizeof(io));
            if (n > 0) { if (!write_all(mfd, io, (size_t)n)) break; }
            else if (n == 0 || (n < 0 && errno != EINTR)) fds[0].fd = -1;
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(mfd, io, sizeof(io));
            if (n > 0) cap_feed(&cap, io, (size_t)n);
            else if (n == 0 || (n < 0 && errno != EINTR)) break;
        }
    }

    if (cap.hold_len > 0) {
        cap.out_batch.len = 0;
        cap_flush_hold(&cap);
        if (cap.out_batch.len > 0) (void)write_all(STDOUT_FILENO, cap.out_batch.data, cap.out_batch.len);
    }
    if (have_tio) (void)tcsetattr(STDIN_FILENO, TCSANOW, &orig_tio);
    close(mfd);

    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}

    clc_buf_free(&cap.payload);
    clc_buf_free(&cap.out_batch);
    clc_buf_free(&cap.pending_cmd);
    free(cap.ring.data);
    cleanup_dir(sdir);

    return WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 0);
}
