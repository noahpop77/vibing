#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "zdrive.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define ZD_MAX_FILE_SIZE (2u * 1024u * 1024u)
#define ZD_MAX_DEPTH     8

static char *zd_strdup(const char *s) {
    size_t n = strlen(s);
    char *p = malloc(n + 1u);
    if (p) memcpy(p, s, n + 1u);
    return p;
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1u])) s[--n] = '\0';
    return s;
}

static bool expand_tilde(const char *in, char *out, size_t out_sz) {
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return false;
        int n = snprintf(out, out_sz, "%s%s", home, in + 1);
        return n > 0 && (size_t)n < out_sz;
    }
    int n = snprintf(out, out_sz, "%s", in);
    return n > 0 && (size_t)n < out_sz;
}

static void strip_trailing_slashes(char *path) {
    size_t n = strlen(path);
    while (n > 1 && path[n - 1u] == '/') {
        path[--n] = '\0';
    }
}

static void canonicalize_dir_inplace(char *path, size_t path_sz) {
    char *resolved = realpath(path, NULL);
    if (resolved) {
        if (strlen(resolved) < path_sz) {
            strcpy(path, resolved);
            strip_trailing_slashes(path);
        }
        free(resolved);
    }
}

bool zd_path_within_dir(const char *root_dir, const char *candidate_path) {
    char *r_root = realpath(root_dir, NULL);
    char *r_cand = realpath(candidate_path, NULL);
    if (!r_root || !r_cand) {
        free(r_root);
        free(r_cand);
        return false;
    }
    size_t rlen = strlen(r_root);
    bool inside = (strcmp(r_cand, r_root) == 0) ||
                  (strncmp(r_cand, r_root, rlen) == 0 &&
                   (r_root[rlen - 1u] == '/' || r_cand[rlen] == '/'));
    free(r_root);
    free(r_cand);
    return inside;
}

/* ---- Config Loader (~/.config/zdrive/config) ---- */

static const char ZD_CONFIG_HELP[] =
    "\nRequired parameters:\n"
    "  note-location   = ~/path/to/notes              Directory containing your .md notes\n"
    "\nOptional parameters:\n"
    "  editor          = vi                           Editor for new/edit (falls back to $VISUAL, $EDITOR, vi)\n"
    "  template        = ~/.config/zdrive/template.md Template for new notes (auto-loaded if present)\n"
    "  show-categories = true                         Show subfolder names as [category] tags (true/false)\n"
    "  sort            = title                        Sort order (title or filename)";

bool zd_config_load(zd_config_t *cfg, const char *override_dir,
                    char *errbuf, size_t errbuf_sz) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->show_categories = true;
    cfg->sort_mode = SORT_TITLE;

    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(cfg->config_path, sizeof(cfg->config_path), "%s/zdrive/config", xdg);
        snprintf(cfg->template_path, sizeof(cfg->template_path), "%s/zdrive/template.md", xdg);
    } else if (home && home[0]) {
        snprintf(cfg->config_path, sizeof(cfg->config_path), "%s/.config/zdrive/config", home);
        snprintf(cfg->template_path, sizeof(cfg->template_path), "%s/.config/zdrive/template.md", home);
    }

    if (override_dir && override_dir[0]) {
        if (!expand_tilde(override_dir, cfg->note_dir, sizeof(cfg->note_dir))) {
            snprintf(errbuf, errbuf_sz, "invalid directory path: %s", override_dir);
            return false;
        }
        strip_trailing_slashes(cfg->note_dir);
        canonicalize_dir_inplace(cfg->note_dir, sizeof(cfg->note_dir));
        /* Still read optional editor/template/sort from config if it exists. */
    }

    if (!cfg->config_path[0]) {
        snprintf(errbuf, errbuf_sz, "cannot determine config path (HOME is not set)");
        return false;
    }

    FILE *f = cfg->config_path[0] ? fopen(cfg->config_path, "r") : NULL;
    if (!f) {
        if (override_dir && override_dir[0]) {
            /* Config file is optional when -d override is provided. */
            const char *env_ed = getenv("VISUAL");
            if (!env_ed || !env_ed[0]) env_ed = getenv("EDITOR");
            snprintf(cfg->editor, sizeof(cfg->editor), "%s",
                     (env_ed && env_ed[0]) ? env_ed : "vi");
            return true;
        }
        snprintf(errbuf, errbuf_sz,
                 "config file not found at %s\n"
                 "Create it with the following options:\n%s",
                 cfg->config_path[0] ? cfg->config_path : "~/.config/zdrive/config",
                 ZD_CONFIG_HELP);
        return false;
    }

    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        char *s = trim_ws(line);
        if (s[0] == '\0' || s[0] == '#') continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_ws(s);
        char *val = trim_ws(eq + 1);

        /* Strip optional matching quotes around value. */
        size_t vlen = strlen(val);
        if (vlen >= 2 &&
            ((val[0] == '"' && val[vlen - 1u] == '"') ||
             (val[0] == '\'' && val[vlen - 1u] == '\''))) {
            val[vlen - 1u] = '\0';
            val++;
        }

        if (strcmp(key, "note-location") == 0 || strcmp(key, "note_location") == 0) {
            if (!override_dir || !override_dir[0]) {
                if (!expand_tilde(val, cfg->note_dir, sizeof(cfg->note_dir))) {
                    fclose(f);
                    snprintf(errbuf, errbuf_sz, "invalid note-location in %s", cfg->config_path);
                    return false;
                }
                strip_trailing_slashes(cfg->note_dir);
            }
        } else if (strcmp(key, "editor") == 0) {
            if (val[0]) {
                snprintf(cfg->editor, sizeof(cfg->editor), "%s", val);
            }
        } else if (strcmp(key, "template") == 0 || strcmp(key, "template-location") == 0) {
            if (val[0]) {
                (void)expand_tilde(val, cfg->template_path, sizeof(cfg->template_path));
            }
        } else if (strcmp(key, "show-categories") == 0 || strcmp(key, "show_categories") == 0) {
            cfg->show_categories = (strcasecmp(val, "false") != 0 && strcmp(val, "0") != 0);
        } else if (strcmp(key, "sort") == 0) {
            if (strcasecmp(val, "filename") == 0 || strcasecmp(val, "file") == 0) {
                cfg->sort_mode = SORT_FILENAME;
            } else {
                cfg->sort_mode = SORT_TITLE;
            }
        }
    }
    fclose(f);

    if (!cfg->editor[0]) {
        const char *env_ed = getenv("VISUAL");
        if (!env_ed || !env_ed[0]) env_ed = getenv("EDITOR");
        snprintf(cfg->editor, sizeof(cfg->editor), "%s",
                 (env_ed && env_ed[0]) ? env_ed : "vi");
    }

    if (!cfg->note_dir[0]) {
        snprintf(errbuf, errbuf_sz,
                 "'note-location' is missing in %s\n%s",
                 cfg->config_path, ZD_CONFIG_HELP);
        return false;
    }
    canonicalize_dir_inplace(cfg->note_dir, sizeof(cfg->note_dir));
    return true;
}

/* ---- Markdown File Parsing ---- */

static bool has_md_ext(const char *name) {
    size_t n = strlen(name);
    if (n > 3 && strcasecmp(name + n - 3, ".md") == 0) return true;
    if (n > 9 && strcasecmp(name + n - 9, ".markdown") == 0) return true;
    return false;
}

static char *stem_from_filename(const char *name) {
    const char *dot = strrchr(name, '.');
    size_t len = dot ? (size_t)(dot - name) : strlen(name);
    char *s = malloc(len + 1u);
    if (!s) return NULL;
    memcpy(s, name, len);
    s[len] = '\0';
    return s;
}

static char *read_file_text(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    if (sz > ZD_MAX_FILE_SIZE) sz = ZD_MAX_FILE_SIZE;

    char *buf = malloc(sz + 1u);
    if (!buf) { close(fd); return NULL; }

    size_t off = 0;
    while (off < sz) {
        ssize_t r = read(fd, buf + off, sz - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return NULL;
        }
        if (r == 0) break;
        off += (size_t)r;
    }
    close(fd);

    /* Normalize CRLF -> LF in place for clean rendering. */
    size_t w = 0;
    for (size_t i = 0; i < off; i++) {
        if (buf[i] == '\r' && i + 1u < off && buf[i + 1u] == '\n') continue;
        if (buf[i] == '\0') continue;
        buf[w++] = buf[i];
    }
    buf[w] = '\0';
    return buf;
}

static void parse_markdown_meta(const char *content, const char *filename,
                                char **out_title, char **out_first_cmd) {
    char *title = NULL;
    char *cmd = NULL;

    bool in_fence = false;
    const char *cmd_start = NULL;
    const char *p = content;

    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        const char *next = eol ? (eol + 1) : (p + len);

        /* Trim leading spaces for fence detection (up to 3 spaces). */
        const char *s = p;
        size_t slen = len;
        size_t lead = 0;
        while (lead < 3 && slen > 0 && *s == ' ') { s++; slen--; lead++; }

        if (slen >= 3 && s[0] == '`' && s[1] == '`' && s[2] == '`') {
            if (!in_fence) {
                in_fence = true;
                if (!cmd) cmd_start = next;
            } else {
                in_fence = false;
                if (!cmd && cmd_start && p >= cmd_start) {
                    size_t clen = (size_t)(p - cmd_start);
                    while (clen > 0 && (cmd_start[clen - 1u] == '\n' || cmd_start[clen - 1u] == '\r')) {
                        clen--;
                    }
                    cmd = malloc(clen + 1u);
                    if (cmd) {
                        memcpy(cmd, cmd_start, clen);
                        cmd[clen] = '\0';
                    }
                }
            }
        } else if (!in_fence && !title && slen >= 2 && s[0] == '#' && s[1] == ' ') {
            const char *t = s + 2;
            size_t tlen = slen - 2;
            while (tlen > 0 && isspace((unsigned char)*t)) { t++; tlen--; }
            while (tlen > 0 && (isspace((unsigned char)t[tlen - 1u]) || t[tlen - 1u] == '#')) {
                tlen--;
            }
            if (tlen > 0) {
                title = malloc(tlen + 1u);
                if (title) {
                    memcpy(title, t, tlen);
                    title[tlen] = '\0';
                }
            }
        }

        p = next;
    }

    if (!title) title = stem_from_filename(filename);
    if (!cmd) cmd = zd_strdup("");
    *out_title = title ? title : zd_strdup(filename);
    *out_first_cmd = cmd ? cmd : zd_strdup("");
}

static bool notes_push(zd_notes_t *notes, zd_note_t note) {
    if (notes->count == notes->cap) {
        size_t nc = notes->cap ? notes->cap * 2u : 32u;
        zd_note_t *p = realloc(notes->items, nc * sizeof(zd_note_t));
        if (!p) return false;
        notes->items = p;
        notes->cap = nc;
    }
    notes->items[notes->count++] = note;
    return true;
}

typedef struct {
    dev_t dev;
    ino_t ino;
} zd_dir_id_t;

static void scan_dir(zd_notes_t *notes, const char *root_dir,
                     const char *rel_dir, int depth,
                     zd_dir_id_t *ancestors, int anc_count) {
    if (depth > ZD_MAX_DEPTH) return;

    char dir_path[1200];
    if (rel_dir[0]) {
        if (snprintf(dir_path, sizeof(dir_path), "%s/%s", root_dir, rel_dir) >= (int)sizeof(dir_path)) {
            return;
        }
    } else {
        snprintf(dir_path, sizeof(dir_path), "%s", root_dir);
    }

    DIR *d = opendir(dir_path);
    if (!d) return;

    /* Cycle detection using (dev, ino) of currently open ancestor directories. */
    struct stat dst;
    if (fstat(dirfd(d), &dst) != 0) {
        closedir(d);
        return;
    }
    for (int i = 0; i < anc_count; i++) {
        if (ancestors[i].dev == dst.st_dev && ancestors[i].ino == dst.st_ino) {
            closedir(d);
            return;
        }
    }
    if (anc_count <= ZD_MAX_DEPTH) {
        ancestors[anc_count].dev = dst.st_dev;
        ancestors[anc_count].ino = dst.st_ino;
        anc_count++;
    }

    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        const char *name = ent->d_name;
        if (name[0] == '.') continue; /* skip ., .., and hidden files/dirs */

        /* Fast path via d_type avoids 10,000+ redundant stat() syscalls on Linux. */
        unsigned char dt = ent->d_type;
        bool is_dir = false;
        bool is_reg = false;

        if (dt == DT_REG) {
            if (!has_md_ext(name)) continue;
            is_reg = true;
        } else if (dt == DT_DIR) {
            is_dir = true;
        } else {
            /* DT_LNK or DT_UNKNOWN: resolve with stat(). */
            char probe[1500];
            if (snprintf(probe, sizeof(probe), "%s/%s", dir_path, name) >= (int)sizeof(probe)) {
                continue;
            }
            struct stat st;
            if (stat(probe, &st) != 0) continue;
            if (S_ISDIR(st.st_mode)) {
                /* Do not follow directory symlinks that escape note_dir. */
                if (dt == DT_LNK && !zd_path_within_dir(root_dir, probe)) continue;
                is_dir = true;
            } else if (S_ISREG(st.st_mode)) {
                if (!has_md_ext(name)) continue;
                is_reg = true;
            }
        }

        char full[1500], rel[1500];
        if (snprintf(full, sizeof(full), "%s/%s", dir_path, name) >= (int)sizeof(full)) continue;
        if (rel_dir[0]) {
            if (snprintf(rel, sizeof(rel), "%s/%s", rel_dir, name) >= (int)sizeof(rel)) continue;
        } else {
            if (snprintf(rel, sizeof(rel), "%s", name) >= (int)sizeof(rel)) continue;
        }

        if (is_dir) {
            scan_dir(notes, root_dir, rel, depth + 1, ancestors, anc_count);
        } else if (is_reg) {
            char *content = read_file_text(full);
            if (!content) continue;

            zd_note_t n = {0};
            parse_markdown_meta(content, name, &n.title, &n.first_cmd);
            n.category = zd_strdup(rel_dir);
            n.rel_path = zd_strdup(rel);
            n.full_path = zd_strdup(full);
            n.content = content;

            if (!n.title || !n.category || !n.rel_path || !n.full_path || !notes_push(notes, n)) {
                free(n.title);
                free(n.category);
                free(n.rel_path);
                free(n.full_path);
                free(n.first_cmd);
                free(n.content);
            }
        }
    }
    closedir(d);
}

static int cmp_by_title(const void *a, const void *b) {
    const zd_note_t *na = (const zd_note_t *)a;
    const zd_note_t *nb = (const zd_note_t *)b;
    int c = strcasecmp(na->category, nb->category);
    if (c != 0) return c;
    c = strcasecmp(na->title, nb->title);
    return (c != 0) ? c : strcmp(na->rel_path, nb->rel_path);
}

static int cmp_by_filename(const void *a, const void *b) {
    const zd_note_t *na = (const zd_note_t *)a;
    const zd_note_t *nb = (const zd_note_t *)b;
    return strcasecmp(na->rel_path, nb->rel_path);
}

void zd_notes_free(zd_notes_t *notes) {
    for (size_t i = 0; i < notes->count; i++) {
        free(notes->items[i].title);
        free(notes->items[i].category);
        free(notes->items[i].rel_path);
        free(notes->items[i].full_path);
        free(notes->items[i].first_cmd);
        free(notes->items[i].content);
    }
    free(notes->items);
    notes->items = NULL;
    notes->count = 0;
    notes->cap = 0;
}

bool zd_notes_load(zd_notes_t *notes, const zd_config_t *cfg,
                   char *errbuf, size_t errbuf_sz) {
    zd_notes_free(notes);

    struct stat st;
    if (stat(cfg->note_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        snprintf(errbuf, errbuf_sz,
                 "note directory does not exist: %s\n"
                 "Check 'note-location' in %s",
                 cfg->note_dir,
                 cfg->config_path[0] ? cfg->config_path : "~/.config/zdrive/config");
        return false;
    }

    zd_dir_id_t ancestors[ZD_MAX_DEPTH + 2];
    scan_dir(notes, cfg->note_dir, "", 0, ancestors, 0);
    if (notes->count > 1) {
        qsort(notes->items, notes->count, sizeof(zd_note_t),
              cfg->sort_mode == SORT_FILENAME ? cmp_by_filename : cmp_by_title);
    }
    return true;
}

/* ---- Fast Case-Insensitive Search Filter with Incremental Narrowing ---- */

static unsigned char g_lower_tbl[256];
static bool g_lower_init = false;

static void init_lower_tbl(void) {
    if (g_lower_init) return;
    for (int i = 0; i < 256; i++) {
        g_lower_tbl[i] = (unsigned char)((i >= 'A' && i <= 'Z') ? (i + 32) : i);
    }
    g_lower_init = true;
}

static bool contains_icase_prepared(const char *hay, const unsigned char *needle_lc,
                                    size_t nlen, unsigned char c0_lo, unsigned char c0_hi) {
    if (nlen == 0) return true;
    if (!hay || !hay[0]) return false;
    const unsigned char *p = (const unsigned char *)hay;
    while (*p) {
        unsigned char c = *p;
        if (c == c0_lo || c == c0_hi) {
            size_t i = 1;
            while (i < nlen && p[i] && g_lower_tbl[p[i]] == needle_lc[i]) {
                i++;
            }
            if (i == nlen) return true;
        }
        p++;
    }
    return false;
}

static bool note_matches_query(const zd_note_t *n, const unsigned char *needle_lc,
                               size_t nlen, unsigned char c0_lo, unsigned char c0_hi) {
    /* first_cmd is a substring of content, so checking title -> category -> content covers all. */
    return contains_icase_prepared(n->title, needle_lc, nlen, c0_lo, c0_hi) ||
           contains_icase_prepared(n->category, needle_lc, nlen, c0_lo, c0_hi) ||
           contains_icase_prepared(n->content, needle_lc, nlen, c0_lo, c0_hi);
}

void zd_app_filter_reset(zd_app_t *app) {
    app->prev_query[0] = '\0';
}

void zd_app_filter(zd_app_t *app) {
    init_lower_tbl();
    if (app->notes.count > app->filtered_cap) {
        size_t nc = app->notes.count ? app->notes.count : 16u;
        size_t *p = realloc(app->filtered, nc * sizeof(size_t));
        if (!p) return;
        app->filtered = p;
        app->filtered_cap = nc;
    }

    size_t qlen = strlen(app->query);
    if (qlen == 0) {
        for (size_t i = 0; i < app->notes.count; i++) app->filtered[i] = i;
        app->filtered_count = app->notes.count;
        app->prev_query[0] = '\0';
    } else {
        unsigned char needle_lc[128];
        if (qlen >= sizeof(needle_lc)) qlen = sizeof(needle_lc) - 1u;
        for (size_t i = 0; i < qlen; i++) {
            needle_lc[i] = g_lower_tbl[(unsigned char)app->query[i]];
        }
        unsigned char c0_lo = needle_lc[0];
        unsigned char c0_hi = (c0_lo >= 'a' && c0_lo <= 'z') ? (unsigned char)(c0_lo - 32) : c0_lo;

        /* Incremental narrowing: if the new query extends prev_query, scan only current matches! */
        size_t plen = strlen(app->prev_query);
        bool narrow = (plen > 0 && qlen > plen &&
                       strncmp(app->query, app->prev_query, plen) == 0);

        if (narrow) {
            size_t out = 0;
            for (size_t i = 0; i < app->filtered_count; i++) {
                size_t idx = app->filtered[i];
                if (note_matches_query(&app->notes.items[idx], needle_lc, qlen, c0_lo, c0_hi)) {
                    app->filtered[out++] = idx;
                }
            }
            app->filtered_count = out;
        } else {
            size_t out = 0;
            for (size_t i = 0; i < app->notes.count; i++) {
                if (note_matches_query(&app->notes.items[i], needle_lc, qlen, c0_lo, c0_hi)) {
                    app->filtered[out++] = i;
                }
            }
            app->filtered_count = out;
        }
        snprintf(app->prev_query, sizeof(app->prev_query), "%s", app->query);
    }

    if (app->filtered_count == 0) {
        app->selected = 0;
        app->list_scroll = 0;
    } else if (app->selected >= app->filtered_count) {
        app->selected = app->filtered_count - 1u;
    }
}

/* ---- Create New Note from Template ---- */

static bool mkdir_p(const char *dir) {
    char tmp[1400];
    int n = snprintf(tmp, sizeof(tmp), "%s", dir);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;

    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    return (mkdir(tmp, 0755) == 0 || errno == EEXIST);
}

static bool has_dotdot_segment(const char *path) {
    const char *p = path;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if ((len == 2 && p[0] == '.' && p[1] == '.') ||
            (len == 1 && p[0] == '.')) {
            return true;
        }
        if (!slash) break;
        p = slash + 1;
    }
    return false;
}

static char *expand_template(const char *tmpl, const char *title,
                             const char *category, const char *date) {
    size_t cap = strlen(tmpl) + strlen(title) + strlen(category) + 64u;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t len = 0;

    const char *p = tmpl;
    while (*p) {
        const char *rep = NULL;
        size_t skip = 0;
        if (strncmp(p, "{{title}}", 9) == 0) { rep = title; skip = 9; }
        else if (strncmp(p, "{{category}}", 12) == 0) { rep = category; skip = 12; }
        else if (strncmp(p, "{{date}}", 8) == 0) { rep = date; skip = 8; }

        const char *src = rep ? rep : p;
        size_t slen = rep ? strlen(rep) : 1u;

        if (len + slen + 1u > cap) {
            size_t nc = cap * 2u + slen + 1u;
            char *np = realloc(out, nc);
            if (!np) { free(out); return NULL; }
            out = np;
            cap = nc;
        }
        memcpy(out + len, src, slen);
        len += slen;
        p += rep ? skip : 1u;
    }
    out[len] = '\0';
    return out;
}

bool zd_note_create(const zd_config_t *cfg, const char *raw_input,
                    char *out_full_path, size_t out_full_sz,
                    char *out_rel_path, size_t out_rel_sz,
                    char *errbuf, size_t errbuf_sz) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", raw_input ? raw_input : "");
    char *s = trim_ws(buf);
    while (*s == '/') s++;
    size_t slen = strlen(s);
    while (slen > 0 && s[slen - 1u] == '/') s[--slen] = '\0';

    if (slen == 0) {
        snprintf(errbuf, errbuf_sz, "Note name cannot be empty");
        return false;
    }
    if (has_dotdot_segment(s)) {
        snprintf(errbuf, errbuf_sz, "Invalid path ('.' and '..' are not allowed)");
        return false;
    }

    /* Split optional category directory and note base name. */
    char category[256] = {0};
    char title[256] = {0};
    const char *slash = strrchr(s, '/');
    const char *name_part = s;
    if (slash) {
        size_t clen = (size_t)(slash - s);
        if (clen >= sizeof(category)) clen = sizeof(category) - 1u;
        memcpy(category, s, clen);
        category[clen] = '\0';
        name_part = slash + 1;
    }
    if (!name_part[0]) {
        snprintf(errbuf, errbuf_sz, "Note name cannot end with '/'");
        return false;
    }

    /* Derive human title (strip .md/.markdown if user typed it). */
    size_t nlen = strlen(name_part);
    if (nlen > 3 && strcasecmp(name_part + nlen - 3, ".md") == 0) nlen -= 3;
    else if (nlen > 9 && strcasecmp(name_part + nlen - 9, ".markdown") == 0) nlen -= 9;
    if (nlen == 0) {
        snprintf(errbuf, errbuf_sz, "Note name cannot be empty");
        return false;
    }
    if (nlen >= sizeof(title)) nlen = sizeof(title) - 1u;
    memcpy(title, name_part, nlen);
    title[nlen] = '\0';

    /* Build clean filename (spaces -> '-', lowercase only if spaces were present? Keep safe chars). */
    char fname[256];
    size_t fi = 0;
    for (size_t i = 0; i < nlen && fi + 5u < sizeof(fname); i++) {
        unsigned char c = (unsigned char)title[i];
        if (isspace(c)) {
            if (fi > 0 && fname[fi - 1u] != '-') fname[fi++] = '-';
        } else if (c != '/' && c != '\\' && c >= 0x20u) {
            fname[fi++] = (char)c;
        }
    }
    while (fi > 0 && fname[fi - 1u] == '-') fi--;
    if (fi == 0) {
        snprintf(errbuf, errbuf_sz, "Invalid note filename");
        return false;
    }
    memcpy(fname + fi, ".md", 4);

    if (category[0]) {
        if (snprintf(out_rel_path, out_rel_sz, "%s/%s", category, fname) >= (int)out_rel_sz) {
            snprintf(errbuf, errbuf_sz, "Note path is too long");
            return false;
        }
    } else {
        if (snprintf(out_rel_path, out_rel_sz, "%s", fname) >= (int)out_rel_sz) {
            snprintf(errbuf, errbuf_sz, "Note path is too long");
            return false;
        }
    }

    if (snprintf(out_full_path, out_full_sz, "%s/%s", cfg->note_dir, out_rel_path) >= (int)out_full_sz) {
        snprintf(errbuf, errbuf_sz, "Note path is too long");
        return false;
    }

    /* Create parent category directories if needed and verify symlink containment. */
    if (category[0]) {
        char parent_dir[1400];
        if (snprintf(parent_dir, sizeof(parent_dir), "%s/%s", cfg->note_dir, category) >= (int)sizeof(parent_dir) ||
            !mkdir_p(parent_dir)) {
            snprintf(errbuf, errbuf_sz, "Failed to create directory '%s'", category);
            return false;
        }
        if (!zd_path_within_dir(cfg->note_dir, parent_dir)) {
            snprintf(errbuf, errbuf_sz, "Target directory escapes note-location");
            return false;
        }
    }

    /* If file already exists, verify it doesn't escape via symlink and open it. */
    struct stat st;
    if (stat(out_full_path, &st) == 0) {
        if (!zd_path_within_dir(cfg->note_dir, out_full_path)) {
            snprintf(errbuf, errbuf_sz, "Target file escapes note-location");
            return false;
        }
        return true;
    }

    /* Load user template from ~/.config/zdrive/template.md (or configured path),
       falling back to the built-in markdown template. */
    static const char default_tmpl[] =
        "# {{title}}\n\n"
        "```bash\n\n"
        "```\n\n";

    char *user_tmpl = cfg->template_path[0] ? read_file_text(cfg->template_path) : NULL;
    const char *tmpl_src = user_tmpl ? user_tmpl : default_tmpl;

    char date_str[32] = {0};
    time_t now = time(NULL);
    struct tm tm_now;
    if (localtime_r(&now, &tm_now)) {
        strftime(date_str, sizeof(date_str), "%Y-%m-%d", &tm_now);
    }

    char *rendered = expand_template(tmpl_src, title, category, date_str);
    free(user_tmpl);
    if (!rendered) {
        snprintf(errbuf, errbuf_sz, "Out of memory");
        return false;
    }

    int fd = open(out_full_path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        free(rendered);
        snprintf(errbuf, errbuf_sz, "Failed to create file: %s", strerror(errno));
        return false;
    }

    size_t rlen = strlen(rendered);
    size_t off = 0;
    bool ok = true;
    while (off < rlen) {
        ssize_t w = write(fd, rendered + off, rlen - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    free(rendered);

    if (!ok) {
        (void)unlink(out_full_path);
        snprintf(errbuf, errbuf_sz, "Failed to write template to note file");
        return false;
    }
    return true;
}
