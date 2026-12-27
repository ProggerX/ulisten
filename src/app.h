#ifndef ULISTEN_APP_H
#define ULISTEN_APP_H

#include <stddef.h>
#include <stdint.h>

#include "lyrics.h"
#include "m3u.h"
#include "player.h"
#include "scrobble.h"
#include "textbuf.h"
#include "theme.h"

typedef struct Ui Ui;
typedef struct WlWindow WlWindow;
typedef struct Mpris Mpris;
typedef struct Visualizer Visualizer;

typedef struct FileStamp {
    int exists;
    uint64_t dev;
    uint64_t ino;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    int64_t size;
} FileStamp;

typedef struct ThemeInfo {
    char *name;
    int active;
} ThemeInfo;

typedef struct App {
    TextBuffer text;
    M3uPlaylist *playlist;
    int current_index;  /* index into playlist of loaded track, or -1 */
    char *current_url;  /* URL currently loaded in mpv, or NULL */
    char *source_path;  /* file path for Ctrl+S, or NULL */
    Theme theme;

    Player *player;
    Mpris *mpris;
    WlWindow *window;
    Ui *ui;

    int running;
    int dirty;
    int modified;
    int repeat; /* repeat whole playlist */
    int single; /* repeat current track */
    int lyrics_enabled;
    int cover_enabled;
    int visualizer_enabled;
    int visualizer_fps;
    int streamer_mode;
    int font_size;
    Visualizer *visualizer;
    int player_tracks_dirty;
    int64_t tracks_dirty_at_ms;

    PlaybackReport report;
    int report_active;
    int report_last_state;
    double report_last_pos;
    int64_t report_last_sent_ms;

    unsigned char *cover_pixels;
    int cover_w, cover_h;
    int cover_attempts;
    int64_t cover_next_try_ms;
    char *cover_file_path;
    char *cover_art_url;
    unsigned cover_seq;
    uint64_t cover_req_id;
    int cover_fetch_done;

    Lyrics lyrics;
    uint64_t lyrics_req_id;
    int lyrics_loading;

    long ui_last_sec;
    int ui_last_lyric_line;

    char *theme_path;
    char *theme_name;
    int theme_locked;
    FileStamp theme_stamp;
    FileStamp config_stamp;
    int64_t watch_next_ms;
} App;

int app_init(App *app, const char *theme_path);
void app_free(App *app);
int app_run(App *app);

char *app_expand_path(const char *path);
void app_load_text(App *app, const char *text, size_t len, const char *source_path);
int app_load_file(App *app, const char *path);
void app_new_file(App *app, const char *path);
void app_text_changed(App *app);

void app_play_index(App *app, int index);
void app_play_selected(App *app);
void app_set_repeat(App *app, int on);
void app_toggle_repeat(App *app);
void app_set_single(App *app, int on);
void app_toggle_single(App *app);
int app_set_lyrics_enabled(App *app, int on);
int app_set_cover_enabled(App *app, int on);
int app_set_visualizer_enabled(App *app, int on);
int app_set_streamer_mode(App *app, int on);
int app_save_config(App *app);
int app_list_themes(App *app, ThemeInfo **out, size_t *count);
void app_free_themes(ThemeInfo *themes, size_t count);
int app_select_theme(App *app, const char *name);
const char *app_active_theme_name(App *app);
void app_play(App *app);
void app_pause(App *app);
void app_toggle_pause(App *app);
void app_stop(App *app);
void app_next(App *app);
void app_prev(App *app);
void app_seek_relative(App *app, double seconds);
void app_seek_absolute(App *app, double seconds);
int app_save(App *app);
int app_save_to(App *app, const char *path);
void app_open_uri(App *app, const char *uri);

void app_drop_data(App *app, const char *mime, const char *data, size_t len);
void app_paste_data(App *app, const char *mime, const char *data, size_t len);

#endif
