#ifndef ZDRIVE_H
#define ZDRIVE_H

#include <stdbool.h>
#include <stddef.h>

#define ZDRIVE_VERSION "0.1.0"

typedef enum {
    SORT_TITLE = 0,
    SORT_FILENAME
} zd_sort_t;

typedef struct {
    char      note_dir[1024];
    char      config_path[1024];
    char      template_path[1024];
    char      editor[256];
    bool      show_categories;
    zd_sort_t sort_mode;
} zd_config_t;

typedef struct {
    char *title;      /* Parsed from first "# Heading", or filename stem */
    char *category;   /* Subdirectory relative to note_dir, or "" */
    char *rel_path;   /* Relative file path inside note_dir */
    char *full_path;  /* Absolute file path */
    char *first_cmd;  /* First fenced code block contents, or "" */
    char *content;    /* Full raw markdown text */
} zd_note_t;

typedef struct {
    zd_note_t *items;
    size_t     count;
    size_t     cap;
} zd_notes_t;

typedef enum {
    VIEW_LIST = 0,
    VIEW_NOTE
} zd_view_t;

typedef struct {
    zd_config_t cfg;
    zd_notes_t  notes;

    /* Filtered indices into notes.items */
    size_t *filtered;
    size_t  filtered_count;
    size_t  filtered_cap;

    zd_view_t view;
    size_t    selected;      /* Index in filtered[] */
    size_t    list_scroll;   /* Top visible index in filtered[] */
    size_t    note_scroll;   /* Top visible rendered line in note view */
    size_t    note_lines;    /* Total rendered lines in current note view */

    bool   searching;
    char   query[128];
    size_t query_len;
    char   prev_query[128];

    bool   confirm_delete;
    char   delete_input[256];
    size_t delete_len;

    bool   creating_note;
    char   new_input[256];
    size_t new_len;

    char   status_msg[160];
    int    status_ticks;
    unsigned long reload_gen;

    int    term_rows;
    int    term_cols;
    bool   running;
} zd_app_t;

/* Key / mouse input events */
typedef enum {
    EV_NONE = 0,
    EV_CHAR,
    EV_UP,
    EV_DOWN,
    EV_LEFT,
    EV_RIGHT,
    EV_PGUP,
    EV_PGDN,
    EV_HOME,
    EV_END,
    EV_ENTER,
    EV_ESC,
    EV_BACKSPACE,
    EV_CTRL_C,
    EV_CTRL_U,
    EV_CTRL_D,
    EV_MOUSE_CLICK,
    EV_MOUSE_SCROLL_UP,
    EV_MOUSE_SCROLL_DOWN,
    EV_RESIZE
} zd_ev_kind_t;

typedef struct {
    zd_ev_kind_t kind;
    unsigned char ch;
    int mouse_col; /* 1-based */
    int mouse_row; /* 1-based */
} zd_event_t;

/* ---- Config & Notes (src/notes.c) ---- */
bool zd_config_load(zd_config_t *cfg, const char *override_dir,
                    char *errbuf, size_t errbuf_sz);
bool zd_notes_load(zd_notes_t *notes, const zd_config_t *cfg,
                   char *errbuf, size_t errbuf_sz);
bool zd_note_create(const zd_config_t *cfg, const char *input,
                    char *out_full_path, size_t out_full_sz,
                    char *out_rel_path, size_t out_rel_sz,
                    char *errbuf, size_t errbuf_sz);
bool zd_path_within_dir(const char *root_dir, const char *candidate_path);
void zd_notes_free(zd_notes_t *notes);
void zd_app_filter(zd_app_t *app);
void zd_app_filter_reset(zd_app_t *app);

/* ---- TUI Engine (src/tui.c) ---- */
bool zd_tui_init(zd_app_t *app);
void zd_tui_shutdown(void);
void zd_tui_update_size(zd_app_t *app);
zd_event_t zd_tui_poll_event(int timeout_ms);
void zd_tui_render(zd_app_t *app);

/* ---- Clipboard Helper (src/main.c) ---- */
bool zd_clipboard_copy(const char *data, size_t len);

#endif /* ZDRIVE_H */
