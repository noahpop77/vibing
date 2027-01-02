#include "canvas.h"
#include "config.h"
#include "modes.h"
#include "palette.h"
#include "term.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ============================================================================
 * Wofi-style searchable mode launcher (live preview + fuzzy highlight)
 * ============================================================================ */

#define MENU_QUERY_MAX 48

typedef struct {
    int open;
    char query[MENU_QUERY_MAX + 1];
    int query_len;
    int matches[MODE_COUNT];
    int match_count;
    int selected;
    int scroll;

    /* Last rendered box rect for mouse hit-testing (when mouse is enabled) */
    int box_x0, box_y0, box_w, box_h, list_y0, visible_rows;

    /* Live preview + zero-loss Esc revert state */
    ModeInstance preview_inst;
    int has_preview;
    ModeId orig_mode;
    int orig_size;
    PaletteId orig_palette;
} ModeMenu;

static int str_contains_ci(const char *hay, const char *needle) {
    if (!needle || !*needle) return 1;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nlen && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return (int)(p - hay);
    }
    return -1;
}

static int fuzzy_score_str(const char *name, const char *query, uint8_t *hl_mask, size_t hl_cap) {
    if (hl_mask && hl_cap > 0) memset(hl_mask, 0, hl_cap);
    if (!query || !*query) return 1;

    int sub = str_contains_ci(name, query);
    if (sub >= 0) {
        size_t qlen = strlen(query);
        if (hl_mask) {
            for (size_t i = 0; i < qlen && (size_t)sub + i < hl_cap; i++) {
                hl_mask[(size_t)sub + i] = 1;
            }
        }
        if (sub == 0 && strlen(name) == qlen) return 10000;
        if (sub == 0) return 5000 - (int)strlen(name);
        return 3000 - sub * 10;
    }

    int score = 0;
    int ni = 0;
    int streak = 0;
    for (int qi = 0; query[qi]; qi++) {
        char qc = (char)tolower((unsigned char)query[qi]);
        int found = 0;
        while (name[ni]) {
            char nc = (char)tolower((unsigned char)name[ni]);
            if (nc == qc) {
                score += 10 + streak * 6;
                if (ni == 0) score += 12;
                if (hl_mask && (size_t)ni < hl_cap) hl_mask[ni] = 1;
                streak++;
                ni++;
                found = 1;
                break;
            }
            streak = 0;
            ni++;
        }
        if (!found) {
            if (hl_mask && hl_cap > 0) memset(hl_mask, 0, hl_cap);
            return 0;
        }
    }
    return 1000 + score;
}

static int mode_match_score(ModeId id, const char *query) {
    if (!query || !*query) return 1;
    const ModeInfo *info = mode_get_info(id);
    int sc = fuzzy_score_str(info->name, query, NULL, 0);
    if (sc > 0) return sc;
    int dpos = str_contains_ci(info->desc, query);
    if (dpos >= 0) return 200 - (dpos < 150 ? dpos : 150);
    return 0;
}

static void menu_refilter(ModeMenu *menu, int keep_selected) {
    int scores[MODE_COUNT];
    int count = 0;

    for (int i = 0; i < MODE_COUNT; i++) {
        int sc = mode_match_score((ModeId)i, menu->query);
        if (sc > 0) {
            menu->matches[count] = i;
            scores[count] = sc;
            count++;
        }
    }

    for (int i = 1; i < count; i++) {
        int m = menu->matches[i];
        int s = scores[i];
        int j = i - 1;
        while (j >= 0 && (scores[j] < s || (scores[j] == s && menu->matches[j] > m))) {
            menu->matches[j + 1] = menu->matches[j];
            scores[j + 1] = scores[j];
            j--;
        }
        menu->matches[j + 1] = m;
        scores[j + 1] = s;
    }

    menu->match_count = count;
    if (!keep_selected || menu->selected >= count) {
        menu->selected = 0;
        menu->scroll = 0;
    }
}

static void menu_sync_preview(ModeMenu *menu, Config *cfg, int w, int h) {
    if (!menu->open || menu->match_count <= 0) return;

    ModeId target = (ModeId)menu->matches[menu->selected];
    if (target == menu->orig_mode) {
        if (menu->has_preview) {
            mode_free(&menu->preview_inst);
            menu->has_preview = 0;
        }
        cfg->mode = menu->orig_mode;
        cfg->size = menu->orig_size;
        cfg->palette = menu->orig_palette;
        return;
    }

    if (menu->has_preview && menu->preview_inst.id == target) return;

    if (menu->has_preview) {
        mode_free(&menu->preview_inst);
        menu->has_preview = 0;
    }

    const ModeInfo *info = mode_get_info(target);
    cfg->mode = target;
    cfg->size = info->default_size;
    cfg->palette = info->default_palette;
    if (mode_init(&menu->preview_inst, target, w, h, cfg)) {
        menu->has_preview = 1;
    }
}

static void menu_open(ModeMenu *menu, const Config *cfg) {
    menu->open = 1;
    menu->query[0] = '\0';
    menu->query_len = 0;
    menu->orig_mode = cfg->mode;
    menu->orig_size = cfg->size;
    menu->orig_palette = cfg->palette;
    menu->has_preview = 0;

    menu_refilter(menu, 0);

    menu->selected = 0;
    for (int i = 0; i < menu->match_count; i++) {
        if (menu->matches[i] == (int)cfg->mode) {
            menu->selected = i;
            break;
        }
    }
    menu->scroll = 0;
}

static void menu_cancel(ModeMenu *menu, Config *cfg) {
    if (menu->has_preview) {
        mode_free(&menu->preview_inst);
        menu->has_preview = 0;
    }
    cfg->mode = menu->orig_mode;
    cfg->size = menu->orig_size;
    cfg->palette = menu->orig_palette;
    menu->open = 0;
}

static void menu_confirm(ModeMenu *menu, ModeInstance *active_mode, Config *cfg,
                         int w, int h, char *toast, size_t toast_size, double *toast_timer,
                         float *dissolve_t, uint32_t *dissolve_seed) {
    if (menu->match_count <= 0) {
        menu_cancel(menu, cfg);
        return;
    }

    ModeId target = (ModeId)menu->matches[menu->selected];
    const ModeInfo *info = mode_get_info(target);
    if (menu->has_preview && menu->preview_inst.id == target) {
        mode_free(active_mode);
        *active_mode = menu->preview_inst;
        memset(&menu->preview_inst, 0, sizeof(menu->preview_inst));
        menu->has_preview = 0;
        *dissolve_t = 0.0f;
        (*dissolve_seed)++;
    } else if (target != active_mode->id) {
        cfg->mode = target;
        cfg->size = info->default_size;
        cfg->palette = info->default_palette;
        mode_free(active_mode);
        mode_init(active_mode, target, w, h, cfg);
        *dissolve_t = 0.0f;
        (*dissolve_seed)++;
    }

    snprintf(toast, toast_size, "%s", info->desc);
    *toast_timer = 2.0;
    menu->open = 0;
}

static void render_menu(Canvas *c, ModeMenu *menu, const Config *cfg) {
    if (!menu->open || c->width < 24 || c->height < 7) return;

    int box_w = c->width - 8;
    if (box_w > 70) box_w = 70;
    if (box_w < 24) box_w = c->width;

    int max_rows = c->height - 6;
    if (max_rows > 12) max_rows = 12;
    if (max_rows < 2) max_rows = 2;

    int visible = menu->match_count > 0 ? menu->match_count : 1;
    if (visible > max_rows) visible = max_rows;
    int box_h = visible + 4;

    if (menu->selected < menu->scroll) menu->scroll = menu->selected;
    if (menu->selected >= menu->scroll + max_rows) menu->scroll = menu->selected - max_rows + 1;
    if (menu->scroll < 0) menu->scroll = 0;

    int x0 = (c->width - box_w) / 2;
    int y0 = (c->height - box_h) / 2;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;

    menu->box_x0 = x0; menu->box_y0 = y0;
    menu->box_w = box_w; menu->box_h = box_h;
    menu->list_y0 = y0 + 3; menu->visible_rows = visible;

    TermColor def_fg = tc_default();
    ThemeStyle accent = palette_accent_style(cfg->palette, 0, tc_default());

    for (int dy = 0; dy < box_h; dy++) {
        for (int dx = 0; dx < box_w; dx++) {
            canvas_put_ascii(c, x0 + dx, y0 + dy, ' ', def_fg, CELL_ATTR_NONE);
        }
    }

    const char *TL = "\xE2\x95\xAD", *TR = "\xE2\x95\xAE";
    const char *BL = "\xE2\x95\xB0", *BR = "\xE2\x95\xAF";
    const char *HL = "\xE2\x94\x80", *VL = "\xE2\x94\x82";
    const char *ML = "\xE2\x94\x9C", *MR = "\xE2\x94\xA4";

    for (int dx = 1; dx < box_w - 1; dx++) {
        canvas_put_utf8(c, x0 + dx, y0, HL, accent.fg, CELL_ATTR_NONE);
        canvas_put_utf8(c, x0 + dx, y0 + 2, HL, def_fg, CELL_ATTR_DIM);
        canvas_put_utf8(c, x0 + dx, y0 + box_h - 1, HL, accent.fg, CELL_ATTR_NONE);
    }
    for (int dy = 1; dy < box_h - 1; dy++) {
        canvas_put_utf8(c, x0, y0 + dy, VL, accent.fg, CELL_ATTR_NONE);
        canvas_put_utf8(c, x0 + box_w - 1, y0 + dy, VL, accent.fg, CELL_ATTR_NONE);
    }
    canvas_put_utf8(c, x0, y0, TL, accent.fg, CELL_ATTR_BOLD);
    canvas_put_utf8(c, x0 + box_w - 1, y0, TR, accent.fg, CELL_ATTR_BOLD);
    canvas_put_utf8(c, x0, y0 + 2, ML, accent.fg, CELL_ATTR_NONE);
    canvas_put_utf8(c, x0 + box_w - 1, y0 + 2, MR, accent.fg, CELL_ATTR_NONE);
    canvas_put_utf8(c, x0, y0 + box_h - 1, BL, accent.fg, CELL_ATTR_BOLD);
    canvas_put_utf8(c, x0 + box_w - 1, y0 + box_h - 1, BR, accent.fg, CELL_ATTR_BOLD);

    const char *title = " modes (live preview) ";
    canvas_put_text(c, x0 + 2, y0, title, accent.fg, CELL_ATTR_BOLD);

    char count_buf[24];
    snprintf(count_buf, sizeof(count_buf), " %d/%d ", menu->match_count, MODE_COUNT);
    int clen = (int)strlen(count_buf);
    if (box_w - clen - 2 > (int)strlen(title) + 3) {
        canvas_put_text(c, x0 + box_w - clen - 2, y0, count_buf, def_fg, CELL_ATTR_DIM);
    }

    int sy = y0 + 1;
    int inner_w = box_w - 4;
    canvas_put_utf8(c, x0 + 2, sy, "\xE2\x9D\xAF", accent.fg, CELL_ATTR_BOLD);
    if (menu->query_len == 0) {
        const char *ph = "type to filter... (Enter select, Esc revert)";
        for (int i = 0; ph[i] && i < inner_w - 2; i++) {
            canvas_put_ascii(c, x0 + 4 + i, sy, ph[i], def_fg, CELL_ATTR_DIM);
        }
    } else {
        int qstart = 0, avail = inner_w - 3;
        if (menu->query_len > avail) qstart = menu->query_len - avail;
        int qx = x0 + 4;
        for (int i = qstart; i < menu->query_len; i++) {
            canvas_put_ascii(c, qx++, sy, menu->query[i], def_fg, CELL_ATTR_BOLD);
        }
        canvas_put_utf8(c, qx, sy, "\xE2\x96\x8E", accent.fg, CELL_ATTR_BOLD);
    }

    if (menu->match_count == 0) {
        canvas_put_text(c, x0 + 3, y0 + 3, "no matches", def_fg, CELL_ATTR_DIM);
        return;
    }

    for (int r = 0; r < visible && (menu->scroll + r) < menu->match_count; r++) {
        int idx = menu->scroll + r;
        ModeId id = (ModeId)menu->matches[idx];
        const ModeInfo *info = mode_get_info(id);
        int is_sel = (idx == menu->selected);
        int is_orig = (id == menu->orig_mode);
        int ry = y0 + 3 + r;

        if (is_sel) {
            canvas_put_utf8(c, x0 + 2, ry, "\xE2\x96\xB8", accent.fg, CELL_ATTR_BOLD);
        }

        uint8_t hl[32];
        fuzzy_score_str(info->name, menu->query, hl, sizeof(hl));
        int nx = x0 + 4;
        for (size_t i = 0; info->name[i] != '\0'; i++) {
            int matched = (menu->query_len > 0 && i < sizeof(hl) && hl[i]);
            TermColor fg = (is_sel || matched) ? accent.fg : def_fg;
            uint8_t attr = (is_sel || matched) ? CELL_ATTR_BOLD : CELL_ATTR_NONE;
            canvas_put_ascii(c, nx + (int)i, ry, info->name[i], fg, attr);
        }

        int desc_x = nx + 13;
        int desc_max = (x0 + box_w - 2) - desc_x;
        if (is_orig) desc_max -= 3;
        if (desc_max > 4) {
            for (int i = 0; info->desc[i] && i < desc_max; i++) {
                canvas_put_ascii(c, desc_x + i, ry, info->desc[i], def_fg,
                                 is_sel ? CELL_ATTR_NONE : CELL_ATTR_DIM);
            }
        }
        if (is_orig) {
            canvas_put_utf8(c, x0 + box_w - 3, ry, "\xE2\x97\x8F", accent.fg, CELL_ATTR_BOLD);
        }
    }

    if (menu->match_count > max_rows) {
        const char *sh = " up/down to scroll ";
        int slen = (int)strlen(sh);
        if (box_w > slen + 4) {
            canvas_put_text(c, x0 + (box_w - slen) / 2, y0 + box_h - 1, sh, def_fg, CELL_ATTR_DIM);
        }
    }
}

/* ============================================================================
 * Lossless Overlaid Auto-Hiding HUD & Slideshow Helpers
 * ============================================================================ */

static void render_hud(Canvas *c, const Config *cfg, int paused, double actual_fps,
                       const char *toast, double toast_alpha, int hud_visible) {
    if (!hud_visible || c->height < 2) return;

    int y = c->height - 1;
    TermColor def_fg = tc_default();
    ThemeStyle accent = palette_accent_style(cfg->palette, 0, tc_default());
    TermColor pause_fg = tc_ansi(11);

    for (int x = 0; x < c->width; x++) {
        canvas_put_ascii(c, x, y, ' ', def_fg, CELL_ATTR_NONE);
    }

    const ModeInfo *info = mode_get_info(cfg->mode);

    int x = 0;
    if (paused) {
        const char *ptag = " PAUSED ";
        canvas_put_text(c, x, y, ptag, pause_fg, CELL_ATTR_BOLD);
        x += (int)strlen(ptag);
        canvas_put_ascii(c, x++, y, '|', def_fg, CELL_ATTR_DIM);
    }

    char badge[64];
    snprintf(badge, sizeof(badge), " %s ", info->name);
    canvas_put_text(c, x, y, badge, accent.fg, CELL_ATTR_BOLD);
    x += (int)strlen(badge);

    if (toast && toast[0] != '\0' && toast_alpha > 0.05) {
        canvas_put_ascii(c, x++, y, '|', def_fg, CELL_ATTR_DIM);
        canvas_put_ascii(c, x++, y, ' ', def_fg, CELL_ATTR_NONE);
        uint8_t tattr = toast_alpha > 0.45 ? CELL_ATTR_BOLD : CELL_ATTR_DIM;
        canvas_put_text(c, x, y, toast, def_fg, tattr);
        x += (int)strlen(toast);
    } else {
        char meta[96];
        snprintf(meta, sizeof(meta), "| %.1fx | sz:%d%s",
                 cfg->speed, cfg->size, cfg->mouse_enabled ? " | mouse" : "");
        canvas_put_text(c, x, y, meta, def_fg, CELL_ATTR_DIM);
        x += (int)strlen(meta);
    }

    char fps_buf[32];
    snprintf(fps_buf, sizeof(fps_buf), " %3.0f fps ", actual_fps);
    int fps_len = (int)strlen(fps_buf);
    int right_x = c->width - fps_len;

    const char *hints = "m:modes  i:mouse  +/-:spd  up/dn:sz  r:var  h:hud  q:quit ";
    const char *hints_short = "m:modes  i:mouse  h:hud  q:quit ";
    int hints_len = (int)strlen(hints);
    int hints_x = right_x - hints_len - 1;
    if (hints_x <= x + 2) {
        hints = hints_short;
        hints_len = (int)strlen(hints);
        hints_x = right_x - hints_len - 1;
    }

    if (right_x > 0) {
        canvas_put_text(c, right_x, y, fps_buf, accent.fg, CELL_ATTR_BOLD);
    }
    if (hints_x > x + 2) {
        canvas_put_text(c, hints_x, y, hints, def_fg, CELL_ATTR_DIM);
        canvas_put_ascii(c, right_x - 1, y, '|', def_fg, CELL_ATTR_DIM);
    }
}

static ModeId pick_next_cycle_mode(ModeId current, uint32_t mask, int shuffle) {
    int eligible[MODE_COUNT];
    int count = 0;
    for (int i = 0; i < MODE_COUNT; i++) {
        if (mask & (1u << (unsigned int)i)) eligible[count++] = i;
    }
    if (count <= 1) return current;

    if (shuffle) {
        int pick = eligible[rand() % count];
        if (pick == (int)current) pick = eligible[(rand() % (count - 1) + 1) % count];
        return (ModeId)pick;
    }
    for (int i = 0; i < count; i++) {
        if (eligible[i] == (int)current) {
            return (ModeId)eligible[(i + 1) % count];
        }
    }
    return (ModeId)eligible[0];
}

int main(int argc, char **argv) {
    Config cfg = config_default();

    if (argc > 1) {
        char err[256];
        int parsed = config_parse(&cfg, argc, argv, err, sizeof(err));
        if (parsed < 0) return 0;
        if (parsed == 0) {
            fprintf(stderr, "%s\n\n", err);
            config_print_help(argv[0]);
            return 1;
        }
    }

    uint32_t seed = cfg.seed_explicit ? cfg.seed : (uint32_t)(time(NULL) ^ (uintptr_t)&cfg);
    srand((unsigned int)seed);

    term_install_signals();
    term_enter(cfg.mouse_enabled);

    if (cfg.use_osc) {
        RGB osc_ansi[16], osc_fg, osc_bg;
        if (term_query_osc_palette(osc_ansi, &osc_fg, &osc_bg)) {
            palette_set_term_colors(osc_ansi, osc_fg, osc_bg);
        }
    }

    TermSize ts = term_get_size();
    Canvas canvas;
    if (!canvas_init(&canvas, ts.width, ts.height, ts.cell_aspect, cfg.color_mode)) {
        term_restore();
        fprintf(stderr, "Failed to allocate framebuffer canvas.\n");
        return 1;
    }

    ModeInstance mode;
    if (!mode_init(&mode, cfg.mode, ts.width, ts.height, &cfg)) {
        canvas_free(&canvas);
        term_restore();
        fprintf(stderr, "Failed to initialize animation mode.\n");
        return 1;
    }

    ModeMenu menu;
    memset(&menu, 0, sizeof(menu));

    int paused = 0;
    double start_time = term_now_sec();
    double last_time = start_time;
    double fps_timer = 0.0;
    int fps_frames = 0;
    double actual_fps = (double)cfg.fps;
    double cycle_timer = 0.0;
    float dissolve_t = 1.0f;
    uint32_t dissolve_seed = 1;
    char toast[128] = {0};
    double toast_timer = 0.0;

    snprintf(toast, sizeof(toast), "%s", mode_get_info(cfg.mode)->desc);
    toast_timer = 2.4;

    while (!term_should_quit()) {
        if (term_handle_suspend()) {
            canvas_invalidate(&canvas);
            last_time = term_now_sec();
        }

        double frame_start = term_now_sec();
        double dt = frame_start - last_time;
        last_time = frame_start;
        if (dt < 0.0) dt = 0.0;
        if (dt > 0.1) dt = 0.1;

        if (cfg.duration > 0.0 && (frame_start - start_time) >= cfg.duration) {
            break;
        }

        if (term_consume_resize()) {
            ts = term_get_size();
            if (!canvas_resize(&canvas, ts.width, ts.height, ts.cell_aspect)) break;
            mode_resize(&mode, ts.width, ts.height, &cfg);
            if (menu.has_preview) {
                mode_resize(&menu.preview_inst, ts.width, ts.height, &cfg);
            }
        }

        KeyEvent ev;
        int should_exit = 0;
        while (term_poll_key(&ev)) {
            if (cfg.exit_on_key && ev.kind != KEY_MOUSE && ev.kind != KEY_NONE) {
                should_exit = 1;
                break;
            }

            if (menu.open) {
                if (ev.kind == KEY_MOUSE) {
                    if (!cfg.mouse_enabled) continue;
                    if (ev.mbtn == 64 && !ev.mrelease && menu.match_count > 0) {
                        menu.selected = (menu.selected - 1 + menu.match_count) % menu.match_count;
                        menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                    } else if (ev.mbtn == 65 && !ev.mrelease && menu.match_count > 0) {
                        menu.selected = (menu.selected + 1) % menu.match_count;
                        menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                    } else if (ev.mbtn == 0 && !ev.mrelease && !ev.mdrag) {
                        int in_x = (ev.mx >= menu.box_x0 && ev.mx < menu.box_x0 + menu.box_w);
                        int in_y = (ev.my >= menu.box_y0 && ev.my < menu.box_y0 + menu.box_h);
                        if (!in_x || !in_y) {
                            menu_cancel(&menu, &cfg);
                        } else if (ev.my >= menu.list_y0 && ev.my < menu.list_y0 + menu.visible_rows) {
                            int row_idx = menu.scroll + (ev.my - menu.list_y0);
                            if (row_idx >= 0 && row_idx < menu.match_count) {
                                menu.selected = row_idx;
                                menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                                menu_confirm(&menu, &mode, &cfg, ts.width, ts.height,
                                             toast, sizeof(toast), &toast_timer,
                                             &dissolve_t, &dissolve_seed);
                                cycle_timer = 0.0;
                            }
                        }
                    }
                    continue;
                }

                switch (ev.kind) {
                    case KEY_ESC:
                        menu_cancel(&menu, &cfg);
                        break;
                    case KEY_ENTER:
                        menu_confirm(&menu, &mode, &cfg, ts.width, ts.height,
                                     toast, sizeof(toast), &toast_timer,
                                     &dissolve_t, &dissolve_seed);
                        cycle_timer = 0.0;
                        break;
                    case KEY_UP:
                    case KEY_CTRL_P:
                    case KEY_CTRL_K:
                    case KEY_SHIFT_TAB:
                        if (menu.match_count > 0) {
                            menu.selected = (menu.selected - 1 + menu.match_count) % menu.match_count;
                            menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                        }
                        break;
                    case KEY_DOWN:
                    case KEY_CTRL_N:
                    case KEY_TAB:
                        if (menu.match_count > 0) {
                            menu.selected = (menu.selected + 1) % menu.match_count;
                            menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                        }
                        break;
                    case KEY_BACKSPACE:
                        if (menu.query_len > 0) {
                            menu.query[--menu.query_len] = '\0';
                            menu_refilter(&menu, 0);
                            menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                        }
                        break;
                    case KEY_CTRL_U:
                        menu.query[0] = '\0';
                        menu.query_len = 0;
                        menu_refilter(&menu, 0);
                        menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                        break;
                    case KEY_CTRL_W:
                        while (menu.query_len > 0 && menu.query[menu.query_len - 1] == ' ')
                            menu.query[--menu.query_len] = '\0';
                        while (menu.query_len > 0 && menu.query[menu.query_len - 1] != ' ')
                            menu.query[--menu.query_len] = '\0';
                        menu_refilter(&menu, 0);
                        menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                        break;
                    case KEY_CHAR:
                        if (menu.query_len < MENU_QUERY_MAX) {
                            menu.query[menu.query_len++] = ev.ch;
                            menu.query[menu.query_len] = '\0';
                            menu_refilter(&menu, 0);
                            menu_sync_preview(&menu, &cfg, ts.width, ts.height);
                        }
                        break;
                    default:
                        break;
                }
                continue;
            }

            if (ev.kind == KEY_MOUSE) {
                if (cfg.mouse_enabled && ev.mbtn <= 2) {
                    mode_on_mouse(&mode, ev.mx, ev.my, ev.mbtn, ev.mdrag, ev.mrelease, &cfg);
                }
                continue;
            }

            if (ev.kind == KEY_ESC) {
                should_exit = 1;
                break;
            }
            if (ev.kind == KEY_LEFT || ev.kind == KEY_RIGHT) {
                int delta = (ev.kind == KEY_RIGHT) ? 1 : (MODE_COUNT - 1);
                ModeId next = (ModeId)(((int)cfg.mode + delta) % MODE_COUNT);
                const ModeInfo *info = mode_get_info(next);
                cfg.mode = next;
                cfg.size = info->default_size;
                cfg.palette = info->default_palette;
                mode_free(&mode);
                if (!mode_init(&mode, next, ts.width, ts.height, &cfg)) {
                    fprintf(stderr, "Failed to initialize mode '%s'\n", info->name);
                    should_exit = 1;
                    break;
                }
                dissolve_t = 0.0f;
                dissolve_seed++;
                cycle_timer = 0.0;
                snprintf(toast, sizeof(toast), "%s", info->desc);
                toast_timer = 2.0;
                continue;
            }
            if (ev.kind == KEY_UP) {
                int max_sz = (cfg.mode == MODE_SNAKE) ? 800 : 200;
                cfg.size += (cfg.size >= 15) ? 3 : 1;
                if (cfg.size > max_sz) cfg.size = max_sz;
                snprintf(toast, sizeof(toast), "Size: %d", cfg.size);
                toast_timer = 1.0;
                continue;
            }
            if (ev.kind == KEY_DOWN) {
                cfg.size -= (cfg.size > 15) ? 3 : 1;
                if (cfg.size < 1) cfg.size = 1;
                snprintf(toast, sizeof(toast), "Size: %d", cfg.size);
                toast_timer = 1.0;
                continue;
            }
            if (ev.kind != KEY_CHAR) continue;

            switch (ev.ch) {
                case 'q': case 'Q':
                    should_exit = 1;
                    break;
                case 'm': case 'M':
                    menu_open(&menu, &cfg);
                    break;
                case 'i': case 'I':
                    cfg.mouse_enabled = !cfg.mouse_enabled;
                    term_set_mouse(cfg.mouse_enabled);
                    snprintf(toast, sizeof(toast), "Mouse: %s", cfg.mouse_enabled ? "on" : "off");
                    toast_timer = 1.4;
                    break;
                case ' ':
                    paused = !paused;
                    break;
                case 'c': case 'C':
                    mode_clear(&mode, &cfg);
                    canvas_invalidate(&canvas);
                    snprintf(toast, sizeof(toast), "Cleared");
                    toast_timer = 1.0;
                    break;
                case '+': case '=':
                    cfg.speed += (cfg.speed < 2.0) ? 0.2 : 0.5;
                    if (cfg.speed > MAX_SPEED) cfg.speed = MAX_SPEED;
                    snprintf(toast, sizeof(toast), "Speed: %.1fx", cfg.speed);
                    toast_timer = 1.0;
                    break;
                case '-': case '_':
                    cfg.speed -= (cfg.speed <= 2.0) ? 0.2 : 0.5;
                    if (cfg.speed < MIN_SPEED) cfg.speed = MIN_SPEED;
                    snprintf(toast, sizeof(toast), "Speed: %.1fx", cfg.speed);
                    toast_timer = 1.0;
                    break;
                case 'r': case 'R':
                    mode_randomize(&mode, &cfg);
                    snprintf(toast, sizeof(toast), "Variant / Randomized");
                    toast_timer = 1.0;
                    break;
                case 'h': case 'H': case '?':
                    cfg.show_hud = !cfg.show_hud;
                    break;
                default:
                    break;
            }
        }
        if (should_exit) break;

        if (cfg.cycle_sec > 0.0 && !paused && !menu.open) {
            cycle_timer += dt;
            if (cycle_timer >= cfg.cycle_sec) {
                cycle_timer = 0.0;
                ModeId next = pick_next_cycle_mode(cfg.mode, cfg.mode_mask, cfg.shuffle);
                if (next != cfg.mode) {
                    const ModeInfo *info = mode_get_info(next);
                    cfg.mode = next;
                    cfg.size = info->default_size;
                    cfg.palette = info->default_palette;
                    mode_free(&mode);
                    mode_init(&mode, next, ts.width, ts.height, &cfg);
                    dissolve_t = 0.0f;
                    dissolve_seed++;
                    snprintf(toast, sizeof(toast), "%s", info->desc);
                    toast_timer = 2.0;
                }
            }
        }

        if (toast_timer > 0.0) {
            toast_timer -= dt;
            if (toast_timer < 0.0) toast_timer = 0.0;
        }
        if (dissolve_t < 1.0f) {
            dissolve_t += (float)(dt / 0.32);
            if (dissolve_t > 1.0f) dissolve_t = 1.0f;
        }

        ModeInstance *draw_mode = (menu.has_preview) ? &menu.preview_inst : &mode;
        if (!paused) {
            mode_update(draw_mode, dt, &cfg);
        }

        mode_render(draw_mode, &canvas, ts.height, &cfg);
        if (dissolve_t < 1.0f) {
            canvas_apply_dissolve(&canvas, dissolve_t, dissolve_seed);
        }

        render_menu(&canvas, &menu, &cfg);

        render_hud(&canvas, &cfg, paused, actual_fps, toast,
                   toast_timer > 0.4 ? 1.0 : toast_timer / 0.4, cfg.show_hud);
        canvas_present(&canvas);

        fps_frames++;
        fps_timer += dt;
        if (fps_timer >= 0.4) {
            actual_fps = (double)fps_frames / fps_timer;
            fps_frames = 0;
            fps_timer = 0.0;
        }

        double target = 1.0 / (double)cfg.fps;
        double elapsed = term_now_sec() - frame_start;
        if (elapsed < target) {
            term_sleep_sec(target - elapsed);
        }
    }

    if (menu.has_preview) mode_free(&menu.preview_inst);
    mode_free(&mode);
    canvas_free(&canvas);
    term_restore();
    return 0;
}
