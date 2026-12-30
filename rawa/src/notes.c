#if defined(__APPLE__)
#  define _DARWIN_C_SOURCE
#else
#  define _XOPEN_SOURCE 700
#  define _DEFAULT_SOURCE
#endif

#include "rawa.h"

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

/* ---- Config Loader (~/.config/rawa/config) ---- */

static const char ZD_CONFIG_HELP[] =
    "\nRequired parameters:\n"
    "  note-location   = ~/path/to/notes             Directory containing your .md notes\n"
    "\nOptional parameters:\n"
    "  editor          = vi                          Editor for new/edit (falls back to $VISUAL, $EDITOR, vi)\n"
    "  template        = ~/.config/rawa/template.md  Template for new notes (auto-loaded if present)\n"
    "  show-categories = true                        Group subfolders as collapsible categories (true/false)\n"
    "  collapse-groups = true                        Start category groups collapsed (true/false)\n"
    "  sort            = title                       Sort order (title or filename)";

bool zd_config_load(zd_config_t *cfg, const char *override_dir,
                    char *errbuf, size_t errbuf_sz) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->show_categories = true;
    cfg->collapse_groups = true;
    cfg->sort_mode = SORT_TITLE;

    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) {
        snprintf(cfg->config_path, sizeof(cfg->config_path), "%s/" RAWA_NAME "/config", xdg);
        snprintf(cfg->template_path, sizeof(cfg->template_path), "%s/" RAWA_NAME "/template.md", xdg);
    } else if (home && home[0]) {
        snprintf(cfg->config_path, sizeof(cfg->config_path), "%s/.config/" RAWA_NAME "/config", home);
        snprintf(cfg->template_path, sizeof(cfg->template_path), "%s/.config/" RAWA_NAME "/template.md", home);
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
                 cfg->config_path[0] ? cfg->config_path : "~/.config/" RAWA_NAME "/config",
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
        } else if (strcmp(key, "collapse-groups") == 0 || strcmp(key, "collapse_groups") == 0) {
            cfg->collapse_groups = (strcasecmp(val, "false") != 0 && strcmp(val, "0") != 0);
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

static int cmp_cat(const char *a, const char *b) {
    int c = strcasecmp(a, b);
    return (c != 0) ? c : strcmp(a, b);
}

static int cmp_by_title(const void *a, const void *b) {
    const zd_note_t *na = (const zd_note_t *)a;
    const zd_note_t *nb = (const zd_note_t *)b;
    int c = cmp_cat(na->category, nb->category);
    if (c != 0) return c;
    c = strcasecmp(na->title, nb->title);
    return (c != 0) ? c : strcmp(na->rel_path, nb->rel_path);
}

static int cmp_by_filename(const void *a, const void *b) {
    const zd_note_t *na = (const zd_note_t *)a;
    const zd_note_t *nb = (const zd_note_t *)b;
    int c = cmp_cat(na->category, nb->category);
    return (c != 0) ? c : strcasecmp(na->rel_path, nb->rel_path);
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

void zd_app_free(zd_app_t *app) {
    for (size_t i = 0; i < app->group_count; i++) {
        free(app->groups[i].category);
    }
    free(app->groups);
    app->groups = NULL;
    app->group_count = 0;
    app->group_cap = 0;
    free(app->rows);
    app->rows = NULL;
    app->row_count = 0;
    app->row_cap = 0;
    free(app->filtered);
    app->filtered = NULL;
    app->filtered_count = 0;
    app->filtered_cap = 0;
    zd_notes_free(&app->notes);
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
                 cfg->config_path[0] ? cfg->config_path : "~/.config/" RAWA_NAME "/config");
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
                               size_t nlen, unsigned char c0_lo, unsigned char c0_hi,
                               bool tag_only) {
    if (tag_only) {
        if (!n->category || !n->category[0]) return false;
        if (nlen == 0) return true; /* bare "@" or "#" shows all tagged notes */
        return contains_icase_prepared(n->category, needle_lc, nlen, c0_lo, c0_hi);
    }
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

    bool has_prev_note = false;
    size_t prev_note_idx = 0;
    if (app->list_cursor < app->row_count &&
        app->rows[app->list_cursor].kind == ROW_NOTE &&
        app->rows[app->list_cursor].filtered_idx < app->filtered_count) {
        has_prev_note = true;
        prev_note_idx = app->filtered[app->rows[app->list_cursor].filtered_idx];
    }

    if (app->notes.count > app->filtered_cap) {
        size_t nc = app->notes.count ? app->notes.count : 16u;
        size_t *p = realloc(app->filtered, nc * sizeof(size_t));
        if (!p) return;
        app->filtered = p;
        app->filtered_cap = nc;
    }

    size_t raw_qlen = strlen(app->query);
    if (raw_qlen == 0) {
        for (size_t i = 0; i < app->notes.count; i++) app->filtered[i] = i;
        app->filtered_count = app->notes.count;
        app->prev_query[0] = '\0';
        for (size_t g = 0; g < app->group_count; g++) {
            app->groups[g].search_collapsed = false;
        }
    } else {
        /* Prefix '@' or '#' restricts search strictly to category tags. */
        bool tag_only = (app->query[0] == '@' || app->query[0] == '#');
        const char *qsrc = tag_only ? (app->query + 1) : app->query;
        size_t qlen = strlen(qsrc);

        unsigned char needle_lc[128];
        if (qlen >= sizeof(needle_lc)) qlen = sizeof(needle_lc) - 1u;
        for (size_t i = 0; i < qlen; i++) {
            needle_lc[i] = g_lower_tbl[(unsigned char)qsrc[i]];
        }
        unsigned char c0_lo = (qlen > 0) ? needle_lc[0] : 0;
        unsigned char c0_hi = (c0_lo >= 'a' && c0_lo <= 'z') ? (unsigned char)(c0_lo - 32) : c0_lo;

        /* Incremental narrowing: if the new query extends prev_query, scan only current matches! */
        size_t plen = strlen(app->prev_query);
        bool narrow = (plen > 0 && raw_qlen > plen &&
                       strncmp(app->query, app->prev_query, plen) == 0);

        if (narrow) {
            size_t out = 0;
            for (size_t i = 0; i < app->filtered_count; i++) {
                size_t idx = app->filtered[i];
                if (note_matches_query(&app->notes.items[idx], needle_lc, qlen,
                                       c0_lo, c0_hi, tag_only)) {
                    app->filtered[out++] = idx;
                }
            }
            app->filtered_count = out;
        } else {
            size_t out = 0;
            for (size_t i = 0; i < app->notes.count; i++) {
                if (note_matches_query(&app->notes.items[i], needle_lc, qlen,
                                       c0_lo, c0_hi, tag_only)) {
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

    zd_app_rebuild_rows(app);

    if (raw_qlen > 0 && app->row_count > 0) {
        bool placed = false;
        if (has_prev_note) {
            for (size_t r = 0; r < app->row_count; r++) {
                if (app->rows[r].kind == ROW_NOTE &&
                    app->filtered[app->rows[r].filtered_idx] == prev_note_idx) {
                    app->list_cursor = r;
                    app->selected = app->rows[r].filtered_idx;
                    placed = true;
                    break;
                }
            }
        }
        if (!placed) {
            for (size_t r = 0; r < app->row_count; r++) {
                if (app->rows[r].kind == ROW_NOTE) {
                    app->list_cursor = r;
                    app->selected = app->rows[r].filtered_idx;
                    if (r <= 1) app->list_scroll = 0;
                    break;
                }
            }
        }
    }
}

/* ---- Accordion Category Groups & Visible Row Projection ---- */

static void sync_groups(zd_app_t *app) {
    if (app->groups_synced && app->groups_gen == app->reload_gen) return;

    zd_group_t *old = app->groups;
    size_t old_count = app->group_count;

    zd_group_t *ng = NULL;
    size_t ng_count = 0, ng_cap = 0;
    size_t old_pos = 0;

    for (size_t i = 0; i < app->notes.count; ) {
        const char *cat = app->notes.items[i].category;
        if (!cat || !cat[0]) {
            i++;
            continue;
        }
        size_t j = i + 1u;
        while (j < app->notes.count && strcmp(app->notes.items[j].category, cat) == 0) {
            j++;
        }

        /* Preserve previous expanded state (both lists are in cmp_cat order). */
        bool expanded = !app->cfg.collapse_groups;
        bool search_collapsed = false;
        while (old_pos < old_count && cmp_cat(old[old_pos].category, cat) < 0) {
            old_pos++;
        }
        if (old_pos < old_count && strcmp(old[old_pos].category, cat) == 0) {
            expanded = old[old_pos].expanded;
            search_collapsed = old[old_pos].search_collapsed;
            old_pos++;
        }

        if (ng_count == ng_cap) {
            size_t nc = ng_cap ? ng_cap * 2u : 16u;
            zd_group_t *p = realloc(ng, nc * sizeof(zd_group_t));
            if (!p) {
                for (size_t k = 0; k < ng_count; k++) free(ng[k].category);
                free(ng);
                return;
            }
            ng = p;
            ng_cap = nc;
        }
        char *copy = zd_strdup(cat);
        if (!copy) {
            for (size_t k = 0; k < ng_count; k++) free(ng[k].category);
            free(ng);
            return;
        }
        ng[ng_count].category = copy;
        ng[ng_count].expanded = expanded;
        ng[ng_count].search_collapsed = search_collapsed;
        ng_count++;

        i = j;
    }

    for (size_t k = 0; k < old_count; k++) free(old[k].category);
    free(old);

    app->groups = ng;
    app->group_count = ng_count;
    app->group_cap = ng_cap;
    app->groups_synced = true;
    app->groups_gen = app->reload_gen;
}

void zd_app_rebuild_rows(zd_app_t *app) {
    sync_groups(app);

    size_t max_rows = app->filtered_count + app->group_count;
    if (max_rows > app->row_cap) {
        size_t nc = max_rows ? max_rows : 16u;
        zd_list_row_t *p = realloc(app->rows, nc * sizeof(zd_list_row_t));
        if (!p) return;
        app->rows = p;
        app->row_cap = nc;
    }

    app->row_count = 0;
    bool accordion = app->cfg.show_categories;
    bool in_search = (app->query[0] != '\0');

    if (!accordion) {
        for (size_t i = 0; i < app->filtered_count; i++) {
            zd_list_row_t r = { ROW_NOTE, i, (size_t)-1, 0 };
            app->rows[app->row_count++] = r;
        }
    } else {
        size_t g_idx = 0;
        for (size_t i = 0; i < app->filtered_count; ) {
            const char *cat = app->notes.items[app->filtered[i]].category;
            if (!cat || !cat[0]) {
                zd_list_row_t r = { ROW_NOTE, i, (size_t)-1, 0 };
                app->rows[app->row_count++] = r;
                i++;
                continue;
            }
            size_t j = i + 1u;
            while (j < app->filtered_count &&
                   strcmp(app->notes.items[app->filtered[j]].category, cat) == 0) {
                j++;
            }

            while (g_idx < app->group_count && strcmp(app->groups[g_idx].category, cat) != 0) {
                g_idx++;
            }
            size_t matched_g = (g_idx < app->group_count) ? g_idx : (size_t)-1;

            zd_list_row_t hdr = { ROW_GROUP, i, matched_g, j - i };
            app->rows[app->row_count++] = hdr;

            bool is_open = (matched_g != (size_t)-1) &&
                (in_search ? !app->groups[matched_g].search_collapsed
                           : app->groups[matched_g].expanded);
            if (is_open) {
                for (size_t k = i; k < j; k++) {
                    zd_list_row_t nr = { ROW_NOTE, k, matched_g, 0 };
                    app->rows[app->row_count++] = nr;
                }
            }
            i = j;
        }
    }

    if (app->row_count == 0) {
        app->list_cursor = 0;
        app->list_scroll = 0;
    } else {
        if (app->list_cursor >= app->row_count) {
            app->list_cursor = app->row_count - 1u;
        }
        if (app->rows[app->list_cursor].kind == ROW_NOTE) {
            app->selected = app->rows[app->list_cursor].filtered_idx;
        }
    }
}

void zd_app_focus_note(zd_app_t *app, size_t filtered_idx) {
    if (filtered_idx >= app->filtered_count) return;
    app->selected = filtered_idx;

    if (app->cfg.show_categories) {
        sync_groups(app);
        bool in_search = (app->query[0] != '\0');
        const char *cat = app->notes.items[app->filtered[filtered_idx]].category;
        if (cat && cat[0]) {
            for (size_t g = 0; g < app->group_count; g++) {
                if (strcmp(app->groups[g].category, cat) == 0) {
                    if (in_search && app->groups[g].search_collapsed) {
                        app->groups[g].search_collapsed = false;
                        zd_app_rebuild_rows(app);
                    } else if (!in_search && !app->groups[g].expanded) {
                        app->groups[g].expanded = true;
                        zd_app_rebuild_rows(app);
                    }
                    break;
                }
            }
        }
    }

    for (size_t r = 0; r < app->row_count; r++) {
        if (app->rows[r].kind == ROW_NOTE && app->rows[r].filtered_idx == filtered_idx) {
            app->list_cursor = r;
            return;
        }
    }
}

void zd_app_focus_group(zd_app_t *app, const char *category) {
    if (!category || !category[0]) return;
    for (size_t r = 0; r < app->row_count; r++) {
        if (app->rows[r].kind == ROW_GROUP &&
            app->rows[r].group_idx < app->group_count &&
            strcmp(app->groups[app->rows[r].group_idx].category, category) == 0) {
            app->list_cursor = r;
            return;
        }
    }
}

void zd_app_toggle_all_groups(zd_app_t *app) {
    if (!app->cfg.show_categories || app->group_count == 0) return;

    /* Remember current item so cursor stays anchored cleanly. */
    bool was_group = false;
    bool was_child_note = false;
    char anchor_cat[256] = {0};
    size_t anchor_fidx = 0;
    if (app->list_cursor < app->row_count) {
        const zd_list_row_t *cur = &app->rows[app->list_cursor];
        if (cur->kind == ROW_GROUP && cur->group_idx < app->group_count) {
            was_group = true;
            snprintf(anchor_cat, sizeof(anchor_cat), "%s", app->groups[cur->group_idx].category);
        } else if (cur->kind == ROW_NOTE) {
            anchor_fidx = cur->filtered_idx;
            if (cur->group_idx < app->group_count) {
                was_child_note = true;
                snprintf(anchor_cat, sizeof(anchor_cat), "%s", app->groups[cur->group_idx].category);
            }
        }
    }

    bool in_search = (app->query[0] != '\0');
    bool any_expanded = false;
    if (in_search) {
        for (size_t r = 0; r < app->row_count; r++) {
            if (app->rows[r].kind == ROW_GROUP && app->rows[r].group_idx < app->group_count &&
                !app->groups[app->rows[r].group_idx].search_collapsed) {
                any_expanded = true;
                break;
            }
        }
    } else {
        for (size_t g = 0; g < app->group_count; g++) {
            if (app->groups[g].expanded) { any_expanded = true; break; }
        }
    }

    bool target_open = !any_expanded;
    for (size_t g = 0; g < app->group_count; g++) {
        if (in_search) app->groups[g].search_collapsed = !target_open;
        else           app->groups[g].expanded = target_open;
    }

    zd_app_rebuild_rows(app);

    if (was_group || (was_child_note && !target_open)) {
        zd_app_focus_group(app, anchor_cat);
    } else {
        for (size_t r = 0; r < app->row_count; r++) {
            if (app->rows[r].kind == ROW_NOTE && app->rows[r].filtered_idx == anchor_fidx) {
                app->list_cursor = r;
                break;
            }
        }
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

static bool resolve_note_target(const zd_config_t *cfg, const char *raw_input,
                                char *out_category, size_t out_cat_sz,
                                char *out_title, size_t out_title_sz,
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
    out_category[0] = '\0';
    out_title[0] = '\0';
    const char *slash = strrchr(s, '/');
    const char *name_part = s;
    if (slash) {
        size_t clen = (size_t)(slash - s);
        if (clen >= out_cat_sz) clen = out_cat_sz - 1u;
        memcpy(out_category, s, clen);
        out_category[clen] = '\0';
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
    if (nlen >= out_title_sz) nlen = out_title_sz - 1u;
    memcpy(out_title, name_part, nlen);
    out_title[nlen] = '\0';

    /* Build clean filename (spaces -> '-'). */
    char fname[256];
    size_t fi = 0;
    for (size_t i = 0; i < nlen && fi + 5u < sizeof(fname); i++) {
        unsigned char c = (unsigned char)out_title[i];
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

    if (out_category[0]) {
        if (snprintf(out_rel_path, out_rel_sz, "%s/%s", out_category, fname) >= (int)out_rel_sz) {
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
    if (out_category[0]) {
        char parent_dir[1400];
        if (snprintf(parent_dir, sizeof(parent_dir), "%s/%s", cfg->note_dir, out_category) >= (int)sizeof(parent_dir) ||
            !mkdir_p(parent_dir)) {
            snprintf(errbuf, errbuf_sz, "Failed to create directory '%s'", out_category);
            return false;
        }
        if (!zd_path_within_dir(cfg->note_dir, parent_dir)) {
            snprintf(errbuf, errbuf_sz, "Target directory escapes note-location");
            return false;
        }
    }
    return true;
}

void zd_prune_empty_dirs(const char *root_dir, const char *file_path) {
    char *r_root = realpath(root_dir, NULL);
    if (!r_root) return;
    size_t rlen = strlen(r_root);

    char cur[1500];
    snprintf(cur, sizeof(cur), "%s", file_path);

    for (;;) {
        char *slash = strrchr(cur, '/');
        if (!slash || slash == cur) break;
        *slash = '\0';

        char *r_cur = realpath(cur, NULL);
        if (!r_cur) break;
        bool strictly_inside = (strncmp(r_cur, r_root, rlen) == 0 &&
                                strlen(r_cur) > rlen &&
                                (r_root[rlen - 1u] == '/' || r_cur[rlen] == '/'));
        free(r_cur);
        if (!strictly_inside) break;

        if (rmdir(cur) != 0) break; /* stop as soon as a directory is non-empty */
    }
    free(r_root);
}

bool zd_note_create(const zd_config_t *cfg, const char *raw_input,
                    char *out_full_path, size_t out_full_sz,
                    char *out_rel_path, size_t out_rel_sz,
                    char *errbuf, size_t errbuf_sz) {
    char category[256], title[256];
    if (!resolve_note_target(cfg, raw_input,
                             category, sizeof(category),
                             title, sizeof(title),
                             out_full_path, out_full_sz,
                             out_rel_path, out_rel_sz,
                             errbuf, errbuf_sz)) {
        return false;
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

    /* Load user template from ~/.config/rawa/template.md (or configured path),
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

bool zd_note_move(const zd_config_t *cfg, const char *src_full_path,
                  const char *raw_dest,
                  char *out_rel_path, size_t out_rel_sz,
                  char *errbuf, size_t errbuf_sz) {
    /* If user typed a directory ending in '/' (e.g. "tools/"), keep original filename. */
    char effective[512];
    char trim_buf[256];
    snprintf(trim_buf, sizeof(trim_buf), "%s", raw_dest ? raw_dest : "");
    char *s = trim_ws(trim_buf);
    size_t slen = strlen(s);
    if (slen > 0 && s[slen - 1u] == '/') {
        const char *base = strrchr(src_full_path, '/');
        base = base ? (base + 1) : src_full_path;
        snprintf(effective, sizeof(effective), "%s%s", s, base);
    } else {
        snprintf(effective, sizeof(effective), "%s", s);
    }

    /* Verify source stays inside note_dir. */
    char src_parent[1500];
    snprintf(src_parent, sizeof(src_parent), "%s", src_full_path);
    char *pslash = strrchr(src_parent, '/');
    if (pslash && pslash > src_parent) *pslash = '\0';
    if (!zd_path_within_dir(cfg->note_dir, src_parent)) {
        snprintf(errbuf, errbuf_sz, "Source path is outside note-location");
        return false;
    }

    char category[256], title[256], dst_full[1500];
    if (!resolve_note_target(cfg, effective,
                             category, sizeof(category),
                             title, sizeof(title),
                             dst_full, sizeof(dst_full),
                             out_rel_path, out_rel_sz,
                             errbuf, errbuf_sz)) {
        return false;
    }

    if (strcmp(src_full_path, dst_full) == 0) {
        return true; /* no-op move onto self */
    }

    struct stat sst, dst;
    if (lstat(src_full_path, &sst) != 0) {
        snprintf(errbuf, errbuf_sz, "Source note does not exist");
        return false;
    }
    if (lstat(dst_full, &dst) == 0 &&
        !(sst.st_dev == dst.st_dev && sst.st_ino == dst.st_ino)) {
        snprintf(errbuf, errbuf_sz, "Destination already exists: %.100s", out_rel_path);
        return false;
    }

    if (rename(src_full_path, dst_full) != 0) {
        snprintf(errbuf, errbuf_sz, "Move failed: %s", strerror(errno));
        return false;
    }

    zd_prune_empty_dirs(cfg->note_dir, src_full_path);
    return true;
}

bool zd_tag_rename(const zd_config_t *cfg, const char *old_tag,
                   const char *raw_new_tag,
                   char *out_new_tag, size_t out_new_tag_sz,
                   char *errbuf, size_t errbuf_sz) {
    if (!old_tag || !old_tag[0]) {
        snprintf(errbuf, errbuf_sz, "This note has no tag to rename");
        return false;
    }

    char buf[256];
    snprintf(buf, sizeof(buf), "%s", raw_new_tag ? raw_new_tag : "");
    char *s = trim_ws(buf);
    while (*s == '/') s++;
    size_t slen = strlen(s);
    while (slen > 0 && s[slen - 1u] == '/') s[--slen] = '\0';

    if (slen == 0) {
        snprintf(errbuf, errbuf_sz, "Tag name cannot be empty");
        return false;
    }
    if (has_dotdot_segment(s)) {
        snprintf(errbuf, errbuf_sz, "Invalid tag path ('.' and '..' are not allowed)");
        return false;
    }
    /* Reject empty segments ("//"), backslashes, and control characters. */
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20u || c == '\\' || (c == '/' && i + 1u < slen && s[i + 1u] == '/')) {
            snprintf(errbuf, errbuf_sz, "Invalid characters in tag name");
            return false;
        }
    }

    if (snprintf(out_new_tag, out_new_tag_sz, "%s", s) >= (int)out_new_tag_sz) {
        snprintf(errbuf, errbuf_sz, "Tag name is too long");
        return false;
    }

    if (strcmp(old_tag, out_new_tag) == 0) {
        return true; /* unchanged no-op */
    }

    size_t old_len = strlen(old_tag);
    if (strncmp(out_new_tag, old_tag, old_len) == 0 && out_new_tag[old_len] == '/') {
        snprintf(errbuf, errbuf_sz, "Cannot move a tag inside itself");
        return false;
    }

    char old_dir[1500], new_dir[1500];
    if (snprintf(old_dir, sizeof(old_dir), "%s/%s", cfg->note_dir, old_tag) >= (int)sizeof(old_dir) ||
        snprintf(new_dir, sizeof(new_dir), "%s/%s", cfg->note_dir, out_new_tag) >= (int)sizeof(new_dir)) {
        snprintf(errbuf, errbuf_sz, "Tag path is too long");
        return false;
    }

    struct stat ost;
    if (lstat(old_dir, &ost) != 0 || !S_ISDIR(ost.st_mode) ||
        !zd_path_within_dir(cfg->note_dir, old_dir)) {
        snprintf(errbuf, errbuf_sz, "Source tag directory is invalid");
        return false;
    }

    struct stat nst;
    if (lstat(new_dir, &nst) == 0 &&
        !(ost.st_dev == nst.st_dev && ost.st_ino == nst.st_ino)) {
        snprintf(errbuf, errbuf_sz, "Tag already exists: %.100s", out_new_tag);
        return false;
    }

    /* Ensure parent directory of destination tag exists and stays inside note_dir. */
    char new_parent[1500];
    snprintf(new_parent, sizeof(new_parent), "%s", new_dir);
    char *pslash = strrchr(new_parent, '/');
    if (pslash && pslash > new_parent) {
        *pslash = '\0';
        if (!mkdir_p(new_parent)) {
            snprintf(errbuf, errbuf_sz, "Failed to create parent directory");
            return false;
        }
        if (!zd_path_within_dir(cfg->note_dir, new_parent)) {
            snprintf(errbuf, errbuf_sz, "Target tag escapes note-location");
            return false;
        }
    }

    if (rename(old_dir, new_dir) != 0) {
        zd_prune_empty_dirs(cfg->note_dir, new_dir);
        snprintf(errbuf, errbuf_sz, "Rename failed: %s", strerror(errno));
        return false;
    }

    zd_prune_empty_dirs(cfg->note_dir, old_dir);
    return true;
}
