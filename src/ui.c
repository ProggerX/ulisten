#include "ui.h"

#include <ctype.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include "app.h"
#include "visualizer.h"
#include "wayland.h"

#define UI_FONT "monospace"
#define BTN_LEFT 0x110
#define BTN_RIGHT 0x111

typedef struct Rect {
    double x, y, w, h;
} Rect;

typedef enum {
    MODE_NORMAL,
    MODE_INSERT,
    MODE_VISUAL,
    MODE_COMMAND,
} UiMode;

typedef enum {
    MENU_CLOSED = 0,
    MENU_MAIN,
    MENU_SETTINGS,
    MENU_THEMES,
} MenuPage;

enum {
    MENU_ACT_NONE = 0,
    MENU_ACT_SEEK_BACK,
    MENU_ACT_SEEK_FWD,
    MENU_ACT_REPEAT,
    MENU_ACT_SINGLE,
    MENU_ACT_SETTINGS,
    MENU_ACT_BACK,
    MENU_ACT_LYRICS,
    MENU_ACT_COVER,
    MENU_ACT_VISUALIZER,
    MENU_ACT_STREAMER_MODE,
    MENU_ACT_THEMES,
    MENU_ACT_THEME_BACK,
    MENU_ACT_THEME_SELECT,
};

typedef struct MenuItem {
    const char *label;
    int action;
    int checkbox;
    int theme_index;
} MenuItem;

#define MENU_MAX_ITEMS 64

typedef struct MenuLayout {
    Rect panel;
    Rect items[MENU_MAX_ITEMS];
    int n;
    int pad;
    int row_h;
    int box;
} MenuLayout;

struct Ui {
    App *app;
    PangoContext *pctx;
    PangoFontDescription *font;
    PangoLayout *layout;
    int font_size;
    int line_h;
    int char_w;
    int bar_h;
    int editor_top;
    int margin;

    size_t first_line;
    double scroll_x;
    int ensure_cursor;

    double pointer_x;
    double pointer_y;
    int dragging;
    int pointer_down;

    Rect btn_prev;
    Rect btn_play;
    Rect btn_next;

    double pane_height;
    int resizing_pane;
    double resize_start_y;
    double resize_start_h;
    PangoFontDescription *lyrics_font;
    PangoLayout *lyrics_layout;
    int lyrics_pt;
    double lyrics_scroll;
    double lyrics_scroll_max;
    PangoLayout **lyric_lays;
    int *lyric_heights;
    size_t lyric_lay_count;
    double lyric_lay_w;
    int lyric_lay_pt;

    int menu_page; /* MenuPage */
    int menu_hover;
    double menu_x;
    double menu_y;
    ThemeInfo *themes;
    size_t theme_count;
    MenuItem *theme_items;
    int theme_items_n;

    int clipboard_stale;
    int vim_paste_pending;
    int vim_paste_before;
    int vim_paste_visual;

    UiMode mode;
    int visual_linewise;
    char pending_op; /* 'g', 'd', 'y' */
    int count;
    char cmd[256];
    size_t cmd_len;
    char *message;
    int message_error;
    int64_t message_until_ms;
    char *yank;
    size_t yank_len;
    int yank_linewise;
};

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void clear_message(App *app)
{
    if (!app || !app->ui)
        return;
    Ui *ui = app->ui;
    if (ui->message) {
        free(ui->message);
        ui->message = NULL;
        ui->message_error = 0;
        ui->message_until_ms = 0;
        app->dirty = 1;
    }
}

static void set_message(App *app, int error, const char *fmt, ...)
{
    Ui *ui = app->ui;
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    free(ui->message);
    ui->message = strdup(buf);
    if (!ui->message)
        abort();
    ui->message_error = error;
    /* Errors stay long enough to read; successes are informational only. */
    ui->message_until_ms = now_ms() + (error ? 6000 : 2000);
    app->dirty = 1;
}

void ui_tick(App *app)
{
    if (!app || !app->ui)
        return;
    Ui *ui = app->ui;
    if (ui->message && now_ms() >= ui->message_until_ms) {
        free(ui->message);
        ui->message = NULL;
        ui->message_error = 0;
        ui->message_until_ms = 0;
        app->dirty = 1;
    }
}

static int rect_contains(const Rect *r, double x, double y)
{
    return x >= r->x && x <= r->x + r->w && y >= r->y && y <= r->y + r->h;
}

static const MenuItem menu_main_items[] = {
    {"seek -5s", MENU_ACT_SEEK_BACK, 0, 0},
    {"seek +5s", MENU_ACT_SEEK_FWD, 0, 0},
    {"repeat", MENU_ACT_REPEAT, 1, 0},
    {"single", MENU_ACT_SINGLE, 1, 0},
    {"settings >", MENU_ACT_SETTINGS, 0, 0},
};

static const MenuItem menu_settings_items[] = {
    {"< back", MENU_ACT_BACK, 0, 0},
    {"lyrics", MENU_ACT_LYRICS, 1, 0},
    {"cover", MENU_ACT_COVER, 1, 0},
    {"visualizer", MENU_ACT_VISUALIZER, 1, 0},
    {"streamer mode", MENU_ACT_STREAMER_MODE, 1, 0},
    {"theme >", MENU_ACT_THEMES, 0, 0},
};

static int menu_is_open(const Ui *ui)
{
    return ui && ui->menu_page != MENU_CLOSED;
}

static void menu_close(Ui *ui)
{
    if (!ui)
        return;
    ui->menu_page = MENU_CLOSED;
    ui->menu_hover = -1;
}

static void ui_refresh_themes(Ui *ui)
{
    if (!ui)
        return;
    app_free_themes(ui->themes, ui->theme_count);
    ui->themes = NULL;
    ui->theme_count = 0;
    free(ui->theme_items);
    ui->theme_items = NULL;
    ui->theme_items_n = 0;
    if (!ui->app)
        return;
    app_list_themes(ui->app, &ui->themes, &ui->theme_count);
    size_t max = ui->theme_count;
    if (max > MENU_MAX_ITEMS - 1)
        max = MENU_MAX_ITEMS - 1;
    ui->theme_items = calloc(max + 1, sizeof(MenuItem));
    if (!ui->theme_items)
        abort();
    ui->theme_items[0] = (MenuItem){ "< back", MENU_ACT_THEME_BACK, 0, 0 };
    for (size_t i = 0; i < max; i++) {
        ui->theme_items[i + 1] = (MenuItem){
            ui->themes[i].name, MENU_ACT_THEME_SELECT, 1, (int)i
        };
    }
    ui->theme_items_n = (int)(max + 1);
}

static const MenuItem *menu_items(Ui *ui, int *n)
{
    if (ui->menu_page == MENU_THEMES) {
        *n = ui->theme_items_n;
        return ui->theme_items ? ui->theme_items : menu_settings_items;
    }
    if (ui->menu_page == MENU_SETTINGS) {
        *n = (int)(sizeof(menu_settings_items) / sizeof(menu_settings_items[0]));
        return menu_settings_items;
    }
    *n = (int)(sizeof(menu_main_items) / sizeof(menu_main_items[0]));
    return menu_main_items;
}

static void menu_layout(App *app, MenuLayout *ml)
{
    Ui *ui = app->ui;
    int n = 0;
    const MenuItem *items = menu_items(ui, &n);
    int win_w = app->window ? wl_window_width(app->window) : 0;
    int win_h = app->window ? wl_window_height(app->window) : 0;
    int pad = 4;
    int row_h = ui->line_h + 4;
    int box = 10;
    int gap = 8;
    int need_box = 0;
    size_t max_len = 0;
    for (int i = 0; i < n; i++) {
        if (items[i].checkbox)
            need_box = 1;
        size_t l = strlen(items[i].label);
        if (l > max_len)
            max_len = l;
    }
    int w = pad * 2 + (int)max_len * ui->char_w +
            (need_box ? gap + box : 0);
    if (w < 80)
        w = 80;
    int h = pad * 2 + n * row_h;
    int x = (int)llround(ui->menu_x);
    int y = (int)llround(ui->menu_y);
    int margin = ui->margin;
    if (x + w > win_w - margin)
        x = win_w - margin - w;
    if (y + h > win_h - margin)
        y = win_h - margin - h;
    if (x < margin)
        x = margin;
    if (y < margin)
        y = margin;
    ml->panel = (Rect){ (double)x, (double)y, (double)w, (double)h };
    ml->n = n;
    ml->pad = pad;
    ml->row_h = row_h;
    ml->box = box;
    for (int i = 0; i < n; i++) {
        ml->items[i] = (Rect){ (double)x + 1, (double)(y + pad + i * row_h),
                               (double)w - 2, (double)row_h };
    }
}

static int menu_item_at(const MenuLayout *ml, double x, double y)
{
    for (int i = 0; i < ml->n; i++) {
        if (rect_contains(&ml->items[i], x, y))
            return i;
    }
    return -1;
}

static void menu_activate(App *app, const MenuItem *item)
{
    Ui *ui = app->ui;
    int action = item ? item->action : MENU_ACT_NONE;
    switch (action) {
    case MENU_ACT_SEEK_BACK:
        menu_close(ui);
        app_seek_relative(app, -5.0);
        break;
    case MENU_ACT_SEEK_FWD:
        menu_close(ui);
        app_seek_relative(app, 5.0);
        break;
    case MENU_ACT_REPEAT:
        app_toggle_repeat(app);
        break;
    case MENU_ACT_SINGLE:
        app_toggle_single(app);
        break;
    case MENU_ACT_SETTINGS: {
        MenuLayout ml;
        menu_layout(app, &ml);
        ui->menu_x = ml.panel.x;
        ui->menu_y = ml.panel.y;
        ui->menu_page = MENU_SETTINGS;
        ui->menu_hover = -1;
        break;
    }
    case MENU_ACT_BACK: {
        MenuLayout ml;
        menu_layout(app, &ml);
        ui->menu_x = ml.panel.x;
        ui->menu_y = ml.panel.y;
        ui->menu_page = MENU_MAIN;
        ui->menu_hover = -1;
        break;
    }
    case MENU_ACT_LYRICS:
        if (app_set_lyrics_enabled(app, !app->lyrics_enabled) != 0)
            set_message(app, 1, "E: cannot write config");
        break;
    case MENU_ACT_COVER:
        if (app_set_cover_enabled(app, !app->cover_enabled) != 0)
            set_message(app, 1, "E: cannot write config");
        break;
    case MENU_ACT_VISUALIZER:
        if (app_set_visualizer_enabled(app, !app->visualizer_enabled) != 0)
            set_message(app, 1, "E: cannot write config");
        break;
    case MENU_ACT_STREAMER_MODE:
        if (app_set_streamer_mode(app, !app->streamer_mode) != 0)
            set_message(app, 1, "E: cannot write config");
        break;
    case MENU_ACT_THEMES: {
        MenuLayout ml;
        menu_layout(app, &ml);
        ui->menu_x = ml.panel.x;
        ui->menu_y = ml.panel.y;
        ui_refresh_themes(ui);
        ui->menu_page = MENU_THEMES;
        ui->menu_hover = -1;
        break;
    }
    case MENU_ACT_THEME_BACK: {
        MenuLayout ml;
        menu_layout(app, &ml);
        ui->menu_x = ml.panel.x;
        ui->menu_y = ml.panel.y;
        ui->menu_page = MENU_SETTINGS;
        ui->menu_hover = -1;
        break;
    }
    case MENU_ACT_THEME_SELECT: {
        int idx = item ? item->theme_index : -1;
        if (idx >= 0 && (size_t)idx < ui->theme_count) {
            const char *name = ui->themes[idx].name;
            int rc = app_select_theme(app, name);
            if (rc == 0) {
                const char *active = app_active_theme_name(app);
                set_message(app, 0, "theme: %s", active ? active : name);
            } else if (rc == -1) {
                set_message(app, 1, "E: unknown theme: %s", name);
            } else {
                set_message(app, 1, "E: cannot load theme: %s", name);
            }
            ui_refresh_themes(ui);
        }
        break;
    }
    default:
        break;
    }
    app->dirty = 1;
}

static void set_color(cairo_t *cr, uint32_t rgb)
{
    cairo_set_source_rgb(cr, ((rgb >> 16) & 0xFF) / 255.0,
                         ((rgb >> 8) & 0xFF) / 255.0, (rgb & 0xFF) / 255.0);
}

static void set_color_alpha(cairo_t *cr, uint32_t rgb, double alpha)
{
    cairo_set_source_rgba(cr, ((rgb >> 16) & 0xFF) / 255.0,
                          ((rgb >> 8) & 0xFF) / 255.0,
                          (rgb & 0xFF) / 255.0, alpha);
}

static size_t char_len_at(const TextBuffer *tb, size_t pos)
{
    if (!tb->data || pos >= tb->len)
        return 0;
    return tb_next_char(tb->data, tb->len, pos) - pos;
}

/* Visual mode selection includes the character under the cursor; linewise
 * visual (V) always selects complete lines from the anchor line to cursor line. */
static void visual_range(const App *app, size_t *start, size_t *end)
{
    const Ui *ui = app->ui;
    const TextBuffer *tb = &app->text;
    if (ui->mode == MODE_VISUAL && ui->visual_linewise) {
        size_t la = tb_line_of_offset(tb, tb->anchor);
        size_t lc = tb_line_of_offset(tb, tb->cursor);
        if (la > lc) {
            size_t tmp = la;
            la = lc;
            lc = tmp;
        }
        *start = tb_line_start_at(tb, la);
        size_t nlines = tb_line_count(tb);
        if (lc + 1 < nlines)
            *end = tb_line_start_at(tb, lc + 1);
        else
            *end = tb->len;
        if (*end > tb->len)
            *end = tb->len;
        if (*end < *start)
            *end = *start;
        return;
    }
    size_t a = tb->anchor;
    size_t c = tb->cursor;
    if (c >= a) {
        *start = a;
        *end = c + char_len_at(tb, c);
    } else {
        *start = c;
        *end = a + char_len_at(tb, a);
    }
    if (*end > tb->len)
        *end = tb->len;
}

static int active_selection(const App *app, size_t *start, size_t *end)
{
    const Ui *ui = app->ui;
    const TextBuffer *tb = &app->text;
    if (ui->mode == MODE_VISUAL) {
        visual_range(app, start, end);
        return *end > *start;
    }
    if (tb_has_selection(tb)) {
        tb_selection_range(tb, start, end);
        return *end > *start;
    }
    return 0;
}

static void set_yank(App *app, const char *data, size_t len, int linewise);

static int copy_or_cut_selection(App *app, int cut)
{
    Ui *ui = app->ui;
    TextBuffer *tb = &app->text;
    size_t s = 0, e = 0;
    if (!active_selection(app, &s, &e))
        return 0;
    const char *base = tb->data ? tb->data : "";
    int linewise;
    if (ui->mode == MODE_VISUAL)
        linewise = ui->visual_linewise;
    else
        linewise = e > s && base[e - 1] == '\n' &&
                   s == tb_line_start(tb, s);
    set_yank(app, base + s, e - s, linewise);
    if (cut) {
        tb->anchor = s;
        tb->cursor = e;
        tb_delete(tb);
        if (ui->mode == MODE_VISUAL) {
            ui->mode = MODE_NORMAL;
            ui->visual_linewise = 0;
            tb->anchor = tb->cursor;
            ui->pending_op = 0;
            ui->count = 0;
        }
        app_text_changed(app);
    }
    return 1;
}

static void layout_set_line(Ui *ui, const char *text, size_t len)
{
    pango_layout_set_width(ui->layout, -1);
    pango_layout_set_ellipsize(ui->layout, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_text(ui->layout, text ? text : "", (int)len);
}

static int menu_item_checked(const App *app, const Ui *ui,
                             const MenuItem *item)
{
    switch (item->action) {
    case MENU_ACT_REPEAT: return app->repeat;
    case MENU_ACT_SINGLE: return app->single;
    case MENU_ACT_LYRICS: return app->lyrics_enabled;
    case MENU_ACT_COVER: return app->cover_enabled;
    case MENU_ACT_VISUALIZER: return app->visualizer_enabled;
    case MENU_ACT_STREAMER_MODE: return app->streamer_mode;
    case MENU_ACT_THEME_SELECT:
        return item->theme_index >= 0 &&
               (size_t)item->theme_index < ui->theme_count &&
               ui->themes[item->theme_index].active;
    default: return 0;
    }
}

static void draw_menu(App *app, cairo_t *cr)
{
    Ui *ui = app->ui;
    if (!menu_is_open(ui))
        return;
    Theme *t = &app->theme;
    MenuLayout ml;
    menu_layout(app, &ml);
    int n = 0;
    const MenuItem *items = menu_items(ui, &n);

    set_color(cr, t->base[2]);
    cairo_rectangle(cr, ml.panel.x, ml.panel.y, ml.panel.w, ml.panel.h);
    cairo_fill(cr);
    set_color(cr, t->base[1]);
    cairo_rectangle(cr, ml.panel.x + 1, ml.panel.y + 1,
                    ml.panel.w - 2, ml.panel.h - 2);
    cairo_fill(cr);

    for (int i = 0; i < n; i++) {
        Rect *r = &ml.items[i];
        int hover = i == ui->menu_hover;
        if (hover) {
            set_color(cr, t->base[2]);
            cairo_rectangle(cr, r->x, r->y, r->w, r->h);
            cairo_fill(cr);
        }
        layout_set_line(ui, items[i].label, strlen(items[i].label));
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(ui->layout, &tw, &th);
        set_color(cr, hover ? t->base[13] : t->base[5]);
        cairo_move_to(cr, r->x + ml.pad, r->y + (r->h - th) / 2.0);
        pango_cairo_show_layout(cr, ui->layout);
        if (items[i].checkbox) {
            int bx = (int)(r->x + r->w - ml.pad - ml.box);
            int by = (int)(r->y + (r->h - ml.box) / 2.0);
            set_color(cr, t->base[3]);
            cairo_rectangle(cr, bx, by, ml.box, ml.box);
            cairo_fill(cr);
            set_color(cr, t->base[1]);
            cairo_rectangle(cr, bx + 1, by + 1, ml.box - 2, ml.box - 2);
            cairo_fill(cr);
            if (menu_item_checked(app, ui, &items[i])) {
                set_color(cr, t->base[13]);
                cairo_rectangle(cr, bx + 2, by + 2, ml.box - 4, ml.box - 4);
                cairo_fill(cr);
            }
        }
    }
}

static void line_bounds(App *app, size_t line, const char **text, size_t *len,
                        size_t *ls_out)
{
    TextBuffer *tb = &app->text;
    size_t ls = tb_line_start_at(tb, line);
    size_t le = tb_line_end(tb, ls);
    const char *base = tb->data ? tb->data : "";
    *text = base + ls;
    *len = le >= ls ? le - ls : 0;
    if (ls_out)
        *ls_out = ls;
}

static int pane_visible(const App *app)
{
    return app && (app->lyrics_enabled || app->cover_enabled);
}

static double pane_height_clamped(Ui *ui, int height)
{
    if (!pane_visible(ui->app))
        return 0.0;
    double max_h = (double)height - ui->editor_top - 3.0 * ui->line_h;
    if (max_h < 40.0)
        max_h = 40.0;
    double min_h = 80.0;
    if (min_h > max_h)
        min_h = max_h;
    double h = ui->pane_height;
    if (h < min_h)
        h = min_h;
    if (h > max_h)
        h = max_h;
    return h;
}

static double divider_y_pos(App *app)
{
    int height = wl_window_height(app->window);
    double ph = pane_height_clamped(app->ui, height);
    return (double)height - ph;
}

static int editor_visible_lines(App *app)
{
    Ui *ui = app->ui;
    int div = (int)llround(divider_y_pos(app));
    int v = (div - ui->editor_top - ui->margin) / (ui->line_h > 0 ? ui->line_h : 1);
    if (v < 1)
        v = 1;
    return v;
}

static void ensure_cursor_visible(Ui *ui, int width, int height)
{
    App *app = ui->app;
    TextBuffer *tb = &app->text;
    size_t nlines = tb_line_count(tb);
    size_t line = tb_line_of_offset(tb, tb->cursor);
    double ph = pane_height_clamped(ui, height);
    int div = height - (int)llround(ph);
    int visible = (div - ui->editor_top - ui->margin) /
                  (ui->line_h > 0 ? ui->line_h : 1);
    if (visible < 1)
        visible = 1;
    if (line < ui->first_line)
        ui->first_line = line;
    if (line >= ui->first_line + (size_t)visible)
        ui->first_line = line - (size_t)visible + 1;
    if (ui->first_line >= nlines)
        ui->first_line = nlines > 0 ? nlines - 1 : 0;

    const char *text;
    size_t len, ls;
    line_bounds(app, line, &text, &len, &ls);
    layout_set_line(ui, text, len);
    size_t off = tb->cursor;
    if (off < ls)
        off = ls;
    if (off > ls + len)
        off = ls + len;
    PangoRectangle pos;
    pango_layout_index_to_pos(ui->layout, (int)(off - ls), &pos);
    double cx = pos.x / (double)PANGO_SCALE;
    double avail = width - 2 * ui->margin;
    if (avail < 1)
        avail = 1;
    if (cx - ui->scroll_x > avail - 12)
        ui->scroll_x = cx - avail + 12;
    if (cx - ui->scroll_x < 0)
        ui->scroll_x = cx;
    if (ui->scroll_x < 0)
        ui->scroll_x = 0;
}

static void format_time(char *buf, size_t cap, double sec)
{
    if (!(sec >= 0)) {
        snprintf(buf, cap, "--:--");
        return;
    }
    long s = (long)sec;
    if (s >= 3600)
        snprintf(buf, cap, "%ld:%02ld:%02ld", s / 3600, (s % 3600) / 60, s % 60);
    else
        snprintf(buf, cap, "%ld:%02ld", s / 60, s % 60);
}

static const char *mode_name(const Ui *ui)
{
    switch (ui->mode) {
    case MODE_INSERT: return "INSERT";
    case MODE_VISUAL: return ui->visual_linewise ? "VLINE" : "VISUAL";
    case MODE_COMMAND: return "COMMAND";
    default: return "NORMAL";
    }
}

static void draw_button(cairo_t *cr, Ui *ui, const char *label,
                        const char *reserve_label, double *x, Rect *rect)
{
    Theme *t = &ui->app->theme;
    layout_set_line(ui, label, strlen(label));
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(ui->layout, &tw, &th);
    double w = tw + 8;
    if (reserve_label) {
        layout_set_line(ui, reserve_label, strlen(reserve_label));
        int rw = 0, rh = 0;
        pango_layout_get_pixel_size(ui->layout, &rw, &rh);
        if (rw + 8 > w)
            w = rw + 8;
        layout_set_line(ui, label, strlen(label));
        pango_layout_get_pixel_size(ui->layout, &tw, &th);
    }
    rect->x = *x;
    rect->y = 0;
    rect->w = w;
    rect->h = ui->bar_h;
    set_color(cr, t->base[13]);
    cairo_move_to(cr, *x + 4, (ui->bar_h - th) / 2.0);
    pango_cairo_show_layout(cr, ui->layout);
    *x += w;
}

static void build_status(App *app, char **out)
{
    *out = NULL;
    PlayerState ps = player_state(app->player);
    int count = app->playlist ? (int)app->playlist->count : 0;
    if (ps != PLAYER_STOPPED && app->playlist && app->current_index >= 0 &&
        app->current_index < count) {
        M3uEntry *e = &app->playlist->entries[app->current_index];
        char posbuf[32], durbuf[32];
        format_time(posbuf, sizeof(posbuf), player_position(app->player));
        double dur = e->duration > 0 ? e->duration : player_duration(app->player);
        format_time(durbuf, sizeof(durbuf), dur);
        if (asprintf(out, "%s  %s / %s", e->title ? e->title : e->url, posbuf,
                     durbuf) < 0)
            *out = NULL;
    } else if (count > 0) {
        if (asprintf(out, "%d track%s - Space play - < > track - f/b seek - Ctrl+Enter line",
                     count, count == 1 ? "" : "s") < 0)
            *out = NULL;
    } else {
        *out = strdup("i insert - : commands - drop .m3u / Ctrl+V paste");
    }
}

static void draw_lyrics_pane(App *app, Ui *ui, cairo_t *cr,
                             double x, double y, double w, double h,
                             double pane_h)
{
    Theme *t = &app->theme;
    int pt = (int)llround(pane_h / 16.0);
    if (pt < 8)
        pt = 8;
    if (pt > 26)
        pt = 26;
    if (pt != ui->lyrics_pt) {
        pango_font_description_set_size(ui->lyrics_font, pt * PANGO_SCALE);
        pango_layout_set_font_description(ui->lyrics_layout, ui->lyrics_font);
        ui->lyrics_pt = pt;
    }

    if (app->lyrics_loading || app->lyrics.count == 0) {
        ui->lyrics_scroll = 0;
        ui->lyrics_scroll_max = 0;
        const char *msg = app->lyrics_loading ? "loading lyrics..."
                                              : "no lyrics";
        pango_layout_set_width(ui->lyrics_layout, -1);
        pango_layout_set_wrap(ui->lyrics_layout, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_text(ui->lyrics_layout, msg, -1);
        int tw = 0, th = 0;
        pango_layout_get_pixel_size(ui->lyrics_layout, &tw, &th);
        set_color(cr, t->base[3]);
        cairo_move_to(cr, x, y + (h - th) / 2.0);
        pango_cairo_show_layout(cr, ui->lyrics_layout);
        return;
    }

    size_t n = app->lyrics.count;
    if (!ui->lyric_lays || ui->lyric_lay_count != n ||
        ui->lyric_lay_w != w || ui->lyric_lay_pt != pt) {
        for (size_t i = 0; i < ui->lyric_lay_count; i++) {
            if (ui->lyric_lays[i])
                g_object_unref(ui->lyric_lays[i]);
        }
        free(ui->lyric_lays);
        free(ui->lyric_heights);
        ui->lyric_lays = calloc(n, sizeof(*ui->lyric_lays));
        ui->lyric_heights = calloc(n, sizeof(*ui->lyric_heights));
        if (!ui->lyric_lays || !ui->lyric_heights)
            abort();
        for (size_t i = 0; i < n; i++) {
            PangoLayout *ly = pango_layout_new(ui->pctx);
            pango_layout_set_font_description(ly, ui->lyrics_font);
            pango_layout_set_width(ly, (int)(w * PANGO_SCALE));
            pango_layout_set_wrap(ly, PANGO_WRAP_WORD_CHAR);
            pango_layout_set_text(ly, app->lyrics.lines[i].text, -1);
            int tw = 0, th = 0;
            pango_layout_get_pixel_size(ly, &tw, &th);
            ui->lyric_lays[i] = ly;
            ui->lyric_heights[i] = th > 0 ? th : 1;
        }
        ui->lyric_lay_count = n;
        ui->lyric_lay_w = w;
        ui->lyric_lay_pt = pt;
    }
    PangoLayout **lays = ui->lyric_lays;
    int *heights = ui->lyric_heights;

    int current = -1;
    if (app->lyrics.synced && app->player) {
        int64_t pos_ms =
            (int64_t)llround(player_position(app->player) * 1000.0);
        for (size_t i = 0; i < n; i++) {
            if (app->lyrics.lines[i].time_ms <= pos_ms)
                current = (int)i;
            else
                break;
        }
    }

    size_t start = 0, end = 0;
    int total_h = 0;
    if (app->lyrics.synced) {
        ui->lyrics_scroll = 0;
        ui->lyrics_scroll_max = 0;
        if (current >= 0) {
            start = end = (size_t)current;
            total_h = heights[start];
            for (;;) {
                int added = 0;
                if (start > 0 && total_h + heights[start - 1] <= (int)h) {
                    start--;
                    total_h += heights[start];
                    added = 1;
                }
                if (end + 1 < n && total_h + heights[end + 1] <= (int)h) {
                    total_h += heights[end + 1];
                    end++;
                    added = 1;
                }
                if (!added)
                    break;
            }
            end++;
        } else {
            while (end < n && total_h + heights[end] <= (int)h) {
                total_h += heights[end];
                end++;
            }
            if (end == 0 && n > 0) {
                end = 1;
                total_h = heights[0];
            }
        }
    } else {
        for (size_t i = 0; i < n; i++)
            total_h += heights[i];
        ui->lyrics_scroll_max =
            total_h > (int)h ? (double)(total_h - (int)h) : 0.0;
        if (ui->lyrics_scroll < 0)
            ui->lyrics_scroll = 0;
        if (ui->lyrics_scroll > ui->lyrics_scroll_max)
            ui->lyrics_scroll = ui->lyrics_scroll_max;
        start = 0;
        end = n;
    }

    cairo_save(cr);
    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);
    if (app->lyrics.synced) {
        double ycur = y + (total_h < (int)h ? (h - total_h) / 2.0 : 0.0);
        for (size_t i = start; i < end; i++) {
            int active = (int)i == current;
            set_color(cr, active ? t->base[11] : t->base[5]);
            cairo_move_to(cr, x, ycur);
            pango_cairo_show_layout(cr, lays[i]);
            ycur += heights[i];
        }
    } else {
        double ycur;
        if (total_h <= (int)h)
            ycur = y + (h - total_h) / 2.0;
        else
            ycur = y - ui->lyrics_scroll;
        for (size_t i = 0; i < n; i++) {
            if (ycur + heights[i] >= y && ycur <= y + h) {
                set_color(cr, t->base[5]);
                cairo_move_to(cr, x, ycur);
                pango_cairo_show_layout(cr, lays[i]);
            }
            ycur += heights[i];
        }
    }
    cairo_restore(cr);
}

static void clear_lyric_cache(Ui *ui)
{
    if (!ui)
        return;
    for (size_t i = 0; i < ui->lyric_lay_count; i++) {
        if (ui->lyric_lays[i])
            g_object_unref(ui->lyric_lays[i]);
    }
    free(ui->lyric_lays);
    free(ui->lyric_heights);
    ui->lyric_lays = NULL;
    ui->lyric_heights = NULL;
    ui->lyric_lay_count = 0;
    ui->lyric_lay_w = 0;
    ui->lyric_lay_pt = 0;
}

static void apply_font_metrics(Ui *ui)
{
    pango_font_description_set_size(ui->font, ui->font_size * PANGO_SCALE);
    pango_layout_set_font_description(ui->layout, ui->font);
    PangoFontMetrics *metrics =
        pango_context_get_metrics(ui->pctx, ui->font, NULL);
    int lh = PANGO_PIXELS(pango_font_metrics_get_height(metrics));
    int cw = PANGO_PIXELS(pango_font_metrics_get_approximate_digit_width(metrics));
    pango_font_metrics_unref(metrics);
    ui->line_h = lh > 0 ? lh : 16;
    ui->char_w = cw > 0 ? cw : 8;
    ui->bar_h = ui->line_h + 4;
    ui->editor_top = ui->bar_h + 3;
}

void ui_free(Ui *ui)
{
    if (!ui)
        return;
    clear_lyric_cache(ui);
    app_free_themes(ui->themes, ui->theme_count);
    free(ui->theme_items);
    free(ui->message);
    free(ui->yank);
    if (ui->lyrics_layout)
        g_object_unref(ui->lyrics_layout);
    if (ui->lyrics_font)
        pango_font_description_free(ui->lyrics_font);
    if (ui->layout)
        g_object_unref(ui->layout);
    if (ui->font)
        pango_font_description_free(ui->font);
    if (ui->pctx)
        g_object_unref(ui->pctx);
    free(ui);
}

Ui *ui_new(App *app)
{
    Ui *ui = calloc(1, sizeof(*ui));
    if (!ui)
        abort();
    ui->app = app;
    ui->mode = MODE_NORMAL;
    ui->pctx = pango_font_map_create_context(pango_cairo_font_map_get_default());
    if (!ui->pctx) {
        free(ui);
        return NULL;
    }
    ui->font = pango_font_description_from_string(UI_FONT);
    ui->layout = pango_layout_new(ui->pctx);
    ui->font_size = UI_FONT_SIZE_DEFAULT;
    if (app && app->font_size >= UI_FONT_SIZE_MIN &&
        app->font_size <= UI_FONT_SIZE_MAX)
        ui->font_size = app->font_size;
    apply_font_metrics(ui);
    ui->margin = 4;
    ui->pane_height = 180.0;
    ui->lyrics_font = pango_font_description_from_string(UI_FONT);
    ui->lyrics_layout = pango_layout_new(ui->pctx);
    pango_layout_set_font_description(ui->lyrics_layout, ui->lyrics_font);
    ui->lyrics_pt = 0;
    ui->ensure_cursor = 1;
    ui->clipboard_stale = 1;
    return ui;
}

void ui_set_font_size(App *app, int pt)
{
    if (!app || !app->ui)
        return;
    Ui *ui = app->ui;
    if (pt < UI_FONT_SIZE_MIN)
        pt = UI_FONT_SIZE_MIN;
    if (pt > UI_FONT_SIZE_MAX)
        pt = UI_FONT_SIZE_MAX;
    if (ui->font_size == pt)
        return;
    ui->font_size = pt;
    apply_font_metrics(ui);
    clear_lyric_cache(ui);
    ui->ensure_cursor = 1;
    app->dirty = 1;
}

void ui_ensure_cursor(App *app)
{
    if (app && app->ui) {
        app->ui->ensure_cursor = 1;
        app->dirty = 1;
    }
}

void ui_reset_lyrics_scroll(App *app)
{
    if (!app || !app->ui)
        return;
    Ui *ui = app->ui;
    ui->lyrics_scroll = 0;
    clear_lyric_cache(ui);
    app->dirty = 1;
}

static void draw_visualizer(App *app, cairo_t *cr, int width, double bottom_y)
{
    Ui *ui = app->ui;
    if (!app->visualizer_enabled || !app->visualizer || !ui)
        return;
    int n = 0;
    const float *bars = visualizer_bars(app->visualizer, &n);
    if (!bars || n <= 0)
        return;
    int any = 0;
    for (int i = 0; i < n; i++) {
        if (bars[i] > 0.005f) {
            any = 1;
            break;
        }
    }
    if (!any)
        return;
    double avail = bottom_y - (double)ui->editor_top;
    if (avail < 16.0)
        return;
    double max_h = avail * 0.30;
    if (max_h > 90.0)
        max_h = 90.0;
    if (max_h < 16.0)
        max_h = 16.0;
    set_color_alpha(cr, app->theme.base[13], 0.30);
    for (int i = 0; i < n; i++) {
        if (bars[i] <= 0.005f)
            continue;
        int x0 = (int)((double)i * width / n);
        int x1 = (int)((double)(i + 1) * width / n);
        int gap = (x1 - x0) >= 5 ? 2 : 0;
        int bw = x1 - x0 - gap;
        if (bw < 1)
            bw = 1;
        double bh = bars[i] * max_h;
        if (bh < 1.0)
            bh = 1.0;
        cairo_rectangle(cr, x0, bottom_y - bh, bw, bh);
        cairo_fill(cr);
    }
}

void ui_reset_view(App *app)
{
    if (!app || !app->ui)
        return;
    Ui *ui = app->ui;
    ui->first_line = 0;
    ui->scroll_x = 0;
    ui->ensure_cursor = 1;
    ui->mode = MODE_NORMAL;
    ui->pending_op = 0;
    ui->count = 0;
    ui->cmd_len = 0;
    ui->cmd[0] = '\0';
    ui->dragging = 0;
    ui->pointer_down = 0;
    ui->resizing_pane = 0;
    ui->visual_linewise = 0;
    menu_close(ui);
    clear_message(app);
    app->dirty = 1;
}

void ui_draw(App *app)
{
    Ui *ui = app->ui;
    if (!ui || !app->window)
        return;
    int width = 0, height = 0;
    cairo_t *cr = wl_window_begin_frame(app->window, &width, &height);
    if (!cr)
        return;
    Theme *t = &app->theme;
    TextBuffer *tb = &app->text;

    set_color(cr, t->base[0]);
    cairo_rectangle(cr, 0, 0, width, height);
    cairo_fill(cr);

    if (ui->ensure_cursor) {
        ensure_cursor_visible(ui, width, height);
        ui->ensure_cursor = 0;
    }
    size_t nlines = tb_line_count(tb);
    if (ui->first_line >= nlines)
        ui->first_line = nlines > 0 ? nlines - 1 : 0;

    /* Top bar: flat rectangle with flat text buttons. */
    set_color(cr, t->base[1]);
    cairo_rectangle(cr, 0, 0, width, ui->bar_h);
    cairo_fill(cr);
    set_color(cr, t->base[2]);
    cairo_rectangle(cr, 0, ui->bar_h - 1, width, 1);
    cairo_fill(cr);

    PlayerState ps = player_state(app->player);
    const char *play_label = ps == PLAYER_PLAYING ? "pause" : "play";
    double bx = ui->margin;
    draw_button(cr, ui, "prev", NULL, &bx, &ui->btn_prev);
    draw_button(cr, ui, play_label, "pause", &bx, &ui->btn_play);
    draw_button(cr, ui, "next", NULL, &bx, &ui->btn_next);

    /* Right-aligned repeat/single flags + mode indicator. */
    const char *mname = mode_name(ui);
    layout_set_line(ui, mname, strlen(mname));
    int mw = 0, mh = 0;
    pango_layout_get_pixel_size(ui->layout, &mw, &mh);
    int rw = 0, rh = 0, sgw = 0, sgh = 0;
    if (app->repeat) {
        layout_set_line(ui, "REPEAT", 6);
        pango_layout_get_pixel_size(ui->layout, &rw, &rh);
    }
    if (app->single) {
        layout_set_line(ui, "SINGLE", 6);
        pango_layout_get_pixel_size(ui->layout, &sgw, &sgh);
    }
    double total_w = mw + (app->repeat ? rw + 6 : 0) +
                     (app->single ? sgw + 6 : 0);
    double mode_x = width - ui->margin - total_w;
    double ix = mode_x;
    if (app->repeat) {
        layout_set_line(ui, "REPEAT", 6);
        set_color(cr, t->base[13]);
        cairo_move_to(cr, ix, (ui->bar_h - rh) / 2.0);
        pango_cairo_show_layout(cr, ui->layout);
        ix += rw + 6;
    }
    if (app->single) {
        layout_set_line(ui, "SINGLE", 6);
        set_color(cr, t->base[11]);
        cairo_move_to(cr, ix, (ui->bar_h - sgh) / 2.0);
        pango_cairo_show_layout(cr, ui->layout);
        ix += sgw + 6;
    }
    layout_set_line(ui, mname, strlen(mname));
    set_color(cr, t->base[3]);
    cairo_move_to(cr, ix, (ui->bar_h - mh) / 2.0);
    pango_cairo_show_layout(cr, ui->layout);

    /* Status / command / message area. */
    char *shown = NULL;
    uint32_t text_color = t->base[5];
    int is_command = 0;
    if (ui->mode == MODE_COMMAND) {
        if (asprintf(&shown, ":%s", ui->cmd) < 0)
            shown = NULL;
        text_color = t->base[5];
        is_command = 1;
    } else if (ui->message) {
        shown = strdup(ui->message);
        text_color = ui->message_error ? t->base[8] : t->base[11];
    } else {
        build_status(app, &shown);
        text_color = (ps == PLAYER_STOPPED) ? t->base[3] : t->base[5];
    }
    if (shown) {
        double sx = bx + 4;
        double avail = mode_x - 6 - sx;
        if (avail > 1) {
            cairo_save(cr);
            cairo_rectangle(cr, sx, 0, avail, ui->bar_h);
            cairo_clip(cr);
            layout_set_line(ui, shown, strlen(shown));
            int sw = 0, sh = 0;
            pango_layout_get_pixel_size(ui->layout, &sw, &sh);
            set_color(cr, text_color);
            cairo_move_to(cr, sx, (ui->bar_h - sh) / 2.0);
            pango_cairo_show_layout(cr, ui->layout);
            if (is_command) {
                set_color(cr, t->base[13]);
                cairo_rectangle(cr, sx + sw + 1, 3, 2, ui->bar_h - 6);
                cairo_fill(cr);
            }
            cairo_restore(cr);
        }
        free(shown);
    }

    double pane_h = pane_height_clamped(ui, height);
    ui->pane_height = pane_h;
    double div_y = (double)height - pane_h;

    /* Editor pane. */
    cairo_save(cr);
    cairo_rectangle(cr, 0, ui->bar_h, width, div_y - ui->bar_h);
    cairo_clip(cr);

    draw_visualizer(app, cr, width, div_y);

    int playing_line = -1;
    if (app->playlist && app->current_index >= 0 &&
        (size_t)app->current_index < app->playlist->count)
        playing_line = app->playlist->entries[app->current_index].line;

    size_t cursor_line = tb_line_of_offset(tb, tb->cursor);
    size_t sel_start = 0, sel_end = 0;
    int has_sel = active_selection(app, &sel_start, &sel_end);
    int sel_linewise = has_sel && ui->mode == MODE_VISUAL &&
                       ui->visual_linewise;

    int visible = editor_visible_lines(app);
    int have_cursor = 0;
    double cur_x = 0, cur_y = 0, cur_h = ui->line_h, cur_w = ui->char_w;
    int block_cursor = ui->mode != MODE_INSERT;
    int cursor_masked = 0;
    size_t cursor_vis_len = 0;

    for (size_t i = ui->first_line;
         i < nlines && (int)(i - ui->first_line) <= visible; i++) {
        double y = ui->editor_top + (double)(i - ui->first_line) * ui->line_h;
        if (y > div_y)
            break;
        const char *text;
        size_t len, ls;
        line_bounds(app, i, &text, &len, &ls);
        size_t le = ls + len;
        int is_comment = len > 0 && text[0] == '#';
        size_t vis_len = len;
        int masked = 0;
        if (app->streamer_mode && !is_comment) {
            const char *q = memchr(text, '?', len);
            if (q) {
                vis_len = (size_t)(q - text) + 1;
                masked = 1;
            }
        }
        layout_set_line(ui, text, vis_len);
        double x = ui->margin - ui->scroll_x;

        if ((int)i == playing_line) {
            set_color(cr, t->base[1]);
            cairo_rectangle(cr, 0, y, width, ui->line_h);
            cairo_fill(cr);
            set_color(cr, t->base[11]);
            cairo_rectangle(cr, 0, y, 2, ui->line_h);
            cairo_fill(cr);
        }

        if (sel_linewise) {
            size_t line_span_end = le < tb->len ? le + 1 : le;
            if (sel_end > ls && sel_start < line_span_end) {
                set_color(cr, t->base[2]);
                cairo_rectangle(cr, 0, y, width, ui->line_h);
                cairo_fill(cr);
            }
        } else if (has_sel && sel_end > ls && sel_start < ls + len) {
            size_t si = sel_start > ls ? sel_start - ls : 0;
            size_t ei = sel_end > ls ? sel_end - ls : 0;
            if (si > vis_len)
                si = vis_len;
            if (ei > vis_len)
                ei = vis_len;
            if (ei > si) {
                PangoRectangle r1, r2;
                pango_layout_index_to_pos(ui->layout, (int)si, &r1);
                pango_layout_index_to_pos(ui->layout, (int)ei, &r2);
                double x1 = x + r1.x / (double)PANGO_SCALE;
                double x2 = x + r2.x / (double)PANGO_SCALE;
                if (x2 > x1) {
                    set_color(cr, t->base[2]);
                    cairo_rectangle(cr, x1, y, x2 - x1, ui->line_h);
                    cairo_fill(cr);
                }
            }
        }

        set_color(cr, is_comment ? t->base[3] : t->base[5]);
        cairo_move_to(cr, x, y);
        pango_cairo_show_layout(cr, ui->layout);

        if (i == cursor_line) {
            cursor_masked = masked;
            cursor_vis_len = vis_len;
            size_t off = tb->cursor;
            if (off < ls)
                off = ls;
            if (off > ls + len)
                off = ls + len;
            size_t rel = off - ls;
            if (rel > vis_len)
                rel = vis_len;
            int idx = (int)rel;
            PangoRectangle cp;
            pango_layout_index_to_pos(ui->layout, idx, &cp);
            cur_x = x + cp.x / (double)PANGO_SCALE;
            cur_y = y + cp.y / (double)PANGO_SCALE;
            cur_h = cp.height / (double)PANGO_SCALE;
            if (cur_h <= 0)
                cur_h = ui->line_h;
            if (block_cursor) {
                int nextidx = idx;
                if ((size_t)idx < vis_len) {
                    size_t n = tb_next_char(text, vis_len, (size_t)idx);
                    nextidx = (int)n;
                }
                PangoRectangle np;
                pango_layout_index_to_pos(ui->layout, nextidx, &np);
                double w = (np.x - cp.x) / (double)PANGO_SCALE;
                cur_w = w > 1.5 ? w : ui->char_w;
            }
            have_cursor = 1;
        }

        if (masked) {
            int ptw = 0, pth = 0;
            pango_layout_get_pixel_size(ui->layout, &ptw, &pth);
            (void)pth;
            set_color(cr, t->base[3]);
            layout_set_line(ui, "...", 3);
            cairo_move_to(cr, x + ptw, y);
            pango_cairo_show_layout(cr, ui->layout);
        }
    }

    if (have_cursor && ui->mode != MODE_COMMAND) {
        set_color(cr, t->base[13]);
        if (block_cursor) {
            double cy = ui->editor_top +
                        (double)(cursor_line - ui->first_line) * ui->line_h;
            cairo_rectangle(cr, cur_x, cy, cur_w, ui->line_h);
            cairo_fill(cr);
            const char *ctext;
            size_t clen, cls;
            line_bounds(app, cursor_line, &ctext, &clen, &cls);
            if (cursor_masked && cursor_vis_len < clen)
                clen = cursor_vis_len;
            layout_set_line(ui, ctext, clen);
            cairo_save(cr);
            cairo_rectangle(cr, cur_x, cy, cur_w, ui->line_h);
            cairo_clip(cr);
            set_color(cr, t->base[0]);
            cairo_move_to(cr, ui->margin - ui->scroll_x, cy);
            pango_cairo_show_layout(cr, ui->layout);
            cairo_restore(cr);
        } else {
            cairo_rectangle(cr, cur_x, cur_y, 2, cur_h);
            cairo_fill(cr);
        }
    }

    cairo_restore(cr);

    /* Bottom pane: divider, lyrics and cover art. */
    if (pane_h > 0) {
        set_color(cr, t->base[2]);
        cairo_rectangle(cr, 0, div_y, width, 1);
        cairo_fill(cr);
        cairo_save(cr);
        cairo_rectangle(cr, 0, div_y + 1, width, height - div_y - 1);
        cairo_clip(cr);
        double pane_top = div_y + 1;
        double bottom_h = height - pane_top;
        double cover_x = 0, cover_y = 0, cover_w = 0, cover_h = 0;
        int have_cover = 0;
        if (app->cover_enabled && app->cover_pixels && app->cover_w > 0 &&
            app->cover_h > 0) {
            double box = bottom_h - 2 * ui->margin;
            double max_box = width * 0.42;
            if (box > max_box)
                box = max_box;
            if (box >= 16) {
                int max_src =
                    app->cover_w > app->cover_h ? app->cover_w : app->cover_h;
                double scale = box / max_src;
                cover_w = app->cover_w * scale;
                cover_h = app->cover_h * scale;
                cover_x = width - ui->margin - cover_w;
                cover_y = pane_top + (bottom_h - cover_h) / 2.0;
                have_cover = 1;
            }
        }
        if (app->lyrics_enabled) {
            double lx = ui->margin;
            double ly = pane_top + ui->margin;
            double lw = width - 2 * ui->margin;
            if (have_cover)
                lw = cover_x - ui->margin - lx;
            double lh = bottom_h - 2 * ui->margin;
            if (lw > 16 && lh > 8)
                draw_lyrics_pane(app, ui, cr, lx, ly, lw, lh, bottom_h);
        }
        if (have_cover) {
            cairo_surface_t *cs = cairo_image_surface_create_for_data(
                app->cover_pixels, CAIRO_FORMAT_RGB24, app->cover_w,
                app->cover_h, app->cover_w * 4);
            if (cairo_surface_status(cs) == CAIRO_STATUS_SUCCESS) {
                cairo_save(cr);
                cairo_translate(cr, cover_x, cover_y);
                cairo_scale(cr, cover_w / app->cover_w, cover_h / app->cover_h);
                cairo_set_source_surface(cr, cs, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr),
                                         CAIRO_FILTER_BILINEAR);
                cairo_paint_with_alpha(cr, 0.5);
                cairo_restore(cr);
            }
            cairo_surface_destroy(cs);
        }
        cairo_restore(cr);
    }

    draw_menu(app, cr);

    wl_window_end_frame(app->window, cr);
}

/* --- cursor / motion helpers --- */

static void set_cursor_abs(App *app, size_t pos, int extend)
{
    Ui *ui = app->ui;
    TextBuffer *tb = &app->text;
    if (pos > tb->len)
        pos = tb->len;
    tb->cursor = pos;
    if (!extend)
        tb->anchor = pos;
    tb->goal_set = 0;
    ui->ensure_cursor = 1;
    app->dirty = 1;
}

static size_t first_nonblank(const TextBuffer *tb, size_t ls, size_t le)
{
    const char *d = tb->data ? tb->data : "";
    while (ls < le && (d[ls] == ' ' || d[ls] == '\t'))
        ls++;
    return ls;
}

static size_t vim_last_line(const TextBuffer *tb)
{
    size_t n = tb_line_count(tb);
    if (n <= 1)
        return 0;
    if (tb->len > 0 && tb->data && tb->data[tb->len - 1] == '\n')
        n--;
    return n - 1;
}

static void goto_line(App *app, size_t line, int extend)
{
    TextBuffer *tb = &app->text;
    size_t last = vim_last_line(tb);
    if (line > last)
        line = last;
    size_t ls = tb_line_start_at(tb, line);
    size_t le = tb_line_end(tb, ls);
    size_t pos = first_nonblank(tb, ls, le);
    set_cursor_abs(app, pos, extend);
}

static int is_space_char(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static size_t word_forward(const TextBuffer *tb, size_t pos)
{
    const char *d = tb->data ? tb->data : "";
    size_t len = tb->len;
    if (pos > len)
        pos = len;
    while (pos < len && !is_space_char(d[pos]))
        pos = tb_next_char(d, len, pos);
    while (pos < len && is_space_char(d[pos]))
        pos++;
    return pos;
}

static size_t word_backward(const TextBuffer *tb, size_t pos)
{
    const char *d = tb->data ? tb->data : "";
    if (pos == 0 || !tb->data)
        return 0;
    if (pos > tb->len)
        pos = tb->len;
    pos = tb_prev_char(d, pos);
    while (pos > 0 && is_space_char(d[pos]))
        pos = tb_prev_char(d, pos);
    while (pos > 0 && !is_space_char(d[tb_prev_char(d, pos)]))
        pos = tb_prev_char(d, pos);
    return pos;
}

static size_t word_end(const TextBuffer *tb, size_t pos)
{
    const char *d = tb->data ? tb->data : "";
    size_t len = tb->len;
    if (pos >= len)
        return len;
    while (pos < len && is_space_char(d[pos]))
        pos++;
    if (pos >= len)
        return len;
    while (pos < len && !is_space_char(d[pos]))
        pos = tb_next_char(d, len, pos);
    return pos > 0 ? tb_prev_char(d, pos) : 0;
}

static void move_word_fwd(App *app, int count, int extend)
{
    TextBuffer *tb = &app->text;
    for (int i = 0; i < count; i++) {
        size_t np = word_forward(tb, tb->cursor);
        if (np == tb->cursor && i > 0)
            break;
        set_cursor_abs(app, np, extend);
    }
}

static void move_word_bwd(App *app, int count, int extend)
{
    TextBuffer *tb = &app->text;
    for (int i = 0; i < count; i++) {
        size_t np = word_backward(tb, tb->cursor);
        if (np == tb->cursor && i > 0)
            break;
        set_cursor_abs(app, np, extend);
    }
}

static void move_word_end(App *app, int count, int extend)
{
    TextBuffer *tb = &app->text;
    for (int i = 0; i < count; i++) {
        size_t np = word_end(tb, tb->cursor);
        if (np == tb->cursor && i > 0)
            break;
        set_cursor_abs(app, np, extend);
    }
}

static void move_h(App *app, int count, int extend)
{
    TextBuffer *tb = &app->text;
    const char *d = tb->data ? tb->data : "";
    for (int i = 0; i < count; i++) {
        size_t ls = tb_line_start(tb, tb->cursor);
        if (tb->cursor <= ls)
            break;
        size_t np = tb_prev_char(d, tb->cursor);
        set_cursor_abs(app, np, extend);
    }
}

static void move_l(App *app, int count, int extend)
{
    TextBuffer *tb = &app->text;
    const char *d = tb->data ? tb->data : "";
    for (int i = 0; i < count; i++) {
        size_t le = tb_line_end(tb, tb->cursor);
        if (tb->cursor >= le)
            break;
        size_t np = tb_next_char(d, tb->len, tb->cursor);
        set_cursor_abs(app, np, extend);
    }
}

static void move_vert(App *app, int dir, int count, int extend)
{
    TextBuffer *tb = &app->text;
    size_t last = vim_last_line(tb);
    for (int i = 0; i < count; i++) {
        size_t line = tb_line_of_offset(tb, tb->cursor);
        if (dir < 0 && line == 0)
            break;
        if (dir > 0 && line >= last)
            break;
        if (dir < 0)
            tb_move_up(tb, extend);
        else
            tb_move_down(tb, extend);
    }
    if (!extend)
        tb->anchor = tb->cursor;
    tb->goal_set = 1;
    app->ui->ensure_cursor = 1;
    app->dirty = 1;
}

static int take_count(Ui *ui)
{
    int n = ui->count > 0 ? ui->count : 1;
    ui->count = 0;
    return n;
}

/* --- yank / delete / paste --- */

static void yank_store(App *app, const char *data, size_t len, int linewise)
{
    Ui *ui = app->ui;
    char *copy = malloc(len + 1);
    if (!copy)
        abort();
    if (len)
        memcpy(copy, data, len);
    copy[len] = '\0';
    free(ui->yank);
    ui->yank = copy;
    ui->yank_len = len;
    ui->yank_linewise = linewise;
}

/* unnamedplus-style register: every yank/delete/copy also updates the
 * Wayland clipboard, and the clipboard is read back when it changes
 * externally. */
static void set_yank(App *app, const char *data, size_t len, int linewise)
{
    yank_store(app, data, len, linewise);
    Ui *ui = app->ui;
    if (app->window)
        wl_window_copy(app->window, ui->yank, ui->yank_len);
    ui->clipboard_stale = 0;
}

static void yank_lines(App *app, int count)
{
    TextBuffer *tb = &app->text;
    size_t line = tb_line_of_offset(tb, tb->cursor);
    size_t last = vim_last_line(tb);
    if (line > last)
        line = last;
    size_t vlines = last + 1;
    size_t start = tb_line_start_at(tb, line);
    size_t end_line = line + (size_t)count;
    size_t end = end_line < vlines ? tb_line_start_at(tb, end_line) : tb->len;
    size_t len = end - start;
    const char *base = tb->data ? tb->data : "";
    int need_nl = !(len > 0 && base[start + len - 1] == '\n');
    char *buf = malloc(len + (need_nl ? 1 : 0) + 1);
    if (!buf)
        abort();
    if (len)
        memcpy(buf, base + start, len);
    if (need_nl)
        buf[len++] = '\n';
    buf[len] = '\0';
    set_yank(app, buf, len, 1);
    free(buf);
}

static void delete_lines(App *app, int count)
{
    TextBuffer *tb = &app->text;
    size_t line = tb_line_of_offset(tb, tb->cursor);
    size_t last = vim_last_line(tb);
    if (line > last)
        line = last;
    size_t vlines = last + 1;
    size_t start = tb_line_start_at(tb, line);
    size_t end_line = line + (size_t)count;
    size_t end = end_line < vlines ? tb_line_start_at(tb, end_line) : tb->len;
    if (end <= start)
        return;
    const char *base = tb->data ? tb->data : "";
    size_t len = end - start;
    int need_nl = !(len > 0 && base[start + len - 1] == '\n');
    char *buf = malloc(len + (need_nl ? 1 : 0) + 1);
    if (!buf)
        abort();
    if (len)
        memcpy(buf, base + start, len);
    if (need_nl)
        buf[len++] = '\n';
    buf[len] = '\0';
    set_yank(app, buf, len, 1);
    free(buf);

    tb->anchor = start;
    tb->cursor = end;
    tb_delete(tb);
    if (tb->cursor > start)
        tb->cursor = start;
    size_t vim_last = vim_last_line(tb);
    if (tb_line_of_offset(tb, tb->cursor) > vim_last) {
        size_t ls = tb_line_start_at(tb, vim_last);
        size_t le = tb_line_end(tb, ls);
        size_t pos = le > ls ? tb_prev_char(tb->data ? tb->data : "", le) : ls;
        tb->cursor = pos;
    }
    tb->anchor = tb->cursor;
    app->ui->ensure_cursor = 1;
    app->dirty = 1;
    app_text_changed(app);
}

static void paste_register(App *app, int before)
{
    Ui *ui = app->ui;
    if (!ui->yank || ui->yank_len == 0)
        return;
    TextBuffer *tb = &app->text;
    if (ui->yank_linewise) {
        size_t line = tb_line_of_offset(tb, tb->cursor);
        size_t ls = tb_line_start_at(tb, line);
        size_t le = tb_line_end(tb, ls);
        const char *ydata = ui->yank;
        size_t ylen = ui->yank_len;
        if (before) {
            set_cursor_abs(app, ls, 0);
            tb_insert(tb, ydata, ylen);
            app_text_changed(app);
        } else if (tb->len == 0) {
            set_cursor_abs(app, 0, 0);
            tb_insert(tb, ydata, ylen);
            app_text_changed(app);
        } else if (le < tb->len && tb->data[le] == '\n') {
            set_cursor_abs(app, le + 1, 0);
            tb_insert(tb, ydata, ylen);
            app_text_changed(app);
        } else {
            char *tmp = malloc(ylen + 2);
            if (!tmp)
                abort();
            tmp[0] = '\n';
            size_t copy_len = ylen;
            if (copy_len > 0 && ydata[copy_len - 1] == '\n')
                copy_len--;
            memcpy(tmp + 1, ydata, copy_len);
            tmp[1 + copy_len] = '\0';
            set_cursor_abs(app, tb->len, 0);
            tb_insert(tb, tmp, copy_len + 1);
            free(tmp);
            tb->cursor = tb->len;
            tb->anchor = tb->cursor;
            app_text_changed(app);
        }
    } else {
        size_t pos;
        if (before) {
            pos = tb->cursor;
        } else {
            size_t le = tb_line_end(tb, tb->cursor);
            if (tb->cursor < le) {
                pos = tb_next_char(tb->data ? tb->data : "", tb->len, tb->cursor);
            } else {
                pos = tb->cursor;
            }
        }
        set_cursor_abs(app, pos, 0);
        tb_insert(tb, ui->yank, ui->yank_len);
        app_text_changed(app);
    }
    app->ui->ensure_cursor = 1;
    app->dirty = 1;
}

/* --- insert mode transitions --- */

static void enter_insert(App *app)
{
    Ui *ui = app->ui;
    ui->mode = MODE_INSERT;
    ui->pending_op = 0;
    ui->count = 0;
    tb_undo_group_begin(&app->text);
    ui->ensure_cursor = 1;
    app->dirty = 1;
}

static void leave_insert(App *app)
{
    Ui *ui = app->ui;
    if (ui->mode == MODE_INSERT) {
        tb_undo_group_end(&app->text);
        TextBuffer *tb = &app->text;
        const char *d = tb->data ? tb->data : "";
        size_t ls = tb_line_start(tb, tb->cursor);
        if (tb->cursor > ls)
            tb->cursor = tb_prev_char(d, tb->cursor);
        tb->anchor = tb->cursor;
        tb->goal_set = 0;
    }
    ui->mode = MODE_NORMAL;
    ui->pending_op = 0;
    ui->count = 0;
    ui->ensure_cursor = 1;
    app->dirty = 1;
}

static void exit_visual(App *app)
{
    Ui *ui = app->ui;
    ui->mode = MODE_NORMAL;
    ui->visual_linewise = 0;
    ui->pending_op = 0;
    ui->count = 0;
    app->text.anchor = app->text.cursor;
    app->dirty = 1;
}

static void do_vim_paste(App *app, int before, int replace_visual)
{
    Ui *ui = app->ui;
    if (!ui->yank)
        return;
    if (replace_visual) {
        size_t s = 0, e = 0;
        int had = active_selection(app, &s, &e);
        int was_linewise = ui->visual_linewise;
        TextBuffer *tb = &app->text;
        if (had) {
            tb->anchor = s;
            tb->cursor = e;
            tb_delete(tb);
            tb->anchor = tb->cursor;
        }
        exit_visual(app);
        if (had && was_linewise && ui->yank_linewise) {
            if (s > tb->len)
                s = tb->len;
            tb->cursor = s;
            tb->anchor = s;
            tb_insert(tb, ui->yank, ui->yank_len);
            tb->anchor = tb->cursor;
            app_text_changed(app);
            ui->ensure_cursor = 1;
            app->dirty = 1;
            return;
        }
    }
    paste_register(app, before);
}

static void request_vim_paste(App *app, int before, int replace_visual)
{
    Ui *ui = app->ui;
    if (!ui->clipboard_stale) {
        do_vim_paste(app, before, replace_visual);
        return;
    }
    ui->vim_paste_pending = 1;
    ui->vim_paste_before = before;
    ui->vim_paste_visual = replace_visual;
    if (!wl_window_paste(app->window)) {
        ui->vim_paste_pending = 0;
        ui->vim_paste_before = 0;
        ui->vim_paste_visual = 0;
        do_vim_paste(app, before, replace_visual);
    }
}

void ui_handle_selection_changed(App *app)
{
    Ui *ui = app ? app->ui : NULL;
    if (!ui)
        return;
    ui->clipboard_stale = 1;
}

int ui_handle_paste_data(App *app, const char *mime, const char *data, size_t len)
{
    Ui *ui = app ? app->ui : NULL;
    if (!ui || !ui->vim_paste_pending)
        return 0;
    int before = ui->vim_paste_before;
    int visual = ui->vim_paste_visual;
    ui->vim_paste_pending = 0;
    ui->vim_paste_before = 0;
    ui->vim_paste_visual = 0;
    if (!mime || !data)
        return 1;
    if (strncasecmp(mime, "text/uri-list", 13) == 0)
        return 0;
    int linewise = len > 0 && data[len - 1] == '\n';
    yank_store(app, data, len, linewise);
    ui->clipboard_stale = 0;
    do_vim_paste(app, before, visual);
    app->dirty = 1;
    return 1;
}

static void open_line(App *app, int below)
{
    TextBuffer *tb = &app->text;
    size_t line = tb_line_of_offset(tb, tb->cursor);
    size_t ls = tb_line_start_at(tb, line);
    size_t le = tb_line_end(tb, ls);
    enter_insert(app);
    if (below) {
        tb->cursor = le;
        tb->anchor = le;
        tb_insert(tb, "\n", 1);
    } else {
        tb->cursor = ls;
        tb->anchor = ls;
        tb_insert(tb, "\n", 1);
        tb->cursor = ls;
        tb->anchor = ls;
    }
    tb->goal_set = 0;
    app_text_changed(app);
    app->ui->ensure_cursor = 1;
}

/* --- ex commands --- */

static char *trim_inplace(char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        s[--n] = '\0';
    return s;
}

static void strip_quotes(char *s)
{
    size_t n = strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') ||
                   (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = '\0';
        memmove(s, s + 1, n - 1);
    }
}

static int parse_toggle_arg(const char *arg, int current, int *out)
{
    if (!arg[0] || strcasecmp(arg, "toggle") == 0) {
        *out = !current;
        return 1;
    }
    if (strcasecmp(arg, "on") == 0 || strcasecmp(arg, "yes") == 0 ||
        strcasecmp(arg, "true") == 0 || strcmp(arg, "1") == 0) {
        *out = 1;
        return 1;
    }
    if (strcasecmp(arg, "off") == 0 || strcasecmp(arg, "no") == 0 ||
        strcasecmp(arg, "false") == 0 || strcmp(arg, "0") == 0) {
        *out = 0;
        return 1;
    }
    return 0;
}

static void execute_command(App *app)
{
    Ui *ui = app->ui;
    char buf[256];
    memcpy(buf, ui->cmd, ui->cmd_len);
    buf[ui->cmd_len] = '\0';
    ui->cmd_len = 0;
    ui->cmd[0] = '\0';
    ui->mode = MODE_NORMAL;
    ui->pending_op = 0;
    ui->count = 0;
    ui->ensure_cursor = 1;
    clear_message(app);
    app->dirty = 1;

    char *cmd = trim_inplace(buf);
    if (!cmd[0])
        return;

    char *arg = cmd;
    while (*arg && !isspace((unsigned char)*arg))
        arg++;
    if (*arg)
        *arg++ = '\0';
    arg = trim_inplace(arg);

    int bang = 0;
    size_t clen = strlen(cmd);
    if (clen > 0 && cmd[clen - 1] == '!') {
        bang = 1;
        cmd[clen - 1] = '\0';
    }
    strip_quotes(arg);

    int all_digits = cmd[0] != '\0';
    for (const char *p = cmd; *p; p++) {
        if (!isdigit((unsigned char)*p)) {
            all_digits = 0;
            break;
        }
    }

    if (strcmp(cmd, "q") == 0 || strcmp(cmd, "quit") == 0) {
        if (app->modified && !bang) {
            set_message(app, 1,
                        "E37: No write since last change (add ! to override)");
            return;
        }
        app->running = 0;
        return;
    }
    if (strcmp(cmd, "w") == 0 || strcmp(cmd, "write") == 0) {
        const char *path = arg[0] ? arg : NULL;
        if (app_save_to(app, path) == 0) {
            set_message(app, 0, "\"%s\" written",
                        app->source_path ? app->source_path : "playlist.m3u");
        } else {
            set_message(app, 1, "E212: Can't open file for writing: %s",
                        path ? path : (app->source_path ? app->source_path
                                                        : "playlist.m3u"));
        }
        return;
    }
    if (strcmp(cmd, "wq") == 0 || strcmp(cmd, "x") == 0 ||
        strcmp(cmd, "xit") == 0) {
        if (app_save_to(app, NULL) == 0) {
            app->running = 0;
        } else {
            set_message(app, 1, "E212: Can't open file for writing: %s",
                        app->source_path ? app->source_path : "playlist.m3u");
        }
        return;
    }
    if (strcmp(cmd, "e") == 0 || strcmp(cmd, "edit") == 0) {
        if (!arg[0]) {
            set_message(app, 1, "E32: No file name");
            return;
        }
        if (app->modified && !bang) {
            set_message(app, 1,
                        "E37: No write since last change (add ! to override)");
            return;
        }
        if (app_load_file(app, arg) != 0) {
            set_message(app, 1, "E484: Can't open file %s", arg);
            return;
        }
        ui_reset_view(app);
        set_message(app, 0, "\"%s\" loaded", app->source_path ? app->source_path : arg);
        return;
    }
    if (strcmp(cmd, "play") == 0) {
        app_play(app);
        return;
    }
    if (strcmp(cmd, "pause") == 0) {
        app_pause(app);
        return;
    }
    if (strcmp(cmd, "playpause") == 0 || strcmp(cmd, "toggle") == 0) {
        app_toggle_pause(app);
        return;
    }
    if (strcmp(cmd, "stop") == 0) {
        app_stop(app);
        return;
    }
    if (strcmp(cmd, "next") == 0 || strcmp(cmd, "n") == 0) {
        app_next(app);
        return;
    }
    if (strcmp(cmd, "prev") == 0 || strcmp(cmd, "previous") == 0) {
        app_prev(app);
        return;
    }
    if (strcmp(cmd, "playline") == 0 || strcmp(cmd, "playat") == 0) {
        app_play_selected(app);
        return;
    }
    if (strcmp(cmd, "seek") == 0) {
        if (!arg[0]) {
            set_message(app, 1, "E471: Argument required");
            return;
        }
        char *endp = NULL;
        double val = strtod(arg, &endp);
        if (endp == arg || (endp && *endp && strcmp(endp, "s") != 0)) {
            set_message(app, 1, "E474: Invalid argument");
            return;
        }
        if (arg[0] == '+' || arg[0] == '-')
            app_seek_relative(app, val);
        else
            app_seek_absolute(app, val);
        return;
    }
    if (strcmp(cmd, "volume") == 0 || strcmp(cmd, "vol") == 0) {
        double cur = player_volume(app->player);
        if (!arg[0]) {
            set_message(app, 0, "volume: %d%%", (int)lround(cur * 100.0));
            return;
        }
        char *endp = NULL;
        double val = strtod(arg, &endp);
        if (endp == arg || (endp && *endp && strcmp(endp, "%") != 0)) {
            set_message(app, 1, "E474: Invalid argument");
            return;
        }
        double next;
        if (arg[0] == '+' || arg[0] == '-')
            next = cur + val / 100.0;
        else if (val > 1.0)
            next = val / 100.0;
        else
            next = val;
        player_set_volume(app->player, next);
        app->dirty = 1;
        set_message(app, 0, "volume: %d%%",
                    (int)lround(player_volume(app->player) * 100.0));
        return;
    }
    if (strcmp(cmd, "theme") == 0) {
        if (!arg[0]) {
            ThemeInfo *themes = NULL;
            size_t n = 0;
            app_list_themes(app, &themes, &n);
            char buf[512];
            size_t off = 0;
            buf[0] = '\0';
            for (size_t i = 0; i < n && off + 4 < sizeof(buf); i++) {
                const char *nm = themes[i].name;
                int wrote = snprintf(buf + off, sizeof(buf) - off, "%s%s%s",
                                     off ? " " : "",
                                     themes[i].active ? "*" : "", nm);
                if (wrote < 0 || (size_t)wrote >= sizeof(buf) - off)
                    break;
                off += (size_t)wrote;
            }
            app_free_themes(themes, n);
            if (n == 0)
                set_message(app, 0, "no installed themes");
            else
                set_message(app, 0, "themes: %s", buf);
            return;
        }
        int rc = app_select_theme(app, arg);
        if (rc == 0) {
            const char *active = app_active_theme_name(app);
            set_message(app, 0, "theme: %s", active ? active : arg);
        } else if (rc == -1) {
            set_message(app, 1, "E: unknown theme: %s", arg);
        } else {
            set_message(app, 1, "E: cannot load theme: %s", arg);
        }
        return;
    }
    if (strcmp(cmd, "repeat") == 0) {
        int v;
        if (!parse_toggle_arg(arg, app->repeat, &v)) {
            set_message(app, 1, "E474: Invalid argument");
            return;
        }
        app_set_repeat(app, v);
        set_message(app, 0, "repeat %s", v ? "on" : "off");
        return;
    }
    if (strcmp(cmd, "single") == 0) {
        int v;
        if (!parse_toggle_arg(arg, app->single, &v)) {
            set_message(app, 1, "E474: Invalid argument");
            return;
        }
        app_set_single(app, v);
        set_message(app, 0, "single %s", v ? "on" : "off");
        return;
    }
    if (all_digits) {
        long line = atol(cmd);
        if (line < 1)
            line = 1;
        goto_line(app, (size_t)(line - 1), 0);
        return;
    }
    if (strcmp(cmd, "$") == 0) {
        goto_line(app, vim_last_line(&app->text), 0);
        return;
    }
    set_message(app, 1, "E492: Not an editor command: %s", cmd);
}

/* --- pointer handling --- */

static void set_cursor_from_point(App *app, double x, double y, int extend)
{
    Ui *ui = app->ui;
    TextBuffer *tb = &app->text;
    size_t nlines = tb_line_count(tb);
    double rel = (y - ui->editor_top) / (ui->line_h > 0 ? ui->line_h : 1);
    if (rel < 0)
        rel = 0;
    size_t line = ui->first_line + (size_t)rel;
    if (line >= nlines)
        line = nlines > 0 ? nlines - 1 : 0;
    const char *text;
    size_t len, ls;
    line_bounds(app, line, &text, &len, &ls);
    layout_set_line(ui, text, len);
    double lx = x - ui->margin + ui->scroll_x;
    if (lx < 0)
        lx = 0;
    int index = 0, trailing = 0;
    pango_layout_xy_to_index(ui->layout, (int)(lx * PANGO_SCALE),
                             ui->line_h * PANGO_SCALE / 2, &index, &trailing);
    index += trailing;
    if (index < 0)
        index = 0;
    if ((size_t)index > len)
        index = (int)len;
    size_t off = ls + (size_t)index;
    tb->cursor = off;
    if (!extend)
        tb->anchor = off;
    tb->goal_set = 0;
    ui->ensure_cursor = 1;
    app->dirty = 1;
}

void ui_handle_pointer_button(App *app, uint32_t button, int pressed, double x, double y)
{
    Ui *ui = app->ui;
    if (!ui)
        return;
    ui->pointer_x = x;
    ui->pointer_y = y;
    if (pressed && button == BTN_RIGHT) {
        if (menu_is_open(ui)) {
            menu_close(ui);
        } else {
            ui->dragging = 0;
            ui->pointer_down = 0;
            ui->resizing_pane = 0;
            ui->menu_page = MENU_MAIN;
            ui->menu_hover = -1;
            ui->menu_x = x;
            ui->menu_y = y;
        }
        app->dirty = 1;
        return;
    }
    if (menu_is_open(ui)) {
        if (pressed && button == BTN_LEFT) {
            MenuLayout ml;
            menu_layout(app, &ml);
            int idx = menu_item_at(&ml, x, y);
            if (idx >= 0) {
                int n = 0;
                const MenuItem *items = menu_items(ui, &n);
                if (idx < n)
                    menu_activate(app, &items[idx]);
            } else {
                menu_close(ui);
                app->dirty = 1;
            }
        }
        return;
    }
    if (pressed) {
        if (y < ui->bar_h) {
            if (button == BTN_LEFT) {
                if (rect_contains(&ui->btn_prev, x, y)) {
                    app_prev(app);
                } else if (rect_contains(&ui->btn_play, x, y)) {
                    app_toggle_pause(app);
                } else if (rect_contains(&ui->btn_next, x, y)) {
                    app_next(app);
                }
            }
            return;
        }
        if (button == BTN_LEFT) {
            double div = divider_y_pos(app);
            if (pane_visible(app) && fabs(y - div) <= 5.0) {
                ui->resizing_pane = 1;
                ui->pointer_down = 1;
                ui->dragging = 0;
                ui->resize_start_y = y;
                ui->resize_start_h =
                    pane_height_clamped(ui, wl_window_height(app->window));
                return;
            }
            if (y > div)
                return;
            int extend = (ui->mode == MODE_VISUAL);
            set_cursor_from_point(app, x, y, extend);
            ui->dragging = 1;
            ui->pointer_down = 1;
        }
    } else {
        if (button == BTN_LEFT) {
            ui->resizing_pane = 0;
            ui->dragging = 0;
            ui->pointer_down = 0;
        }
    }
}

void ui_handle_pointer_motion(App *app, double x, double y)
{
    Ui *ui = app->ui;
    if (!ui)
        return;
    ui->pointer_x = x;
    ui->pointer_y = y;
    if (menu_is_open(ui)) {
        MenuLayout ml;
        menu_layout(app, &ml);
        int hover = menu_item_at(&ml, x, y);
        if (hover != ui->menu_hover) {
            ui->menu_hover = hover;
            app->dirty = 1;
        }
        return;
    }
    if (ui->resizing_pane && ui->pointer_down) {
        int height = wl_window_height(app->window);
        double max_h = (double)height - ui->editor_top - 3.0 * ui->line_h;
        if (max_h < 40.0)
            max_h = 40.0;
        double min_h = 80.0;
        if (min_h > max_h)
            min_h = max_h;
        double nh = ui->resize_start_h + (ui->resize_start_y - y);
        if (nh < min_h)
            nh = min_h;
        if (nh > max_h)
            nh = max_h;
        ui->pane_height = nh;
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (ui->dragging && ui->pointer_down && ui->mode != MODE_COMMAND) {
        double div = divider_y_pos(app);
        double cy = y;
        if (cy > div - 1.0)
            cy = div - 1.0;
        set_cursor_from_point(app, x, cy, ui->mode == MODE_VISUAL);
    }
}

void ui_handle_pointer_leave(App *app)
{
    Ui *ui = app ? app->ui : NULL;
    if (!ui)
        return;
    ui->dragging = 0;
    ui->pointer_down = 0;
    ui->resizing_pane = 0;
    if (menu_is_open(ui)) {
        menu_close(ui);
        app->dirty = 1;
    }
}

void ui_handle_pointer_axis(App *app, double dx, double dy)
{
    (void)dx;
    Ui *ui = app->ui;
    if (!ui || dy == 0 || menu_is_open(ui))
        return;
    double div = divider_y_pos(app);
    if (ui->pointer_y >= div) {
        if (app->lyrics_enabled && app->lyrics.count > 0 &&
            !app->lyrics.synced) {
            /* Scale by the axis value so a wheel notch (dy ~= 15) scrolls
             * about one lyric line and touchpad deltas stay smooth. */
            double line_h = ui->lyrics_pt > 0 ? ui->lyrics_pt * 1.5 : 16.0;
            ui->lyrics_scroll += (dy / 15.0) * line_h;
            if (ui->lyrics_scroll < 0)
                ui->lyrics_scroll = 0;
            if (ui->lyrics_scroll > ui->lyrics_scroll_max)
                ui->lyrics_scroll = ui->lyrics_scroll_max;
            app->dirty = 1;
        }
        return;
    }
    size_t nlines = tb_line_count(&app->text);
    long delta = dy > 0 ? 3 : -3;
    long nl = (long)nlines - 1;
    if (nl < 0)
        nl = 0;
    long target = (long)ui->first_line + delta;
    if (target < 0)
        target = 0;
    if (target > nl)
        target = nl;
    ui->first_line = (size_t)target;
    app->dirty = 1;
}

/* --- vim key handlers --- */

static void handle_command_key(App *app, uint32_t keysym, const char *text,
                               uint32_t mods, int ctrl)
{
    Ui *ui = app->ui;
    if (keysym == XKB_KEY_Escape || (ctrl && (keysym == XKB_KEY_c || keysym == XKB_KEY_C))) {
        ui->mode = MODE_NORMAL;
        ui->cmd_len = 0;
        ui->cmd[0] = '\0';
        ui->count = 0;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
        execute_command(app);
        return;
    }
    if (keysym == XKB_KEY_BackSpace) {
        if (ui->cmd_len > 0) {
            ui->cmd_len = tb_prev_char(ui->cmd, ui->cmd_len);
            ui->cmd[ui->cmd_len] = '\0';
            app->dirty = 1;
        }
        return;
    }
    if (ctrl && (keysym == XKB_KEY_u || keysym == XKB_KEY_U)) {
        ui->cmd_len = 0;
        ui->cmd[0] = '\0';
        app->dirty = 1;
        return;
    }
    if (!ctrl && !(mods & (WL_MOD_ALT | WL_MOD_SUPER)) && text && text[0]) {
        unsigned char c0 = (unsigned char)text[0];
        if (c0 >= 0x20 && c0 != 0x7F) {
            size_t n = strlen(text);
            if (ui->cmd_len + n + 1 < sizeof(ui->cmd)) {
                memcpy(ui->cmd + ui->cmd_len, text, n);
                ui->cmd_len += n;
                ui->cmd[ui->cmd_len] = '\0';
                app->dirty = 1;
            }
        }
    }
}

static void handle_insert_key(App *app, uint32_t keysym, const char *text, uint32_t mods)
{
    Ui *ui = app->ui;
    TextBuffer *tb = &app->text;
    if (keysym == XKB_KEY_Escape) {
        leave_insert(app);
        return;
    }
    if (keysym == XKB_KEY_Left) {
        tb_move_left(tb, 0);
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Right) {
        tb_move_right(tb, 0);
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Up) {
        tb_move_up(tb, 0);
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Down) {
        tb_move_down(tb, 0);
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Home) {
        tb_move_home(tb, 0);
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_End) {
        tb_move_end(tb, 0);
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Page_Up) {
        tb_move_page(tb, -1, 0, editor_visible_lines(app));
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_Page_Down) {
        tb_move_page(tb, 1, 0, editor_visible_lines(app));
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    if (keysym == XKB_KEY_BackSpace) {
        tb_backspace(tb);
        app_text_changed(app);
        return;
    }
    if (keysym == XKB_KEY_Delete) {
        tb_delete(tb);
        app_text_changed(app);
        return;
    }
    if (keysym == XKB_KEY_Return || keysym == XKB_KEY_KP_Enter) {
        tb_insert(tb, "\n", 1);
        app_text_changed(app);
        return;
    }
    if (keysym == XKB_KEY_Tab) {
        tb_insert(tb, "\t", 1);
        app_text_changed(app);
        return;
    }
    if (text && text[0] && !(mods & (WL_MOD_ALT | WL_MOD_SUPER))) {
        unsigned char c0 = (unsigned char)text[0];
        if (c0 >= 0x20 && c0 != 0x7F) {
            tb_insert(tb, text, strlen(text));
            app_text_changed(app);
        }
    }
}

static void handle_visual_key(App *app, uint32_t keysym, const char *text, uint32_t mods)
{
    Ui *ui = app->ui;
    TextBuffer *tb = &app->text;
    (void)text;
    (void)mods;

    if (ui->pending_op) {
        if (ui->pending_op == 'g' && keysym == XKB_KEY_g) {
            int n = take_count(ui);
            ui->pending_op = 0;
            goto_line(app, n > 1 ? (size_t)(n - 1) : 0, 1);
            return;
        }
        ui->pending_op = 0;
        ui->count = 0;
        return;
    }
    if (keysym >= XKB_KEY_0 && keysym <= XKB_KEY_9 && keysym != XKB_KEY_0) {
        ui->count = ui->count * 10 + (int)(keysym - XKB_KEY_0);
        return;
    }
    if (keysym == XKB_KEY_0 && ui->count > 0) {
        ui->count *= 10;
        return;
    }

    switch (keysym) {
    case XKB_KEY_Escape:
    case XKB_KEY_v:
        exit_visual(app);
        return;
    case XKB_KEY_h:
        move_h(app, take_count(ui), 1);
        return;
    case XKB_KEY_l:
        move_l(app, take_count(ui), 1);
        return;
    case XKB_KEY_j:
        move_vert(app, 1, take_count(ui), 1);
        return;
    case XKB_KEY_k:
        move_vert(app, -1, take_count(ui), 1);
        return;
    case XKB_KEY_w:
        move_word_fwd(app, take_count(ui), 1);
        return;
    case XKB_KEY_b:
        move_word_bwd(app, take_count(ui), 1);
        return;
    case XKB_KEY_e:
        move_word_end(app, take_count(ui), 1);
        return;
    case XKB_KEY_0: {
        int n = take_count(ui);
        (void)n;
        set_cursor_abs(app, tb_line_start(tb, tb->cursor), 1);
        return;
    }
    case XKB_KEY_asciicircum: {
        int n = take_count(ui);
        (void)n;
        size_t ls = tb_line_start(tb, tb->cursor);
        size_t le = tb_line_end(tb, ls);
        set_cursor_abs(app, first_nonblank(tb, ls, le), 1);
        return;
    }
    case XKB_KEY_dollar: {
        int n = take_count(ui);
        (void)n;
        size_t ls = tb_line_start(tb, tb->cursor);
        size_t le = tb_line_end(tb, ls);
        size_t pos = le > ls ? tb_prev_char(tb->data ? tb->data : "", le) : ls;
        set_cursor_abs(app, pos, 1);
        return;
    }
    case XKB_KEY_g:
        ui->pending_op = 'g';
        return;
    case XKB_KEY_G: {
        int n = ui->count > 0 ? take_count(ui) : 0;
        size_t target = n > 0 ? (size_t)(n - 1) : vim_last_line(tb);
        goto_line(app, target, 1);
        return;
    }
    case XKB_KEY_y: {
        take_count(ui);
        size_t s = 0, e = 0;
        if (active_selection(app, &s, &e)) {
            const char *base = tb->data ? tb->data : "";
            set_yank(app, base + s, e - s, ui->visual_linewise);
            tb->cursor = s;
        }
        exit_visual(app);
        ui->ensure_cursor = 1;
        return;
    }
    case XKB_KEY_d:
    case XKB_KEY_x: {
        take_count(ui);
        size_t s = 0, e = 0;
        int had = active_selection(app, &s, &e);
        if (had) {
            const char *base = tb->data ? tb->data : "";
            set_yank(app, base + s, e - s, ui->visual_linewise);
            tb->anchor = s;
            tb->cursor = e;
            tb_delete(tb);
            tb->anchor = tb->cursor;
        }
        exit_visual(app);
        if (had)
            app_text_changed(app);
        return;
    }
    case XKB_KEY_c: {
        take_count(ui);
        size_t s = 0, e = 0;
        int had = active_selection(app, &s, &e);
        if (had) {
            const char *base = tb->data ? tb->data : "";
            set_yank(app, base + s, e - s, ui->visual_linewise);
            tb->anchor = s;
            tb->cursor = e;
            tb_delete(tb);
            tb->anchor = tb->cursor;
        }
        exit_visual(app);
        if (had)
            app_text_changed(app);
        enter_insert(app);
        return;
    }
    case XKB_KEY_p: {
        take_count(ui);
        if (ui->yank || ui->clipboard_stale)
            request_vim_paste(app, 0, 1);
        return;
    }
    default:
        ui->count = 0;
        return;
    }
}

static void handle_normal_key(App *app, uint32_t keysym, const char *text, uint32_t mods)
{
    Ui *ui = app->ui;
    TextBuffer *tb = &app->text;
    (void)text;
    (void)mods;

    if (ui->pending_op) {
        char op = ui->pending_op;
        ui->pending_op = 0;
        if (op == 'g') {
            if (keysym == XKB_KEY_g) {
                int n = ui->count > 0 ? take_count(ui) : 0;
                goto_line(app, n > 0 ? (size_t)(n - 1) : 0, 0);
            } else {
                ui->count = 0;
            }
            return;
        }
        if (op == 'd') {
            int count = take_count(ui);
            if (keysym == XKB_KEY_d) {
                delete_lines(app, count);
            } else if (keysym == XKB_KEY_w) {
                size_t start = tb->cursor;
                size_t end = start;
                for (int i = 0; i < count; i++)
                    end = word_forward(tb, end);
                if (end > start) {
                    size_t n = end - start;
                    const char *base = tb->data ? tb->data : "";
                    set_yank(app, base + start, n, 0);
                    tb->anchor = start;
                    tb->cursor = end;
                    tb_delete(tb);
                    tb->anchor = tb->cursor;
                    app_text_changed(app);
                }
            } else if (keysym == XKB_KEY_dollar) {
                size_t start = tb->cursor;
                size_t end = tb_line_end(tb, start);
                if (end > start) {
                    size_t n = end - start;
                    const char *base = tb->data ? tb->data : "";
                    set_yank(app, base + start, n, 0);
                    tb->anchor = start;
                    tb->cursor = end;
                    tb_delete(tb);
                    tb->anchor = tb->cursor;
                    app_text_changed(app);
                }
            }
            return;
        }
        if (op == 'y') {
            int count = take_count(ui);
            if (keysym == XKB_KEY_y)
                yank_lines(app, count);
            return;
        }
        ui->count = 0;
        return;
    }

    if (keysym >= XKB_KEY_1 && keysym <= XKB_KEY_9) {
        ui->count = ui->count * 10 + (int)(keysym - XKB_KEY_0);
        return;
    }
    if (keysym == XKB_KEY_0) {
        if (ui->count > 0) {
            ui->count *= 10;
            return;
        }
        set_cursor_abs(app, tb_line_start(tb, tb->cursor), 0);
        return;
    }

    switch (keysym) {
    case XKB_KEY_colon:
        ui->mode = MODE_COMMAND;
        ui->cmd_len = 0;
        ui->cmd[0] = '\0';
        ui->pending_op = 0;
        ui->count = 0;
        clear_message(app);
        app->dirty = 1;
        return;
    case XKB_KEY_Escape:
        ui->pending_op = 0;
        ui->count = 0;
        tb->anchor = tb->cursor;
        app->dirty = 1;
        return;
    case XKB_KEY_space:
        take_count(ui);
        app_toggle_pause(app);
        return;
    case XKB_KEY_less:
        take_count(ui);
        app_prev(app);
        return;
    case XKB_KEY_greater:
        take_count(ui);
        app_next(app);
        return;
    case XKB_KEY_r:
        take_count(ui);
        app_toggle_repeat(app);
        return;
    case XKB_KEY_s:
        take_count(ui);
        app_stop(app);
        return;
    case XKB_KEY_Y:
        take_count(ui);
        app_toggle_single(app);
        return;
    case XKB_KEY_f: {
        int n = take_count(ui);
        app_seek_relative(app, (double)n);
        return;
    }
    case XKB_KEY_b: {
        int n = take_count(ui);
        app_seek_relative(app, -(double)n);
        return;
    }
    case XKB_KEY_h:
        move_h(app, take_count(ui), 0);
        return;
    case XKB_KEY_l:
        move_l(app, take_count(ui), 0);
        return;
    case XKB_KEY_j:
        move_vert(app, 1, take_count(ui), 0);
        return;
    case XKB_KEY_k:
        move_vert(app, -1, take_count(ui), 0);
        return;
    case XKB_KEY_w:
    case XKB_KEY_W:
        move_word_fwd(app, take_count(ui), 0);
        return;
    case XKB_KEY_B:
        move_word_bwd(app, take_count(ui), 0);
        return;
    case XKB_KEY_e:
    case XKB_KEY_E:
        move_word_end(app, take_count(ui), 0);
        return;
    case XKB_KEY_asciicircum: {
        take_count(ui);
        size_t ls = tb_line_start(tb, tb->cursor);
        size_t le = tb_line_end(tb, ls);
        set_cursor_abs(app, first_nonblank(tb, ls, le), 0);
        return;
    }
    case XKB_KEY_dollar: {
        take_count(ui);
        size_t ls = tb_line_start(tb, tb->cursor);
        size_t le = tb_line_end(tb, ls);
        size_t pos = le > ls ? tb_prev_char(tb->data ? tb->data : "", le) : ls;
        set_cursor_abs(app, pos, 0);
        return;
    }
    case XKB_KEY_g:
        ui->pending_op = 'g';
        return;
    case XKB_KEY_G: {
        int n = ui->count > 0 ? take_count(ui) : 0;
        size_t target = n > 0 ? (size_t)(n - 1) : vim_last_line(tb);
        goto_line(app, target, 0);
        return;
    }
    case XKB_KEY_i:
        take_count(ui);
        enter_insert(app);
        return;
    case XKB_KEY_a: {
        take_count(ui);
        size_t le = tb_line_end(tb, tb->cursor);
        if (tb->cursor < le)
            tb->cursor = tb_next_char(tb->data ? tb->data : "", tb->len, tb->cursor);
        tb->anchor = tb->cursor;
        enter_insert(app);
        return;
    }
    case XKB_KEY_I: {
        take_count(ui);
        size_t ls = tb_line_start(tb, tb->cursor);
        size_t le = tb_line_end(tb, ls);
        tb->cursor = first_nonblank(tb, ls, le);
        tb->anchor = tb->cursor;
        enter_insert(app);
        return;
    }
    case XKB_KEY_A: {
        take_count(ui);
        tb->cursor = tb_line_end(tb, tb->cursor);
        tb->anchor = tb->cursor;
        enter_insert(app);
        return;
    }
    case XKB_KEY_o:
        take_count(ui);
        open_line(app, 1);
        return;
    case XKB_KEY_O:
        take_count(ui);
        open_line(app, 0);
        return;
    case XKB_KEY_v:
    case XKB_KEY_V: {
        take_count(ui);
        ui->mode = MODE_VISUAL;
        ui->visual_linewise = keysym == XKB_KEY_V;
        tb->anchor = tb->cursor;
        tb->goal_set = 0;
        ui->ensure_cursor = 1;
        app->dirty = 1;
        return;
    }
    case XKB_KEY_x: {
        take_count(ui);
        size_t le = tb_line_end(tb, tb->cursor);
        if (tb->cursor < le) {
            size_t nx = tb_next_char(tb->data ? tb->data : "", tb->len, tb->cursor);
            const char *base = tb->data ? tb->data : "";
            set_yank(app, base + tb->cursor, nx - tb->cursor, 0);
            tb->anchor = tb->cursor;
            tb->cursor = nx;
            tb_delete(tb);
            tb->anchor = tb->cursor;
            size_t nle = tb_line_end(tb, tb->cursor);
            if (tb->cursor > nle)
                tb->cursor = nle;
            tb->anchor = tb->cursor;
            ui->ensure_cursor = 1;
            app_text_changed(app);
        }
        return;
    }
    case XKB_KEY_X: {
        take_count(ui);
        size_t ls = tb_line_start(tb, tb->cursor);
        if (tb->cursor > ls) {
            size_t pv = tb_prev_char(tb->data ? tb->data : "", tb->cursor);
            const char *base = tb->data ? tb->data : "";
            set_yank(app, base + pv, tb->cursor - pv, 0);
            tb->anchor = pv;
            tb->cursor = tb->cursor;
            tb_delete(tb);
            tb->anchor = tb->cursor;
            ui->ensure_cursor = 1;
            app_text_changed(app);
        }
        return;
    }
    case XKB_KEY_D: {
        take_count(ui);
        size_t end = tb_line_end(tb, tb->cursor);
        if (end > tb->cursor) {
            size_t n = end - tb->cursor;
            const char *base = tb->data ? tb->data : "";
            set_yank(app, base + tb->cursor, n, 0);
            tb->anchor = tb->cursor;
            tb->cursor = end;
            tb_delete(tb);
            tb->anchor = tb->cursor;
            ui->ensure_cursor = 1;
            app_text_changed(app);
        }
        return;
    }
    case XKB_KEY_d:
        ui->pending_op = 'd';
        return;
    case XKB_KEY_y:
        ui->pending_op = 'y';
        return;
    case XKB_KEY_p:
        take_count(ui);
        request_vim_paste(app, 0, 0);
        return;
    case XKB_KEY_P:
        take_count(ui);
        request_vim_paste(app, 1, 0);
        return;
    case XKB_KEY_u:
        take_count(ui);
        if (tb_undo(tb)) {
            app_text_changed(app);
            ui->ensure_cursor = 1;
        }
        return;
    default:
        ui->count = 0;
        return;
    }
}

void ui_handle_key(App *app, uint32_t keysym, const char *text, uint32_t mods, int pressed)
{
    Ui *ui = app->ui;
    if (!ui || !pressed)
        return;
    TextBuffer *tb = &app->text;
    int ctrl = (mods & WL_MOD_CTRL) != 0;
    int alt = (mods & WL_MOD_ALT) != 0;

    if (menu_is_open(ui)) {
        int was_escape = keysym == XKB_KEY_Escape;
        menu_close(ui);
        app->dirty = 1;
        if (was_escape)
            return;
    }

    if (alt && !ctrl) {
        if (keysym == XKB_KEY_Left) {
            app_seek_relative(app, -5.0);
            return;
        }
        if (keysym == XKB_KEY_Right) {
            app_seek_relative(app, 5.0);
            return;
        }
        if (keysym == XKB_KEY_Up) {
            player_set_volume(app->player, player_volume(app->player) + 0.05);
            app->dirty = 1;
            return;
        }
        if (keysym == XKB_KEY_Down) {
            player_set_volume(app->player, player_volume(app->player) - 0.05);
            app->dirty = 1;
            return;
        }
    }

    if (ui->mode == MODE_COMMAND) {
        handle_command_key(app, keysym, text, mods, ctrl);
        return;
    }

    if (ctrl) {
        switch (keysym) {
        case XKB_KEY_bracketleft:
            if (ui->mode == MODE_INSERT)
                leave_insert(app);
            else if (ui->mode == MODE_VISUAL)
                exit_visual(app);
            else
                ui->mode = MODE_NORMAL;
            return;
        case XKB_KEY_c:
        case XKB_KEY_C:
            if (!copy_or_cut_selection(app, 0) && ui->mode == MODE_INSERT)
                leave_insert(app);
            return;
        case XKB_KEY_x:
        case XKB_KEY_X:
            copy_or_cut_selection(app, 1);
            return;
        case XKB_KEY_v:
        case XKB_KEY_V:
            ui->vim_paste_pending = 0;
            ui->vim_paste_before = 0;
            ui->vim_paste_visual = 0;
            wl_window_paste(app->window);
            return;
        case XKB_KEY_a:
        case XKB_KEY_A:
            tb_select_all(tb);
            ui->ensure_cursor = 1;
            app->dirty = 1;
            return;
        case XKB_KEY_s:
        case XKB_KEY_S:
            if (app_save(app) == 0)
                set_message(app, 0, "\"%s\" written",
                            app->source_path ? app->source_path : "playlist.m3u");
            else
                set_message(app, 1, "E212: Can't open file for writing");
            return;
        case XKB_KEY_p:
        case XKB_KEY_P:
            app_toggle_pause(app);
            return;
        case XKB_KEY_q:
        case XKB_KEY_Q:
            app->running = 0;
            return;
        case XKB_KEY_r:
        case XKB_KEY_R:
            if (ui->mode == MODE_NORMAL && tb_redo(tb)) {
                app_text_changed(app);
                ui->ensure_cursor = 1;
            }
            return;
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            app_play_selected(app);
            return;
        default:
            return;
        }
    }

    if (ui->mode == MODE_INSERT)
        handle_insert_key(app, keysym, text, mods);
    else if (ui->mode == MODE_VISUAL)
        handle_visual_key(app, keysym, text, mods);
    else
        handle_normal_key(app, keysym, text, mods);
}
