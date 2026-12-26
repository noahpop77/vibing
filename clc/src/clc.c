#include "platform.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Dynamic Byte Buffer ---- */

void clc_buf_init(clc_buf_t *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void clc_buf_free(clc_buf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static bool buf_reserve(clc_buf_t *b, size_t extra) {
    if (extra > SIZE_MAX - b->len - 1u) return false;
    size_t need = b->len + extra + 1u;
    if (need <= b->cap) return true;
    size_t cap = b->cap ? b->cap : 256u;
    while (cap < need) {
        cap = (cap > SIZE_MAX / 2u) ? need : (cap * 2u);
    }
    char *p = realloc(b->data, cap);
    if (!p) return false;
    b->data = p;
    b->cap = cap;
    return true;
}

bool clc_buf_append(clc_buf_t *b, const void *src, size_t n) {
    if (!buf_reserve(b, n)) return false;
    if (n > 0) {
        memcpy(b->data + b->len, src, n);
        b->len += n;
    }
    b->data[b->len] = '\0';
    return true;
}

bool clc_buf_push(clc_buf_t *b, char c) {
    return clc_buf_append(b, &c, 1);
}

char *clc_trim_inplace(char *s) {
    if (!s) return s;
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1u])) s[--n] = '\0';
    return s;
}

size_t clc_trim_trailing_newlines(const char *data, size_t len) {
    while (len > 0 && (data[len - 1u] == '\n' || data[len - 1u] == '\r')) len--;
    return len;
}

bool clc_base64_encode(const unsigned char *in, size_t len, clc_buf_t *out) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    out->len = 0;
    if (!buf_reserve(out, ((len + 2u) / 3u) * 4u)) return false;
    for (size_t i = 0; i < len; i += 3u) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1u < len) v |= ((uint32_t)in[i + 1u]) << 8;
        if (i + 2u < len) v |= (uint32_t)in[i + 2u];
        out->data[out->len++] = tbl[(v >> 18) & 0x3fu];
        out->data[out->len++] = tbl[(v >> 12) & 0x3fu];
        out->data[out->len++] = (i + 1u < len) ? tbl[(v >> 6) & 0x3fu] : '=';
        out->data[out->len++] = (i + 2u < len) ? tbl[v & 0x3fu] : '=';
    }
    out->data[out->len] = '\0';
    return true;
}

/* ---- Self-Command Filter (so running clc doesn't overwrite last command) ---- */

static bool is_env_assign(const char *tok, size_t len) {
    const char *eq = memchr(tok, '=', len);
    if (!eq || eq == tok || !(isalpha((unsigned char)tok[0]) || tok[0] == '_')) {
        return false;
    }
    for (const char *p = tok + 1; p < eq; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_')) return false;
    }
    return true;
}

bool clc_is_self_command(const char *cmd) {
    if (!cmd) return true;
    const char *p = cmd;
    for (;;) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) return true;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p) && *p != ';' && *p != '|' && *p != '&') {
            p++;
        }
        size_t len = (size_t)(p - start);
        if (len == 0) return false;
        if (is_env_assign(start, len)) continue;
        if ((len == 7 && memcmp(start, "command", 7) == 0) ||
            (len == 4 && memcmp(start, "exec", 4) == 0)) {
            continue;
        }
        const char *base = start;
        for (size_t i = 0; i < len; i++) {
            if (start[i] == '/' || start[i] == '\\') base = start + i + 1;
        }
        return ((size_t)((start + len) - base) == 3u && memcmp(base, "clc", 3) == 0);
    }
}

/* ---- ANSI / VT100 Terminal Output Cleaner ---- */

typedef enum {
    ST_TEXT = 0, ST_ESC, ST_CSI, ST_OSC, ST_OSC_ESC, ST_STR, ST_STR_ESC, ST_CHARSET
} ansi_state_t;

static void handle_csi(const char *seq, size_t seq_len, char fin,
                       bool *alt_screen, clc_buf_t *line, size_t *col) {
    if ((fin == 'h' || fin == 'l') && seq_len >= 2 && seq[0] == '?') {
        const char *p = seq + 1, *end = seq + seq_len;
        while (p < end) {
            unsigned long m = 0;
            bool dig = false;
            while (p < end && isdigit((unsigned char)*p)) {
                m = m * 10u + (unsigned long)(*p++ - '0');
                dig = true;
            }
            if (dig && (m == 1049 || m == 1047 || m == 47)) {
                *alt_screen = (fin == 'h');
            }
            if (p < end && *p == ';') p++; else break;
        }
        return;
    }
    if (*alt_screen) return;
    if (fin == 'K') {
        int param = (seq_len > 0 && isdigit((unsigned char)seq[0])) ? atoi(seq) : 0;
        if (param == 0 && *col < line->len) line->len = *col;
        else if (param == 2) { line->len = 0; *col = 0; }
    } else if (fin == 'G') {
        int t = (seq_len > 0 && isdigit((unsigned char)seq[0])) ? atoi(seq) : 1;
        *col = (t <= 1) ? 0 : (((size_t)(t - 1) <= line->len) ? (size_t)(t - 1) : line->len);
    }
}

static bool clean_terminal_output(const char *in, size_t in_len, clc_buf_t *out) {
    out->len = 0;
    clc_buf_t line;
    clc_buf_init(&line);

    ansi_state_t st = ST_TEXT;
    bool alt_screen = false;
    size_t col = 0;
    char csi[64];
    size_t csi_len = 0;

    for (size_t i = 0; i < in_len; i++) {
        unsigned char ch = (unsigned char)in[i];
        switch (st) {
        case ST_TEXT:
            if (ch == 0x1b) {
                st = ST_ESC;
            } else if (alt_screen) {
                /* Skip TUI alternate-screen output (vim, less, htop). */
            } else if (ch == '\r') {
                if (i + 1u < in_len && in[i + 1u] == '\n') {
                    if (!clc_buf_append(out, line.data, line.len) || !clc_buf_push(out, '\n')) {
                        clc_buf_free(&line);
                        return false;
                    }
                    line.len = 0;
                    col = 0;
                    i++;
                } else {
                    col = 0;
                }
            } else if (ch == '\n') {
                if (!clc_buf_append(out, line.data, line.len) || !clc_buf_push(out, '\n')) {
                    clc_buf_free(&line);
                    return false;
                }
                line.len = 0;
                col = 0;
            } else if (ch == '\b') {
                if (col > 0) col--;
            } else if (ch == '\t' || ch >= 0x20) {
                if (col < line.len) {
                    line.data[col] = (char)ch;
                } else if (!clc_buf_push(&line, (char)ch)) {
                    clc_buf_free(&line);
                    return false;
                }
                col++;
            }
            break;
        case ST_ESC:
            if (ch == '[') { st = ST_CSI; csi_len = 0; }
            else if (ch == ']') st = ST_OSC;
            else if (ch == 'P' || ch == 'X' || ch == '^' || ch == '_') st = ST_STR;
            else if (ch == '(' || ch == ')' || ch == '*' || ch == '+' ||
                     ch == '-' || ch == '.' || ch == '/' || ch == '#') st = ST_CHARSET;
            else st = ST_TEXT;
            break;
        case ST_CHARSET:
            st = ST_TEXT;
            break;
        case ST_CSI:
            if (ch >= 0x40 && ch <= 0x7e) {
                csi[csi_len] = '\0';
                handle_csi(csi, csi_len, (char)ch, &alt_screen, &line, &col);
                st = ST_TEXT;
            } else if (csi_len + 1u < sizeof(csi)) {
                csi[csi_len++] = (char)ch;
            }
            break;
        case ST_OSC:
            if (ch == 0x07) st = ST_TEXT;
            else if (ch == 0x1b) st = ST_OSC_ESC;
            break;
        case ST_OSC_ESC:
            st = (ch == '\\') ? ST_TEXT : (ch == 0x1b ? ST_OSC_ESC : ST_OSC);
            break;
        case ST_STR:
            if (ch == 0x1b) st = ST_STR_ESC;
            break;
        case ST_STR_ESC:
            st = (ch == '\\') ? ST_TEXT : (ch == 0x1b ? ST_STR_ESC : ST_STR);
            break;
        }
    }

    bool ok = (line.len == 0) || clc_buf_append(out, line.data, line.len);
    clc_buf_free(&line);
    if (ok && !out->data) ok = clc_buf_append(out, "", 0);
    return ok;
}

/* ---- Session State & Shell History Fallback ---- */

static bool read_session_file(const char *name, size_t max_bytes, clc_buf_t *out) {
    const char *dir = getenv("CLC_SESSION");
    if (!dir || !dir[0]) return false;
    char path[1024];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, name);
    return (n > 0 && (size_t)n < sizeof(path)) && clc_plat_read_file(path, max_bytes, out);
}

static bool is_bash_ts(const char *s, size_t n) {
    if (n < 2 || s[0] != '#') return false;
    for (size_t i = 1; i < n; i++) {
        if (!isdigit((unsigned char)s[i])) return false;
    }
    return true;
}

static bool read_history_fallback(clc_buf_t *out) {
    const char *sh = getenv("SHELL");
    const char *base = sh ? strrchr(sh, '/') : NULL;
    base = base ? (base + 1) : (sh ? sh : "bash");
    bool is_zsh = (strcmp(base, "zsh") == 0);
    bool is_fish = (strcmp(base, "fish") == 0);

    char path[1024] = {0};
    const char *hf = getenv("HISTFILE");
    if (hf && hf[0]) {
        snprintf(path, sizeof(path), "%s", hf);
        if (strstr(hf, "zsh")) is_zsh = true;
        else if (strstr(hf, "fish")) is_fish = true;
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return false;
        if (is_zsh) snprintf(path, sizeof(path), "%s/.zsh_history", home);
        else if (is_fish) snprintf(path, sizeof(path), "%s/.local/share/fish/fish_history", home);
        else snprintf(path, sizeof(path), "%s/.bash_history", home);
    }

    clc_buf_t raw;
    clc_buf_init(&raw);
    if (!clc_plat_read_file(path, 4u * 1024u * 1024u, &raw) || raw.len == 0) {
        clc_buf_free(&raw);
        return false;
    }

    bool found = false;
    size_t end = raw.len;
    while (end > 0 && !found) {
        while (end > 0 && (raw.data[end - 1u] == '\n' || raw.data[end - 1u] == '\r')) end--;
        if (end == 0) break;
        size_t start = end;
        while (start > 0 && raw.data[start - 1u] != '\n') start--;

        const char *line = raw.data + start;
        size_t llen = end - start;
        end = start;

        if (is_fish) {
            if (llen <= 7 || memcmp(line, "- cmd: ", 7) != 0) continue;
            line += 7;
            llen -= 7;
        } else if (is_zsh) {
            if (llen > 4 && line[0] == ':' && line[1] == ' ') {
                const char *semi = memchr(line + 2, ';', llen - 2);
                if (semi) { llen -= (size_t)((semi + 1) - line); line = semi + 1; }
            }
        } else if (is_bash_ts(line, llen)) {
            continue;
        }

        clc_buf_t tmp;
        clc_buf_init(&tmp);
        if (clc_buf_append(&tmp, line, llen)) {
            const char *t = clc_trim_inplace(tmp.data);
            if (t[0] && !clc_is_self_command(t)) {
                out->len = 0;
                found = clc_buf_append(out, t, strlen(t));
            }
        }
        clc_buf_free(&tmp);
    }

    clc_buf_free(&raw);
    return found;
}

static bool get_last_command(clc_buf_t *out) {
    if (read_session_file("last_cmd", 64u * 1024u, out) && out->len > 0) {
        out->len = clc_trim_trailing_newlines(out->data, out->len);
        out->data[out->len] = '\0';
        return true;
    }
    return read_history_fallback(out);
}

/* ---- Shell Integration (`clc init <bash|zsh|fish>`) ---- */

static void print_quoted(const char *s) {
    putchar('\'');
    for (; *s; s++) {
        if (*s == '\'') fputs("'\\''", stdout);
        else putchar(*s);
    }
    putchar('\'');
}

static int cmd_init(int argc, char **argv) {
    if (argc < 1) {
        fprintf(stderr, "clc: usage: clc init <bash|zsh|fish>\n");
        return 2;
    }
    const char *sh = argv[0];
    char self_exe[1024];
    bool have_self = clc_plat_self_exe(self_exe, sizeof(self_exe));

    if (strcmp(sh, "bash") == 0) {
        fputs(
            "if [ -z \"${CLC_ACTIVE:-}\" ] && [ -z \"${CLC_NO_WRAP:-}\" ] && "
            "[ -t 0 ] && [ -t 1 ] && [[ $- == *i* ]]; then\n"
            "    __clc_bin=\"\"\n"
            "    if command -v clc >/dev/null 2>&1; then __clc_bin=\"clc\"\n",
            stdout);
        if (have_self) {
            fputs("    elif [ -x ", stdout);
            print_quoted(self_exe);
            fputs(" ]; then __clc_bin=", stdout);
            print_quoted(self_exe);
            putchar('\n');
        }
        fputs(
            "    fi\n"
            "    if [ -n \"$__clc_bin\" ]; then\n"
            "        if shopt -q login_shell 2>/dev/null; then\n"
            "            exec \"$__clc_bin\" shell -- \"${BASH:-bash}\" -l\n"
            "        else\n"
            "            exec \"$__clc_bin\" shell -- \"${BASH:-bash}\"\n"
            "        fi\n"
            "    fi\n"
            "fi\n"
            "__clc_ps0() {\n"
            "    local cmd\n"
            "    cmd=$(HISTTIMEFORMAT='' builtin history 1 2>/dev/null)\n"
            "    cmd=\"${cmd#\"${cmd%%[![:space:]]*}\"}\"\n"
            "    cmd=\"${cmd#*[[:space:]]}\"\n"
            "    cmd=\"${cmd#\"${cmd%%[![:space:]]*}\"}\"\n"
            "    cmd=\"${cmd//$'\\007'/}\"\n"
            "    [ -n \"$cmd\" ] && [ -n \"${CLC_ACTIVE:-}\" ] && "
            "printf '\\033]7770;%s;C;%s\\007' \"$CLC_TOKEN\" \"$cmd\"\n"
            "}\n"
            "__clc_precmd() {\n"
            "    local ec=$?\n"
            "    [ -n \"${CLC_ACTIVE:-}\" ] && "
            "printf '\\033]7770;%s;D\\007' \"$CLC_TOKEN\" > /dev/tty 2>/dev/null\n"
            "    return $ec\n"
            "}\n"
            "case \"${PS0:-}\" in *'__clc_ps0'*) ;; *) PS0=\"${PS0:-}\\$(__clc_ps0)\" ;; esac\n"
            "if [[ \"$(declare -p PROMPT_COMMAND 2>/dev/null)\" == \"declare -a\"* ]]; then\n"
            "    [[ \" ${PROMPT_COMMAND[*]} \" == *\" __clc_precmd \"* ]] || "
            "PROMPT_COMMAND=(__clc_precmd \"${PROMPT_COMMAND[@]}\")\n"
            "else\n"
            "    case \";${PROMPT_COMMAND:-};\" in\n"
            "        *\";__clc_precmd;\"*) ;;\n"
            "        *) PROMPT_COMMAND=\"__clc_precmd${PROMPT_COMMAND:+; $PROMPT_COMMAND}\" ;;\n"
            "    esac\n"
            "fi\n",
            stdout);
        return 0;
    }

    if (strcmp(sh, "zsh") == 0) {
        fputs(
            "if [ -z \"${CLC_ACTIVE:-}\" ] && [ -z \"${CLC_NO_WRAP:-}\" ] && "
            "[ -t 0 ] && [ -t 1 ] && [[ -o interactive ]]; then\n"
            "    __clc_bin=\"\"\n"
            "    if command -v clc >/dev/null 2>&1; then __clc_bin=\"clc\"\n",
            stdout);
        if (have_self) {
            fputs("    elif [ -x ", stdout);
            print_quoted(self_exe);
            fputs(" ]; then __clc_bin=", stdout);
            print_quoted(self_exe);
            putchar('\n');
        }
        fputs(
            "    fi\n"
            "    if [ -n \"$__clc_bin\" ]; then\n"
            "        if [[ -o login ]]; then exec \"$__clc_bin\" shell -- \"${SHELL:-zsh}\" -l\n"
            "        else exec \"$__clc_bin\" shell -- \"${SHELL:-zsh}\"; fi\n"
            "    fi\n"
            "fi\n"
            "__clc_preexec() {\n"
            "    [ -n \"${CLC_ACTIVE:-}\" ] && "
            "printf '\\033]7770;%s;C;%s\\007' \"$CLC_TOKEN\" \"${1//$'\\007'/}\" > /dev/tty 2>/dev/null\n"
            "}\n"
            "__clc_precmd() {\n"
            "    local ec=$?\n"
            "    [ -n \"${CLC_ACTIVE:-}\" ] && "
            "printf '\\033]7770;%s;D\\007' \"$CLC_TOKEN\" > /dev/tty 2>/dev/null\n"
            "    return $ec\n"
            "}\n"
            "(( ${precmd_functions[(Ie)__clc_precmd]} == 0 )) && precmd_functions=(__clc_precmd $precmd_functions)\n"
            "(( ${preexec_functions[(Ie)__clc_preexec]} == 0 )) && preexec_functions+=(__clc_preexec)\n",
            stdout);
        return 0;
    }

    if (strcmp(sh, "fish") == 0) {
        fputs(
            "if not set -q CLC_ACTIVE; and not set -q CLC_NO_WRAP; "
            "and status is-interactive; and test -t 0; and test -t 1\n"
            "    set -l __clc_bin \"\"\n"
            "    if command -q clc; set __clc_bin clc\n",
            stdout);
        if (have_self) {
            fputs("    else if test -x ", stdout);
            print_quoted(self_exe);
            fputs("; set __clc_bin ", stdout);
            print_quoted(self_exe);
            putchar('\n');
        }
        fputs(
            "    end\n"
            "    if test -n \"$__clc_bin\"\n"
            "        if status is-login; exec $__clc_bin shell -- (status fish-path) -l\n"
            "        else; exec $__clc_bin shell -- (status fish-path); end\n"
            "    end\n"
            "end\n"
            "function __clc_preexec --on-event fish_preexec\n"
            "    set -q CLC_ACTIVE; and printf '\\033]7770;%s;C;%s\\007' \"$CLC_TOKEN\" "
            "(string replace -a \\a '' -- \"$argv[1]\") > /dev/tty 2>/dev/null\n"
            "end\n"
            "function __clc_postexec --on-event fish_postexec\n"
            "    set -q CLC_ACTIVE; and printf '\\033]7770;%s;D\\007' \"$CLC_TOKEN\" > /dev/tty 2>/dev/null\n"
            "end\n",
            stdout);
        return 0;
    }

    fprintf(stderr, "clc: unsupported shell '%s' (supported: bash, zsh, fish)\n", sh);
    return 2;
}

/* ---- CLI Entry Point ---- */

static void print_help(void) {
    printf(
        "clc %s - copy last command (or its output) to the system clipboard\n\n"
        "Usage:\n"
        "  clc [OPTIONS]\n"
        "  clc init <bash|zsh|fish>\n"
        "  clc shell [--] [shell [args...]]\n\n"
        "Options:\n"
        "  -o, --out        Copy the printed output of the last command\n"
        "      --raw        Keep raw ANSI escape sequences (with --out)\n"
        "  -n, --no-copy    Print to stdout without copying to clipboard\n"
        "      --osc52      Force OSC 52 terminal escape sequence\n"
        "  -q, --quiet      Suppress 'Copied: ...' output\n"
        "  -h, --help       Show this help message\n"
        "  -V, --version    Show version\n\n"
        "Setup (add to ~/.bashrc, ~/.zshrc, or config.fish):\n"
        "  Bash:  eval \"$(clc init bash)\"\n"
        "  Zsh:   eval \"$(clc init zsh)\"\n"
        "  Fish:  clc init fish | source\n",
        CLC_VERSION);
}

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "init") == 0) {
        return cmd_init(argc - 2, argv + 2);
    }
    if (argc >= 2 && strcmp(argv[1], "shell") == 0) {
        int n = argc - 2;
        char **a = argv + 2;
        if (n > 0 && strcmp(a[0], "--") == 0) { n--; a++; }
        return clc_plat_pty_shell(n, a);
    }

    bool copy_out = false, keep_raw = false, no_copy = false;
    bool force_osc52 = false, quiet = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "-o") == 0 || strcmp(arg, "--out") == 0) copy_out = true;
        else if (strcmp(arg, "--raw") == 0) keep_raw = true;
        else if (strcmp(arg, "-n") == 0 || strcmp(arg, "--no-copy") == 0) no_copy = true;
        else if (strcmp(arg, "--osc52") == 0) force_osc52 = true;
        else if (strcmp(arg, "-q") == 0 || strcmp(arg, "--quiet") == 0) quiet = true;
        else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) { print_help(); return 0; }
        else if (strcmp(arg, "-V") == 0 || strcmp(arg, "--version") == 0) {
            printf("clc %s\n", CLC_VERSION);
            return 0;
        } else if (arg[0] == '-' && arg[1] != '-' && arg[1] != '\0') {
            for (size_t j = 1; arg[j]; j++) {
                switch (arg[j]) {
                case 'o': copy_out = true; break;
                case 'n': no_copy = true; break;
                case 'q': quiet = true; break;
                case 'h': print_help(); return 0;
                case 'V': printf("clc %s\n", CLC_VERSION); return 0;
                default:
                    fprintf(stderr, "clc: unknown option '-%c' (try --help)\n", arg[j]);
                    return 2;
                }
            }
        } else {
            fprintf(stderr, "clc: unknown argument '%s' (try --help)\n", arg);
            return 2;
        }
    }

    clc_buf_t payload;
    clc_buf_init(&payload);

    if (!copy_out) {
        if (!get_last_command(&payload) || payload.len == 0) {
            fprintf(stderr, "clc: no previous command found\n");
            clc_buf_free(&payload);
            return 1;
        }
    } else {
        clc_buf_t raw;
        clc_buf_init(&raw);
        if (!read_session_file("last_out", CLC_MAX_OUTPUT, &raw)) {
            if (!getenv("CLC_ACTIVE")) {
                fprintf(stderr,
                        "clc: output capture is not active in this shell\n"
                        "hint: run 'clc shell' or add 'eval \"$(clc init bash)\"' to ~/.bashrc\n");
            } else {
                fprintf(stderr, "clc: no recorded command output yet in this session\n");
            }
            clc_buf_free(&raw);
            clc_buf_free(&payload);
            return 1;
        }
        if (keep_raw) {
            (void)clc_buf_append(&payload, raw.data ? raw.data : "", raw.len);
        } else {
            if (!clean_terminal_output(raw.data ? raw.data : "", raw.len, &payload)) {
                fprintf(stderr, "clc: out of memory\n");
                clc_buf_free(&raw);
                clc_buf_free(&payload);
                return 1;
            }
            payload.len = clc_trim_trailing_newlines(payload.data, payload.len);
            payload.data[payload.len] = '\0';
        }
        clc_buf_free(&raw);
    }

    if (no_copy) {
        if (payload.len > 0) (void)fwrite(payload.data, 1, payload.len, stdout);
        if (payload.len == 0 || payload.data[payload.len - 1u] != '\n') putchar('\n');
        clc_buf_free(&payload);
        return 0;
    }

    char err[256] = {0};
    if (!clc_plat_clipboard_copy(payload.data ? payload.data : "", payload.len,
                                 force_osc52, err, sizeof(err))) {
        fprintf(stderr, "clc: %s\n", err[0] ? err : "failed to copy to clipboard");
        clc_buf_free(&payload);
        return 1;
    }

    if (!quiet) {
        if (payload.len == 0) {
            puts("Copied: (empty)");
        } else {
            const size_t limit = 4096u;
            fputs("Copied: ", stdout);
            if (payload.len > limit) {
                (void)fwrite(payload.data, 1, limit, stdout);
                printf("\n... (%zu bytes total)\n", payload.len);
            } else {
                (void)fwrite(payload.data, 1, payload.len, stdout);
                if (payload.data[payload.len - 1u] != '\n') putchar('\n');
            }
        }
    }

    clc_buf_free(&payload);
    return 0;
}
