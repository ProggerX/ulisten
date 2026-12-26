#ifndef ULISTEN_WAYLAND_H
#define ULISTEN_WAYLAND_H

#include <cairo.h>
#include <stddef.h>
#include <stdint.h>

typedef struct WlWindow WlWindow;

enum {
    WL_MOD_CTRL = 1u << 0,
    WL_MOD_SHIFT = 1u << 1,
    WL_MOD_ALT = 1u << 2,
    WL_MOD_SUPER = 1u << 3,
};

typedef struct {
    void *userdata;
    void (*on_key)(void *ud, uint32_t keysym, const char *utf8, uint32_t mods, int pressed);
    void (*on_pointer_motion)(void *ud, double x, double y);
    void (*on_pointer_button)(void *ud, uint32_t button, int pressed, double x, double y);
    void (*on_pointer_axis)(void *ud, double dx, double dy);
    void (*on_pointer_leave)(void *ud);
    void (*on_drop_data)(void *ud, const char *mime, const char *data, size_t len);
    void (*on_paste_data)(void *ud, const char *mime, const char *data, size_t len);
    void (*on_selection_changed)(void *ud);
    void (*on_resize)(void *ud, int width, int height);
    void (*on_close)(void *ud);
    void (*on_redraw)(void *ud);
} WlCallbacks;

WlWindow *wl_window_new(const WlCallbacks *callbacks);
void wl_window_free(WlWindow *w);

int wl_window_fd(const WlWindow *w);
int wl_window_prepare_read(WlWindow *w);
int wl_window_read_events(WlWindow *w);
void wl_window_cancel_read(WlWindow *w);

int wl_window_width(const WlWindow *w);
int wl_window_height(const WlWindow *w);

cairo_t *wl_window_begin_frame(WlWindow *w, int *width, int *height);
void wl_window_end_frame(WlWindow *w, cairo_t *cr);

int wl_window_next_timeout_ms(WlWindow *w);
void wl_window_tick(WlWindow *w);

void wl_window_copy(WlWindow *w, const char *text, size_t len);
int wl_window_paste(WlWindow *w);
int wl_window_paste_fd(const WlWindow *w);
void wl_window_handle_paste_fd(WlWindow *w);
int wl_window_drop_fd(const WlWindow *w);
void wl_window_handle_drop_fd(WlWindow *w);

#endif
