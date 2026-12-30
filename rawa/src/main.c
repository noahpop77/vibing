#if defined(__APPLE__)
#  define _DARWIN_C_SOURCE
#else
#  define _XOPEN_SOURCE 700
#  define _DEFAULT_SOURCE
#endif

#include "rawa.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- Lightweight Clipboard Copy (pbcopy / wl-copy / xclip / xsel) ---- */

static bool find_exe(const char *exe) {
    const char *path = getenv("PATH");
    if (!path) return false;
    for (const char *p = path; *p; ) {
        const char *c = strchr(p, ':');
        size_t dlen = c ? (size_t)(c - p) : strlen(p);
        char cand[1024];
        if (dlen > 0 && dlen + strlen(exe) + 2u < sizeof(cand)) {
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            strcpy(cand + dlen + 1u, exe);
            if (access(cand, X_OK) == 0) return true;
        }
        if (!c) break;
        p = c + 1;
    }
    return false;
}

static bool pipe_to_cmd(const char *const argv[], const char *data, size_t len) {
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

    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t n = write(pfd[1], data + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += (size_t)n;
    }
    close(pfd[1]);
    (void)sigaction(SIGPIPE, &old, NULL);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return ok && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

bool zd_clipboard_copy(const char *data, size_t len) {
#if defined(__APPLE__)
    if (find_exe("pbcopy")) {
        const char *const av[] = { "pbcopy", NULL };
        if (pipe_to_cmd(av, data, len)) return true;
    }
#endif
    const char *wl = getenv("WAYLAND_DISPLAY");
    if (wl && wl[0] && find_exe("wl-copy")) {
        const char *const av[] = { "wl-copy", "--type", "text/plain;charset=utf-8", NULL };
        if (pipe_to_cmd(av, data, len)) return true;
    }
    const char *x11 = getenv("DISPLAY");
    if (x11 && x11[0]) {
        if (find_exe("xclip")) {
            const char *const av[] = { "xclip", "-selection", "clipboard", NULL };
            if (pipe_to_cmd(av, data, len)) return true;
        }
        if (find_exe("xsel")) {
            const char *const av[] = { "xsel", "--clipboard", "--input", NULL };
            if (pipe_to_cmd(av, data, len)) return true;
        }
    }
    return false;
}

/* ---- App Event Dispatch ---- */

static void set_status(zd_app_t *app, const char *msg) {
    snprintf(app->status_msg, sizeof(app->status_msg), "%s", msg);
    app->status_ticks = 20; /* ~2 seconds at 100ms poll */
}

static void sync_selected_from_cursor(zd_app_t *app) {
    if (app->list_cursor < app->row_count &&
        app->rows[app->list_cursor].kind == ROW_NOTE) {
        app->selected = app->rows[app->list_cursor].filtered_idx;
    }
}

static const zd_note_t *active_note(zd_app_t *app) {
    if (app->view == VIEW_NOTE) {
        if (app->filtered_count == 0 || app->selected >= app->filtered_count) return NULL;
        return &app->notes.items[app->filtered[app->selected]];
    }
    if (app->list_cursor >= app->row_count) return NULL;
    const zd_list_row_t *row = &app->rows[app->list_cursor];
    if (row->kind != ROW_NOTE || row->filtered_idx >= app->filtered_count) return NULL;
    app->selected = row->filtered_idx;
    return &app->notes.items[app->filtered[row->filtered_idx]];
}

static void reload_notes_select(zd_app_t *app, const char *select_rel_path) {
    char err[256];
    if (!zd_notes_load(&app->notes, &app->cfg, err, sizeof(err))) {
        set_status(app, "Reload failed: note directory missing");
        return;
    }
    app->reload_gen++;
    zd_app_filter_reset(app);
    zd_app_filter(app);

    if (select_rel_path && select_rel_path[0]) {
        for (size_t i = 0; i < app->filtered_count; i++) {
            if (strcmp(app->notes.items[app->filtered[i]].rel_path, select_rel_path) == 0) {
                zd_app_focus_note(app, i);
                break;
            }
        }
    }
}

static void reload_notes(zd_app_t *app) {
    bool on_group = (app->view == VIEW_LIST &&
                     app->list_cursor < app->row_count &&
                     app->rows[app->list_cursor].kind == ROW_GROUP &&
                     app->rows[app->list_cursor].group_idx < app->group_count);
    char prev_cat[256] = {0};
    char prev_path[1024] = {0};

    if (on_group) {
        snprintf(prev_cat, sizeof(prev_cat), "%s",
                 app->groups[app->rows[app->list_cursor].group_idx].category);
        reload_notes_select(app, NULL);
        zd_app_focus_group(app, prev_cat);
    } else {
        const zd_note_t *n = active_note(app);
        if (n) snprintf(prev_path, sizeof(prev_path), "%s", n->rel_path);
        reload_notes_select(app, prev_path);
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "Reloaded %zu notes", app->notes.count);
    set_status(app, msg);
}

static bool launch_editor(zd_app_t *app, const char *file_path) {
    const char *ed_cmd = app->cfg.editor[0] ? app->cfg.editor : "vi";

    /* Tokenize editor command (supports flags like "nvim -u ..."). */
    char cmd_copy[256];
    snprintf(cmd_copy, sizeof(cmd_copy), "%s", ed_cmd);

    char *argv[32];
    int argc = 0;
    char *p = cmd_copy;
    while (*p && argc < 30) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && !isspace((unsigned char)*p)) p++;
        if (*p) *p++ = '\0';
    }
    if (argc == 0) argv[argc++] = "vi";
    argv[argc++] = (char *)file_path;
    argv[argc] = NULL;

    /* Leave alt screen and restore normal terminal mode for the editor. */
    zd_tui_shutdown();

    pid_t pid = fork();
    if (pid < 0) {
        (void)zd_tui_init(app);
        set_status(app, "Failed to fork editor process");
        return false;
    }
    if (pid == 0) {
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGWINCH, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}

    if (!zd_tui_init(app)) {
        app->running = false;
        return false;
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) == 127) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Failed to launch editor '%.80s'", argv[0]);
        set_status(app, msg);
        return false;
    }
    return true;
}

static void edit_current_note(zd_app_t *app) {
    const zd_note_t *n = active_note(app);
    if (!n) {
        if (app->row_count > 0) set_status(app, "Select a note first (Enter expands group)");
        return;
    }
    char full_path[1500];
    char rel_path[1500];
    snprintf(full_path, sizeof(full_path), "%s", n->full_path);
    snprintf(rel_path, sizeof(rel_path), "%s", n->rel_path);

    if (launch_editor(app, full_path)) {
        reload_notes_select(app, rel_path);
        set_status(app, "Saved and reloaded note");
    }
}

static bool edit_line_event(char *buf, size_t buf_sz, size_t *len, size_t *cursor,
                            zd_event_t ev, bool *modified) {
    *modified = false;
    if (*cursor > *len) *cursor = *len;

    switch (ev.kind) {
    case EV_LEFT:
        if (*cursor > 0) {
            (*cursor)--;
            while (*cursor > 0 && ((unsigned char)buf[*cursor] & 0xc0u) == 0x80u) {
                (*cursor)--;
            }
        }
        return true;
    case EV_RIGHT:
        if (*cursor < *len) {
            (*cursor)++;
            while (*cursor < *len && ((unsigned char)buf[*cursor] & 0xc0u) == 0x80u) {
                (*cursor)++;
            }
        }
        return true;
    case EV_HOME:
    case EV_CTRL_A:
        *cursor = 0;
        return true;
    case EV_END:
    case EV_CTRL_E:
        *cursor = *len;
        return true;
    case EV_CTRL_U:
        if (*len > 0) {
            buf[0] = '\0';
            *len = 0;
            *cursor = 0;
            *modified = true;
        }
        return true;
    case EV_BACKSPACE:
        if (*cursor > 0) {
            size_t prev = *cursor - 1u;
            while (prev > 0 && ((unsigned char)buf[prev] & 0xc0u) == 0x80u) {
                prev--;
            }
            memmove(buf + prev, buf + *cursor, *len - *cursor + 1u);
            *len -= (*cursor - prev);
            *cursor = prev;
            *modified = true;
        }
        return true;
    case EV_DELETE:
        if (*cursor < *len) {
            size_t next = *cursor + 1u;
            while (next < *len && ((unsigned char)buf[next] & 0xc0u) == 0x80u) {
                next++;
            }
            memmove(buf + *cursor, buf + next, *len - next + 1u);
            *len -= (next - *cursor);
            *modified = true;
        }
        return true;
    case EV_CHAR:
        if (*len + 1u < buf_sz) {
            memmove(buf + *cursor + 1u, buf + *cursor, *len - *cursor + 1u);
            buf[*cursor] = (char)ev.ch;
            (*len)++;
            (*cursor)++;
            *modified = true;
        }
        return true;
    default:
        return false;
    }
}

static void begin_new_note(zd_app_t *app) {
    app->searching = false;
    app->confirm_delete = false;
    app->moving_note = false;
    app->renaming_tag = false;
    app->creating_note = true;
    app->new_input[0] = '\0';
    app->new_len = 0;
    app->new_cursor = 0;
    app->new_hint[0] = '\0';
    app->tab_prefix[0] = '\0';
    app->tab_idx = 0;
    app->tab_active = false;
    app->status_msg[0] = '\0';
    app->status_ticks = 0;
}

static void begin_move_note(zd_app_t *app) {
    const zd_note_t *n = active_note(app);
    if (!n) {
        if (app->row_count > 0) set_status(app, "Select a note first (Enter expands group)");
        return;
    }

    app->searching = false;
    app->confirm_delete = false;
    app->creating_note = false;
    app->renaming_tag = false;
    app->moving_note = true;
    app->new_hint[0] = '\0';
    app->tab_prefix[0] = '\0';
    app->tab_idx = 0;
    app->tab_active = false;
    app->status_msg[0] = '\0';
    app->status_ticks = 0;

    /* Pre-fill with current relative path (without .md/.markdown) for easy editing. */
    size_t rlen = strlen(n->rel_path);
    if (rlen > 3 && strcasecmp(n->rel_path + rlen - 3, ".md") == 0) rlen -= 3;
    else if (rlen > 9 && strcasecmp(n->rel_path + rlen - 9, ".markdown") == 0) rlen -= 9;
    if (rlen >= sizeof(app->new_input)) rlen = sizeof(app->new_input) - 1u;
    memcpy(app->new_input, n->rel_path, rlen);
    app->new_input[rlen] = '\0';
    app->new_len = rlen;
    app->new_cursor = rlen;
}

static void begin_rename_tag(zd_app_t *app) {
    const char *cat = NULL;
    if (app->view == VIEW_LIST &&
        app->list_cursor < app->row_count &&
        app->rows[app->list_cursor].kind == ROW_GROUP &&
        app->rows[app->list_cursor].group_idx < app->group_count) {
        cat = app->groups[app->rows[app->list_cursor].group_idx].category;
    } else {
        const zd_note_t *n = active_note(app);
        if (!n) return;
        cat = n->category;
    }
    if (!cat || !cat[0]) {
        set_status(app, "This note has no tag to rename");
        return;
    }

    app->searching = false;
    app->confirm_delete = false;
    app->creating_note = false;
    app->moving_note = false;
    app->renaming_tag = true;
    snprintf(app->rename_old_tag, sizeof(app->rename_old_tag), "%s", cat);
    app->new_hint[0] = '\0';
    app->tab_prefix[0] = '\0';
    app->tab_idx = 0;
    app->tab_active = false;
    app->status_msg[0] = '\0';
    app->status_ticks = 0;

    snprintf(app->new_input, sizeof(app->new_input), "%s", cat);
    app->new_len = strlen(app->new_input);
    app->new_cursor = app->new_len;
}

static int cmp_str_icase(const void *a, const void *b) {
    return strcasecmp(*(const char *const *)a, *(const char *const *)b);
}

static void autocomplete_new_note_tag(zd_app_t *app, bool backwards) {
    const char *prefix = app->tab_active ? app->tab_prefix : app->new_input;
    size_t plen = strlen(prefix);

    /* Collect unique matching categories from loaded notes. */
    const char **matches = NULL;
    size_t count = 0, cap = 0;
    for (size_t i = 0; i < app->notes.count; i++) {
        const char *cat = app->notes.items[i].category;
        if (!cat || !cat[0]) continue;
        if (plen > 0 && strncasecmp(cat, prefix, plen) != 0) continue;

        bool dup = false;
        for (size_t j = 0; j < count; j++) {
            if (strcmp(matches[j], cat) == 0) { dup = true; break; }
        }
        if (dup) continue;

        if (count == cap) {
            size_t nc = cap ? cap * 2u : 16u;
            const char **p = realloc(matches, nc * sizeof(const char *));
            if (!p) { free(matches); return; }
            matches = p;
            cap = nc;
        }
        matches[count++] = cat;
    }

    if (count == 0) {
        free(matches);
        return;
    }
    if (count > 1) {
        qsort(matches, count, sizeof(const char *), cmp_str_icase);
    }

    /* Build "Tags: cat1/  cat2/ ..." hint for multiple matches. */
    app->new_hint[0] = '\0';
    if (count > 1) {
        size_t pos = (size_t)snprintf(app->new_hint, sizeof(app->new_hint), "Tags:");
        for (size_t i = 0; i < count && pos + 4u < sizeof(app->new_hint); i++) {
            int n = snprintf(app->new_hint + pos, sizeof(app->new_hint) - pos,
                             " %s/ ", matches[i]);
            if (n <= 0 || pos + (size_t)n >= sizeof(app->new_hint)) break;
            pos += (size_t)n;
        }
    }

    if (count == 1) {
        int n = snprintf(app->new_input, sizeof(app->new_input), "%s/", matches[0]);
        app->new_len = (n > 0 && (size_t)n < sizeof(app->new_input)) ? (size_t)n : strlen(app->new_input);
        app->tab_active = false;
    } else if (!app->tab_active) {
        /* Compute longest common prefix across all matches first. */
        size_t lcp = strlen(matches[0]);
        for (size_t i = 1; i < count; i++) {
            size_t k = 0;
            while (k < lcp && matches[i][k] &&
                   tolower((unsigned char)matches[0][k]) == tolower((unsigned char)matches[i][k])) {
                k++;
            }
            lcp = k;
        }

        if (lcp > app->new_len) {
            if (lcp >= sizeof(app->new_input)) lcp = sizeof(app->new_input) - 1u;
            memcpy(app->new_input, matches[0], lcp);
            app->new_input[lcp] = '\0';
            app->new_len = lcp;
        } else {
            snprintf(app->tab_prefix, sizeof(app->tab_prefix), "%s", app->new_input);
            app->tab_active = true;
            app->tab_idx = backwards ? (count - 1u) : 0u;
            int n = snprintf(app->new_input, sizeof(app->new_input), "%s/", matches[app->tab_idx]);
            app->new_len = (n > 0 && (size_t)n < sizeof(app->new_input)) ? (size_t)n : strlen(app->new_input);
        }
    } else {
        app->tab_idx = backwards ? ((app->tab_idx + count - 1u) % count)
                                 : ((app->tab_idx + 1u) % count);
        int n = snprintf(app->new_input, sizeof(app->new_input), "%s/", matches[app->tab_idx]);
        app->new_len = (n > 0 && (size_t)n < sizeof(app->new_input)) ? (size_t)n : strlen(app->new_input);
    }

    app->new_cursor = app->new_len;
    free(matches);
}

static void handle_path_prompt_event(zd_app_t *app, zd_event_t ev) {
    if (ev.kind == EV_ESC) {
        app->creating_note = false;
        app->moving_note = false;
        app->renaming_tag = false;
        app->new_input[0] = '\0';
        app->new_len = 0;
        app->new_cursor = 0;
        app->new_hint[0] = '\0';
        app->tab_active = false;
        app->status_msg[0] = '\0';
        app->status_ticks = 0;
        return;
    }
    if (ev.kind == EV_TAB || ev.kind == EV_BTAB) {
        app->status_msg[0] = '\0';
        app->status_ticks = 0;
        autocomplete_new_note_tag(app, ev.kind == EV_BTAB);
        return;
    }
    bool modified = false;
    if (edit_line_event(app->new_input, sizeof(app->new_input),
                        &app->new_len, &app->new_cursor, ev, &modified)) {
        if (modified) {
            app->new_hint[0] = '\0';
            app->tab_active = false;
        }
        return;
    }
    if (ev.kind == EV_ENTER) {
        if (app->renaming_tag) {
            if (!app->rename_old_tag[0]) {
                app->renaming_tag = false;
                return;
            }
            bool from_group = (app->view == VIEW_LIST &&
                               app->list_cursor < app->row_count &&
                               app->rows[app->list_cursor].kind == ROW_GROUP &&
                               app->rows[app->list_cursor].group_idx < app->group_count);
            bool was_expanded = from_group
                ? app->groups[app->rows[app->list_cursor].group_idx].expanded
                : false;

            char old_tag[256], new_tag[256], base_name[256] = {0}, err[160];
            snprintf(old_tag, sizeof(old_tag), "%s", app->rename_old_tag);
            if (!from_group) {
                const zd_note_t *cur = active_note(app);
                if (cur) {
                    const char *b = strrchr(cur->rel_path, '/');
                    snprintf(base_name, sizeof(base_name), "%s", b ? (b + 1) : cur->rel_path);
                }
            }

            if (!zd_tag_rename(&app->cfg, old_tag, app->new_input,
                               new_tag, sizeof(new_tag), err, sizeof(err))) {
                set_status(app, err);
                return;
            }

            app->renaming_tag = false;
            app->rename_old_tag[0] = '\0';
            app->new_input[0] = '\0';
            app->new_len = 0;
            app->new_cursor = 0;
            app->new_hint[0] = '\0';
            app->tab_active = false;

            if (app->query[0] == '@' || app->query[0] == '#') {
                app->query[0] = '\0';
                app->query_len = 0;
                app->query_cursor = 0;
            }
            if (from_group) {
                reload_notes_select(app, NULL);
                for (size_t g = 0; g < app->group_count; g++) {
                    if (strcmp(app->groups[g].category, new_tag) == 0) {
                        app->groups[g].expanded = was_expanded;
                        break;
                    }
                }
                zd_app_rebuild_rows(app);
                zd_app_focus_group(app, new_tag);
            } else {
                char target_rel[520];
                snprintf(target_rel, sizeof(target_rel), "%s/%s", new_tag, base_name);
                reload_notes_select(app, target_rel);
            }

            char msg[160];
            snprintf(msg, sizeof(msg), "Renamed tag \"%.60s\" -> \"%.60s\"", old_tag, new_tag);
            set_status(app, msg);
            return;
        }

        if (app->moving_note) {
            const zd_note_t *cur = active_note(app);
            if (!cur) {
                app->moving_note = false;
                return;
            }
            char src_full[1500], new_rel[1500], err[160];
            snprintf(src_full, sizeof(src_full), "%s", cur->full_path);

            if (!zd_note_move(&app->cfg, src_full, app->new_input,
                              new_rel, sizeof(new_rel), err, sizeof(err))) {
                set_status(app, err);
                return;
            }

            app->moving_note = false;
            app->new_input[0] = '\0';
            app->new_len = 0;
            app->new_cursor = 0;
            app->new_hint[0] = '\0';
            app->tab_active = false;

            /* Clear active search if the moved note might no longer match old @tag filter. */
            if (app->query[0] == '@' || app->query[0] == '#') {
                app->query[0] = '\0';
                app->query_len = 0;
                app->query_cursor = 0;
            }
            reload_notes_select(app, new_rel);
            char msg[160];
            snprintf(msg, sizeof(msg), "Moved to %.140s", new_rel);
            set_status(app, msg);
            return;
        }

        char full_path[1500], rel_path[1500], err[160];
        if (!zd_note_create(&app->cfg, app->new_input,
                            full_path, sizeof(full_path),
                            rel_path, sizeof(rel_path),
                            err, sizeof(err))) {
            set_status(app, err);
            return;
        }

        app->creating_note = false;
        app->new_input[0] = '\0';
        app->new_len = 0;
        app->new_cursor = 0;
        app->new_hint[0] = '\0';
        app->tab_active = false;

        bool ok = launch_editor(app, full_path);

        /* Clean up 0-byte file if the user emptied it before exiting. */
        struct stat st;
        if (stat(full_path, &st) == 0 && st.st_size == 0) {
            (void)unlink(full_path);
            zd_prune_empty_dirs(app->cfg.note_dir, full_path);
        }

        /* Clear any active search filter so the newly created note is visible. */
        app->query[0] = '\0';
        app->query_len = 0;
        app->query_cursor = 0;
        reload_notes_select(app, rel_path);
        if (ok) {
            char msg[160];
            snprintf(msg, sizeof(msg), "Opened %.140s", rel_path);
            set_status(app, msg);
        }
    }
}

static void begin_delete_confirm(zd_app_t *app) {
    if (!active_note(app)) {
        if (app->row_count > 0) set_status(app, "Select a note first (Enter expands group)");
        return;
    }
    app->searching = false;
    app->confirm_delete = true;
    app->delete_input[0] = '\0';
    app->delete_len = 0;
    app->delete_cursor = 0;
    app->status_msg[0] = '\0';
    app->status_ticks = 0;
}

static void handle_delete_confirm_event(zd_app_t *app, zd_event_t ev) {
    if (app->filtered_count == 0 || app->selected >= app->filtered_count) {
        app->confirm_delete = false;
        return;
    }

    if (ev.kind == EV_ESC) {
        app->confirm_delete = false;
        app->delete_input[0] = '\0';
        app->delete_len = 0;
        app->delete_cursor = 0;
        app->status_msg[0] = '\0';
        app->status_ticks = 0;
        return;
    }
    bool modified = false;
    if (edit_line_event(app->delete_input, sizeof(app->delete_input),
                        &app->delete_len, &app->delete_cursor, ev, &modified)) {
        return;
    }
    if (ev.kind == EV_ENTER) {
        const zd_note_t *n = &app->notes.items[app->filtered[app->selected]];
        if (strcmp(app->delete_input, n->title) != 0) {
            set_status(app, "Name does not match — try again or press Esc to cancel");
            return;
        }

        char title_copy[256];
        char path_copy[1400];
        snprintf(title_copy, sizeof(title_copy), "%s", n->title);
        snprintf(path_copy, sizeof(path_copy), "%s", n->full_path);

        app->confirm_delete = false;
        app->delete_input[0] = '\0';
        app->delete_len = 0;
        app->delete_cursor = 0;

        /* Verify parent directory stays inside note_dir before unlinking. */
        char parent_copy[1400];
        snprintf(parent_copy, sizeof(parent_copy), "%s", path_copy);
        char *slash = strrchr(parent_copy, '/');
        if (slash && slash > parent_copy) *slash = '\0';
        if (!zd_path_within_dir(app->cfg.note_dir, parent_copy)) {
            set_status(app, "Refused to delete path outside note-location");
            return;
        }

        if (unlink(path_copy) != 0) {
            set_status(app, "Failed to delete file");
            return;
        }
        zd_prune_empty_dirs(app->cfg.note_dir, path_copy);

        size_t prev_cursor = app->list_cursor;
        char err[256];
        (void)zd_notes_load(&app->notes, &app->cfg, err, sizeof(err));
        app->reload_gen++;
        zd_app_filter_reset(app);
        zd_app_filter(app);
        if (app->row_count == 0) {
            app->list_cursor = 0;
            app->selected = 0;
        } else {
            app->list_cursor = (prev_cursor < app->row_count)
                ? prev_cursor : (app->row_count - 1u);
            sync_selected_from_cursor(app);
        }
        app->view = VIEW_LIST;
        app->note_scroll = 0;

        char msg[160];
        snprintf(msg, sizeof(msg), "Deleted \"%.140s\"", title_copy);
        set_status(app, msg);
    }
}

static void activate_current_row(zd_app_t *app) {
    if (app->list_cursor >= app->row_count) return;
    const zd_list_row_t *row = &app->rows[app->list_cursor];
    if (row->kind == ROW_GROUP) {
        if (row->group_idx < app->group_count) {
            if (app->query[0] != '\0') {
                app->groups[row->group_idx].search_collapsed =
                    !app->groups[row->group_idx].search_collapsed;
            } else {
                app->groups[row->group_idx].expanded =
                    !app->groups[row->group_idx].expanded;
            }
            zd_app_rebuild_rows(app);
        }
    } else if (row->filtered_idx < app->filtered_count) {
        app->selected = row->filtered_idx;
        app->view = VIEW_NOTE;
        app->note_scroll = 0;
    }
}

static void collapse_current_group(zd_app_t *app) {
    if (app->list_cursor >= app->row_count) return;
    const zd_list_row_t *row = &app->rows[app->list_cursor];
    if (row->group_idx >= app->group_count) return;

    char cat[256];
    snprintf(cat, sizeof(cat), "%s", app->groups[row->group_idx].category);
    if (app->query[0] != '\0') {
        if (!app->groups[row->group_idx].search_collapsed) {
            app->groups[row->group_idx].search_collapsed = true;
            zd_app_rebuild_rows(app);
            zd_app_focus_group(app, cat);
        }
    } else if (app->groups[row->group_idx].expanded) {
        app->groups[row->group_idx].expanded = false;
        zd_app_rebuild_rows(app);
        zd_app_focus_group(app, cat);
    }
}

static void handle_list_event(zd_app_t *app, zd_event_t ev) {
    int list_h = app->term_rows - 4;
    if (list_h < 1) list_h = 1;
    size_t page = (size_t)(list_h > 2 ? list_h - 1 : 1);

    if (app->searching) {
        if (ev.kind == EV_ESC) {
            app->searching = false;
            app->query[0] = '\0';
            app->query_len = 0;
            app->query_cursor = 0;
            zd_app_filter(app);
            return;
        }
        if (ev.kind == EV_ENTER) {
            app->searching = false;
            activate_current_row(app);
            return;
        }
        if (ev.kind == EV_BACKSPACE && app->query_len == 0) {
            app->searching = false;
            return;
        }
        bool modified = false;
        if (edit_line_event(app->query, sizeof(app->query),
                            &app->query_len, &app->query_cursor, ev, &modified)) {
            if (modified) zd_app_filter(app);
            return;
        }
        /* Allow up/down/page keys to navigate even while search bar is active */
    }

    switch (ev.kind) {
    case EV_UP:
        if (app->row_count > 0) {
            app->list_cursor = (app->list_cursor == 0)
                ? (app->row_count - 1u) : (app->list_cursor - 1u);
            sync_selected_from_cursor(app);
        }
        break;
    case EV_DOWN:
        if (app->row_count > 0) {
            app->list_cursor = (app->list_cursor + 1u < app->row_count)
                ? (app->list_cursor + 1u) : 0u;
            sync_selected_from_cursor(app);
        }
        break;
    case EV_PGUP:
    case EV_CTRL_U:
        app->list_cursor = (app->list_cursor > page) ? (app->list_cursor - page) : 0;
        sync_selected_from_cursor(app);
        break;
    case EV_PGDN:
    case EV_CTRL_D:
        if (app->row_count > 0) {
            app->list_cursor += page;
            if (app->list_cursor >= app->row_count) {
                app->list_cursor = app->row_count - 1u;
            }
            sync_selected_from_cursor(app);
        }
        break;
    case EV_HOME:
        app->list_cursor = 0;
        sync_selected_from_cursor(app);
        break;
    case EV_END:
        if (app->row_count > 0) {
            app->list_cursor = app->row_count - 1u;
            sync_selected_from_cursor(app);
        }
        break;
    case EV_ENTER:
    case EV_RIGHT:
        activate_current_row(app);
        break;
    case EV_LEFT:
        collapse_current_group(app);
        break;
    case EV_TAB:
        zd_app_toggle_all_groups(app);
        break;
    case EV_ESC:
        if (app->query[0]) {
            app->query[0] = '\0';
            app->query_len = 0;
            app->query_cursor = 0;
            zd_app_filter(app);
        }
        break;
    case EV_MOUSE_SCROLL_UP:
        app->list_cursor = (app->list_cursor >= 3) ? (app->list_cursor - 3) : 0;
        sync_selected_from_cursor(app);
        break;
    case EV_MOUSE_SCROLL_DOWN:
        if (app->row_count > 0) {
            app->list_cursor += 3;
            if (app->list_cursor >= app->row_count) {
                app->list_cursor = app->row_count - 1u;
            }
            sync_selected_from_cursor(app);
        }
        break;
    case EV_MOUSE_CLICK:
        if (ev.mouse_row >= 3 && ev.mouse_row <= app->term_rows - 2) {
            size_t idx = app->list_scroll + (size_t)(ev.mouse_row - 3);
            if (idx < app->row_count) {
                app->list_cursor = idx;
                app->searching = false;
                activate_current_row(app);
            }
        }
        break;
    case EV_CHAR:
        if (ev.ch == 'q' || ev.ch == 'Q') app->running = false;
        else if (ev.ch == 'j') {
            if (app->row_count > 0) {
                app->list_cursor = (app->list_cursor + 1u < app->row_count)
                    ? (app->list_cursor + 1u) : 0u;
                sync_selected_from_cursor(app);
            }
        } else if (ev.ch == 'k') {
            if (app->row_count > 0) {
                app->list_cursor = (app->list_cursor == 0)
                    ? (app->row_count - 1u) : (app->list_cursor - 1u);
                sync_selected_from_cursor(app);
            }
        } else if (ev.ch == 'l') {
            activate_current_row(app);
        } else if (ev.ch == ' ') {
            if (app->list_cursor < app->row_count &&
                app->rows[app->list_cursor].kind == ROW_GROUP) {
                activate_current_row(app);
            }
        } else if (ev.ch == 'z') {
            zd_app_toggle_all_groups(app);
        } else if (ev.ch == 'g') {
            app->list_cursor = 0;
            sync_selected_from_cursor(app);
        } else if (ev.ch == 'G') {
            if (app->row_count > 0) {
                app->list_cursor = app->row_count - 1u;
                sync_selected_from_cursor(app);
            }
        } else if (ev.ch == '/') {
            app->searching = true;
            app->query_cursor = app->query_len;
        } else if (ev.ch == 'n') {
            begin_new_note(app);
        } else if (ev.ch == 'e') {
            edit_current_note(app);
        } else if (ev.ch == 'm') {
            begin_move_note(app);
        } else if (ev.ch == 'M') {
            begin_rename_tag(app);
        } else if (ev.ch == 'r') {
            reload_notes(app);
        } else if (ev.ch == 'R') {
            begin_delete_confirm(app);
        } else if (ev.ch == 'h' || ev.ch == '?') {
            app->show_help = true;
            app->help_scroll = 0;
        }
        break;
    default:
        break;
    }
}

static void handle_note_event(zd_app_t *app, zd_event_t ev) {
    int body_h = app->term_rows - 4;
    if (body_h < 1) body_h = 1;
    size_t max_scroll = (app->note_lines > (size_t)body_h)
        ? (app->note_lines - (size_t)body_h) : 0;
    size_t half = (size_t)(body_h > 2 ? body_h / 2 : 1);

    switch (ev.kind) {
    case EV_ESC:
    case EV_BACKSPACE:
    case EV_LEFT:
        app->view = VIEW_LIST;
        app->note_scroll = 0;
        zd_app_focus_note(app, app->selected);
        break;
    case EV_UP:
        if (app->filtered_count > 0) {
            app->selected = (app->selected == 0)
                ? (app->filtered_count - 1u) : (app->selected - 1u);
            app->note_scroll = 0;
        }
        break;
    case EV_DOWN:
        if (app->filtered_count > 0) {
            app->selected = (app->selected + 1u < app->filtered_count)
                ? (app->selected + 1u) : 0u;
            app->note_scroll = 0;
        }
        break;
    case EV_PGUP:
    case EV_CTRL_U:
        app->note_scroll = (app->note_scroll > half) ? (app->note_scroll - half) : 0;
        break;
    case EV_PGDN:
    case EV_CTRL_D:
        app->note_scroll += half;
        if (app->note_scroll > max_scroll) app->note_scroll = max_scroll;
        break;
    case EV_HOME:
        app->note_scroll = 0;
        break;
    case EV_END:
        app->note_scroll = max_scroll;
        break;
    case EV_MOUSE_SCROLL_UP:
        app->note_scroll = (app->note_scroll >= 3) ? (app->note_scroll - 3) : 0;
        break;
    case EV_MOUSE_SCROLL_DOWN:
        app->note_scroll += 3;
        if (app->note_scroll > max_scroll) app->note_scroll = max_scroll;
        break;
    case EV_MOUSE_CLICK:
        /* Clicking "← Back" on row 1 returns to the list */
        if (ev.mouse_row == 1 && ev.mouse_col <= 11) {
            app->view = VIEW_LIST;
            app->note_scroll = 0;
            zd_app_focus_note(app, app->selected);
        }
        break;
    case EV_CHAR:
        if (ev.ch == 'q' || ev.ch == 'Q') {
            app->view = VIEW_LIST;
            app->note_scroll = 0;
            zd_app_focus_note(app, app->selected);
        }
        else if (ev.ch == 'j') { if (app->note_scroll < max_scroll) app->note_scroll++; }
        else if (ev.ch == 'k') { if (app->note_scroll > 0) app->note_scroll--; }
        else if (ev.ch == 'g') { app->note_scroll = 0; }
        else if (ev.ch == 'G') { app->note_scroll = max_scroll; }
        else if (ev.ch == 'e') { edit_current_note(app); }
        else if (ev.ch == 'm') { begin_move_note(app); }
        else if (ev.ch == 'M') { begin_rename_tag(app); }
        else if (ev.ch == 'r') { reload_notes(app); }
        else if (ev.ch == 'R') { begin_delete_confirm(app); }
        else if (ev.ch == 'h' || ev.ch == '?') { app->show_help = true; app->help_scroll = 0; }
        else if (ev.ch == 'c') {
            const zd_note_t *n = &app->notes.items[app->filtered[app->selected]];
            if (n->first_cmd && n->first_cmd[0]) {
                if (zd_clipboard_copy(n->first_cmd, strlen(n->first_cmd))) {
                    set_status(app, "Copied command to clipboard!");
                } else {
#if defined(__APPLE__)
                    set_status(app, "Clipboard copy failed (pbcopy unavailable)");
#else
                    set_status(app, "Clipboard copy failed (install wl-clipboard or xclip)");
#endif
                }
            } else {
                set_status(app, "No code block found in this note");
            }
        }
        break;
    default:
        break;
    }
}

static void handle_help_event(zd_app_t *app, zd_event_t ev) {
    switch (ev.kind) {
    case EV_ESC:
    case EV_ENTER:
    case EV_MOUSE_CLICK:
        app->show_help = false;
        break;
    case EV_UP:
    case EV_MOUSE_SCROLL_UP:
        if (app->help_scroll > 0) app->help_scroll--;
        break;
    case EV_DOWN:
    case EV_MOUSE_SCROLL_DOWN:
        app->help_scroll++;
        break;
    case EV_CHAR:
        if (ev.ch == 'h' || ev.ch == '?' || ev.ch == 'q' || ev.ch == 'Q') {
            app->show_help = false;
        } else if (ev.ch == 'k') {
            if (app->help_scroll > 0) app->help_scroll--;
        } else if (ev.ch == 'j') {
            app->help_scroll++;
        }
        break;
    default:
        break;
    }
}

static void print_help(void) {
    printf(
        RAWA_NAME " %s - terminal markdown note & command browser\n\n"
        "Usage:\n"
        "  " RAWA_NAME " [OPTIONS] [query...]\n\n"
        "Options:\n"
        "  -d, --dir <path>          Override note directory from ~/.config/" RAWA_NAME "/config\n"
        "  -h, --help                Show this help message\n"
        "  -V, --version             Show version\n\n"
        "Config (~/.config/" RAWA_NAME "/config):\n"
        "  Required:\n"
        "    note-location = <path>    Directory containing your .md notes\n\n"
        "  Optional:\n"
        "    editor = <cmd>            Editor for new/edit (default: $VISUAL, $EDITOR, vi)\n"
        "    template = <path>         New note template (default: ~/.config/" RAWA_NAME "/template.md)\n"
        "    show-categories = <bool>  Group subfolders as categories (true/false, default: true)\n"
        "    collapse-groups = <bool>  Start category groups collapsed (true/false, default: true)\n"
        "    sort = <mode>             Sort order within categories (title/filename, default: title)\n\n"
        "Examples:\n"
        "  " RAWA_NAME "             Open all notes\n"
        "  " RAWA_NAME " vim         Open pre-filtered to 'vim'\n"
        "  " RAWA_NAME " @tools      Open pre-filtered to the [tools] tag\n",
        RAWA_VERSION);
}

int main(int argc, char **argv) {
    const char *override_dir = NULL;
    char init_query[128] = {0};
    size_t init_qlen = 0;
    bool end_opts = false;

    for (int i = 1; i < argc; i++) {
        if (!end_opts && strcmp(argv[i], "--") == 0) {
            end_opts = true;
        } else if (!end_opts && (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0)) {
            print_help();
            return 0;
        } else if (!end_opts && (strcmp(argv[i], "-V") == 0 || strcmp(argv[i], "--version") == 0)) {
            printf(RAWA_NAME " %s\n", RAWA_VERSION);
            return 0;
        } else if (!end_opts && (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--dir") == 0)) {
            if (i + 1 >= argc) {
                fprintf(stderr, RAWA_NAME ": %s requires a directory path\n", argv[i]);
                return 2;
            }
            override_dir = argv[++i];
        } else if (!end_opts && argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, RAWA_NAME ": unknown option '%s' (try --help)\n", argv[i]);
            return 2;
        } else {
            /* Positional arguments pre-fill the search filter on launch. */
            size_t alen = strlen(argv[i]);
            if (init_qlen > 0 && init_qlen + 1u < sizeof(init_query)) {
                init_query[init_qlen++] = ' ';
            }
            size_t avail = sizeof(init_query) - 1u - init_qlen;
            size_t copy = alen < avail ? alen : avail;
            if (copy > 0) {
                memcpy(init_query + init_qlen, argv[i], copy);
                init_qlen += copy;
                init_query[init_qlen] = '\0';
            }
        }
    }

    zd_app_t app;
    memset(&app, 0, sizeof(app));
    app.running = true;
    if (init_qlen > 0) {
        memcpy(app.query, init_query, init_qlen + 1u);
        app.query_len = init_qlen;
        app.query_cursor = init_qlen;
    }

    char err[1024] = {0};
    if (!zd_config_load(&app.cfg, override_dir, err, sizeof(err))) {
        fprintf(stderr, RAWA_NAME ": %s\n", err);
        return 1;
    }
    if (!zd_notes_load(&app.notes, &app.cfg, err, sizeof(err))) {
        fprintf(stderr, RAWA_NAME ": %s\n", err);
        return 1;
    }
    zd_app_filter(&app);

    if (!zd_tui_init(&app)) {
        fprintf(stderr, RAWA_NAME ": must be run in an interactive terminal\n");
        zd_app_free(&app);
        return 1;
    }

    zd_tui_render(&app);

    while (app.running) {
        /* Sleep indefinitely (0 wakeups/sec) while idle; only poll at 100ms for toast expiry. */
        int poll_ms = (app.status_ticks > 0) ? 100 : -1;
        zd_event_t ev = zd_tui_poll_event(poll_ms);
        bool dirty = false;

        if (ev.kind == EV_NONE) {
            if (app.status_ticks > 0) {
                app.status_ticks--;
                if (app.status_ticks == 0) {
                    app.status_msg[0] = '\0';
                    dirty = true;
                }
            }
        } else if (ev.kind == EV_CTRL_C) {
            app.running = false;
        } else if (ev.kind == EV_RESIZE) {
            zd_tui_update_size(&app);
            dirty = true;
        } else {
            if (app.show_help) handle_help_event(&app, ev);
            else if (app.confirm_delete) handle_delete_confirm_event(&app, ev);
            else if (app.creating_note || app.moving_note || app.renaming_tag) handle_path_prompt_event(&app, ev);
            else if (app.view == VIEW_LIST) handle_list_event(&app, ev);
            else handle_note_event(&app, ev);
            dirty = true;
        }

        if (app.running && dirty) {
            zd_tui_render(&app);
        }
    }

    zd_tui_shutdown();
    zd_app_free(&app);
    return 0;
}
