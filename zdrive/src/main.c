#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "zdrive.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- Lightweight Clipboard Copy (wl-copy / xclip / xsel) ---- */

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
                app->selected = i;
                break;
            }
        }
    }
}

static void reload_notes(zd_app_t *app) {
    char prev_path[1024] = {0};
    if (app->filtered_count > 0 && app->selected < app->filtered_count) {
        snprintf(prev_path, sizeof(prev_path), "%s",
                 app->notes.items[app->filtered[app->selected]].rel_path);
    }
    reload_notes_select(app, prev_path);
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
    if (app->filtered_count == 0 || app->selected >= app->filtered_count) return;
    char full_path[1500];
    char rel_path[1500];
    snprintf(full_path, sizeof(full_path), "%s",
             app->notes.items[app->filtered[app->selected]].full_path);
    snprintf(rel_path, sizeof(rel_path), "%s",
             app->notes.items[app->filtered[app->selected]].rel_path);

    if (launch_editor(app, full_path)) {
        reload_notes_select(app, rel_path);
        set_status(app, "Saved and reloaded note");
    }
}

static void begin_new_note(zd_app_t *app) {
    app->searching = false;
    app->confirm_delete = false;
    app->creating_note = true;
    app->new_input[0] = '\0';
    app->new_len = 0;
    app->status_msg[0] = '\0';
    app->status_ticks = 0;
}

static void handle_new_note_event(zd_app_t *app, zd_event_t ev) {
    if (ev.kind == EV_ESC) {
        app->creating_note = false;
        app->new_input[0] = '\0';
        app->new_len = 0;
        app->status_msg[0] = '\0';
        app->status_ticks = 0;
        return;
    }
    if (ev.kind == EV_CTRL_U) {
        app->new_input[0] = '\0';
        app->new_len = 0;
        return;
    }
    if (ev.kind == EV_BACKSPACE) {
        if (app->new_len > 0) app->new_input[--app->new_len] = '\0';
        return;
    }
    if (ev.kind == EV_CHAR) {
        if (app->new_len + 1u < sizeof(app->new_input)) {
            app->new_input[app->new_len++] = (char)ev.ch;
            app->new_input[app->new_len] = '\0';
        }
        return;
    }
    if (ev.kind == EV_ENTER) {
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

        bool ok = launch_editor(app, full_path);

        /* Clean up 0-byte file if the user emptied it before exiting. */
        struct stat st;
        if (stat(full_path, &st) == 0 && st.st_size == 0) {
            (void)unlink(full_path);
        }

        /* Clear any active search filter so the newly created note is visible. */
        app->query[0] = '\0';
        app->query_len = 0;
        reload_notes_select(app, rel_path);
        if (ok) {
            char msg[160];
            snprintf(msg, sizeof(msg), "Opened %.140s", rel_path);
            set_status(app, msg);
        }
    }
}

static void begin_delete_confirm(zd_app_t *app) {
    if (app->filtered_count == 0 || app->selected >= app->filtered_count) return;
    app->searching = false;
    app->confirm_delete = true;
    app->delete_input[0] = '\0';
    app->delete_len = 0;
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
        app->status_msg[0] = '\0';
        app->status_ticks = 0;
        return;
    }
    if (ev.kind == EV_CTRL_U) {
        app->delete_input[0] = '\0';
        app->delete_len = 0;
        return;
    }
    if (ev.kind == EV_BACKSPACE) {
        if (app->delete_len > 0) {
            app->delete_input[--app->delete_len] = '\0';
        }
        return;
    }
    if (ev.kind == EV_CHAR) {
        if (app->delete_len + 1u < sizeof(app->delete_input)) {
            app->delete_input[app->delete_len++] = (char)ev.ch;
            app->delete_input[app->delete_len] = '\0';
        }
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

        size_t prev_sel = app->selected;
        char err[256];
        (void)zd_notes_load(&app->notes, &app->cfg, err, sizeof(err));
        app->reload_gen++;
        zd_app_filter_reset(app);
        zd_app_filter(app);
        if (app->filtered_count == 0) {
            app->selected = 0;
            app->view = VIEW_LIST;
        } else {
            app->selected = (prev_sel < app->filtered_count)
                ? prev_sel : (app->filtered_count - 1u);
            app->view = VIEW_LIST;
        }
        app->note_scroll = 0;

        char msg[160];
        snprintf(msg, sizeof(msg), "Deleted \"%.140s\"", title_copy);
        set_status(app, msg);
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
            zd_app_filter(app);
            return;
        }
        if (ev.kind == EV_ENTER) {
            app->searching = false;
            if (app->filtered_count > 0) {
                app->view = VIEW_NOTE;
                app->note_scroll = 0;
            }
            return;
        }
        if (ev.kind == EV_BACKSPACE) {
            if (app->query_len > 0) {
                app->query[--app->query_len] = '\0';
                zd_app_filter(app);
            } else {
                app->searching = false;
            }
            return;
        }
        if (ev.kind == EV_CHAR) {
            if (app->query_len + 1u < sizeof(app->query)) {
                app->query[app->query_len++] = (char)ev.ch;
                app->query[app->query_len] = '\0';
                zd_app_filter(app);
            }
            return;
        }
        /* Allow arrow keys to navigate even while search bar is active */
    }

    switch (ev.kind) {
    case EV_UP:
        if (app->selected > 0) app->selected--;
        break;
    case EV_DOWN:
        if (app->filtered_count > 0 && app->selected + 1u < app->filtered_count) {
            app->selected++;
        }
        break;
    case EV_PGUP:
    case EV_CTRL_U:
        app->selected = (app->selected > page) ? (app->selected - page) : 0;
        break;
    case EV_PGDN:
    case EV_CTRL_D:
        if (app->filtered_count > 0) {
            app->selected += page;
            if (app->selected >= app->filtered_count) {
                app->selected = app->filtered_count - 1u;
            }
        }
        break;
    case EV_HOME:
        app->selected = 0;
        break;
    case EV_END:
        if (app->filtered_count > 0) app->selected = app->filtered_count - 1u;
        break;
    case EV_ENTER:
    case EV_RIGHT:
        if (app->filtered_count > 0) {
            app->view = VIEW_NOTE;
            app->note_scroll = 0;
        }
        break;
    case EV_ESC:
        if (app->query[0]) {
            app->query[0] = '\0';
            app->query_len = 0;
            zd_app_filter(app);
        }
        break;
    case EV_MOUSE_SCROLL_UP:
        app->selected = (app->selected >= 3) ? (app->selected - 3) : 0;
        break;
    case EV_MOUSE_SCROLL_DOWN:
        if (app->filtered_count > 0) {
            app->selected += 3;
            if (app->selected >= app->filtered_count) {
                app->selected = app->filtered_count - 1u;
            }
        }
        break;
    case EV_MOUSE_CLICK:
        if (ev.mouse_row >= 3 && ev.mouse_row <= app->term_rows - 2) {
            size_t idx = app->list_scroll + (size_t)(ev.mouse_row - 3);
            if (idx < app->filtered_count) {
                app->selected = idx;
                app->searching = false;
                app->view = VIEW_NOTE;
                app->note_scroll = 0;
            }
        }
        break;
    case EV_CHAR:
        if (ev.ch == 'q') app->running = false;
        else if (ev.ch == 'j') {
            if (app->filtered_count > 0 && app->selected + 1u < app->filtered_count) {
                app->selected++;
            }
        } else if (ev.ch == 'k') {
            if (app->selected > 0) app->selected--;
        } else if (ev.ch == 'l') {
            if (app->filtered_count > 0) {
                app->view = VIEW_NOTE;
                app->note_scroll = 0;
            }
        } else if (ev.ch == 'g') {
            app->selected = 0;
        } else if (ev.ch == 'G') {
            if (app->filtered_count > 0) app->selected = app->filtered_count - 1u;
        } else if (ev.ch == '/') {
            app->searching = true;
        } else if (ev.ch == 'n') {
            begin_new_note(app);
        } else if (ev.ch == 'e') {
            edit_current_note(app);
        } else if (ev.ch == 'r') {
            reload_notes(app);
        } else if (ev.ch == 'R') {
            begin_delete_confirm(app);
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
        break;
    case EV_UP:
        if (app->selected > 0) {
            app->selected--;
            app->note_scroll = 0;
        }
        break;
    case EV_DOWN:
        if (app->filtered_count > 0 && app->selected + 1u < app->filtered_count) {
            app->selected++;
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
        }
        break;
    case EV_CHAR:
        if (ev.ch == 'q') app->running = false;
        else if (ev.ch == 'h') { app->view = VIEW_LIST; app->note_scroll = 0; }
        else if (ev.ch == 'j') { if (app->note_scroll < max_scroll) app->note_scroll++; }
        else if (ev.ch == 'k') { if (app->note_scroll > 0) app->note_scroll--; }
        else if (ev.ch == 'g') { app->note_scroll = 0; }
        else if (ev.ch == 'G') { app->note_scroll = max_scroll; }
        else if (ev.ch == 'e') { edit_current_note(app); }
        else if (ev.ch == 'r') { reload_notes(app); }
        else if (ev.ch == 'R') { begin_delete_confirm(app); }
        else if (ev.ch == 'c') {
            const zd_note_t *n = &app->notes.items[app->filtered[app->selected]];
            if (n->first_cmd && n->first_cmd[0]) {
                if (zd_clipboard_copy(n->first_cmd, strlen(n->first_cmd))) {
                    set_status(app, "Copied command to clipboard!");
                } else {
                    set_status(app, "Clipboard copy failed (install wl-clipboard or xclip)");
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

static void print_help(void) {
    printf(
        "zdrive %s - terminal markdown note & command browser\n\n"
        "Usage:\n"
        "  zdrive [OPTIONS]\n\n"
        "Options:\n"
        "  -d, --dir <path>   Override note directory from ~/.config/zdrive/config\n"
        "  -h, --help         Show this help message\n"
        "  -V, --version      Show version\n\n"
        "Config file: ~/.config/zdrive/config\n"
        "  note-location = ~/notes/zdrive\n",
        ZDRIVE_VERSION);
}

int main(int argc, char **argv) {
    const char *override_dir = NULL;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_help();
            return 0;
        } else if (strcmp(argv[i], "-V") == 0 || strcmp(argv[i], "--version") == 0) {
            printf("zdrive %s\n", ZDRIVE_VERSION);
            return 0;
        } else if ((strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--dir") == 0) && i + 1 < argc) {
            override_dir = argv[++i];
        } else {
            fprintf(stderr, "zdrive: unknown option '%s' (try --help)\n", argv[i]);
            return 2;
        }
    }

    zd_app_t app;
    memset(&app, 0, sizeof(app));
    app.running = true;

    char err[1024] = {0};
    if (!zd_config_load(&app.cfg, override_dir, err, sizeof(err))) {
        fprintf(stderr, "zdrive: %s\n", err);
        return 1;
    }
    if (!zd_notes_load(&app.notes, &app.cfg, err, sizeof(err))) {
        fprintf(stderr, "zdrive: %s\n", err);
        return 1;
    }
    zd_app_filter(&app);

    if (!zd_tui_init(&app)) {
        fprintf(stderr, "zdrive: must be run in an interactive terminal\n");
        free(app.filtered);
        zd_notes_free(&app.notes);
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
            if (app.confirm_delete) handle_delete_confirm_event(&app, ev);
            else if (app.creating_note) handle_new_note_event(&app, ev);
            else if (app.view == VIEW_LIST) handle_list_event(&app, ev);
            else handle_note_event(&app, ev);
            dirty = true;
        }

        if (app.running && dirty) {
            zd_tui_render(&app);
        }
    }

    zd_tui_shutdown();
    free(app.filtered);
    zd_notes_free(&app.notes);
    return 0;
}
