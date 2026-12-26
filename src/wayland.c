#include "wayland.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client-protocol.h"
#include "xdg-toplevel-icon-v1-client-protocol.h"

#define MAX_PASTE_SIZE (16u * 1024u * 1024u)
#define MAX_DROP_SIZE (16u * 1024u * 1024u)

typedef struct Offer Offer;
typedef struct ShmBuffer ShmBuffer;

typedef struct PasteState {
    int fd;
    char *data;
    size_t len;
    size_t cap;
    char *mime;
} PasteState;

struct Offer {
    WlWindow *win;
    struct wl_data_offer *offer;
    char **mimes;
    size_t nmimes;
    size_t cap;
    Offer *next;
};

struct ShmBuffer {
    WlWindow *win;
    struct wl_buffer *buffer;
    void *data;
    size_t size;
    int width;
    int height;
    int busy;
    ShmBuffer *next;
};

struct WlWindow {
    WlCallbacks cb;
    int ready;

    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    uint32_t seat_name;
    int has_seat_name;
    struct wl_data_device_manager *ddm;
    struct xdg_wm_base *wm_base;
    struct xdg_toplevel_icon_manager_v1 *toplevel_icon_manager;
    struct xdg_toplevel_icon_v1 *toplevel_icon;
    struct wl_buffer *toplevel_icon_buffer;
    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    struct wl_keyboard *keyboard;
    struct wl_pointer *pointer;
    struct wl_data_device *data_device;

    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_keymap;
    struct xkb_state *xkb_state;

    int width;
    int height;
    int pending_width;
    int pending_height;
    int configured;
    int closed;

    ShmBuffer *buffers;
    int nbufs;
    ShmBuffer *current;
    cairo_surface_t *current_surface;
    int frame_waiting;

    double pointer_x;
    double pointer_y;
    uint32_t last_serial;

    int repeat_active;
    uint32_t repeat_key;
    uint32_t repeat_keysym;
    char repeat_utf8[32];
    uint32_t repeat_mods;
    int repeat_rate;
    int repeat_delay;
    int repeat_first;
    int64_t repeat_next_ms;

    Offer *offers;
    Offer *pending_offer;
    Offer *selection_offer;
    Offer *dnd_offer;
    Offer *drop_offer;
    char *dnd_mime;

    struct wl_data_source *data_source;
    int selection_is_ours;
    char *selection_text;
    size_t selection_len;
    PasteState paste;
    PasteState drop;
};

static char *xstrdup0(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* --- offers --- */

static Offer *offer_find(WlWindow *w, struct wl_data_offer *offer)
{
    for (Offer *o = w->offers; o; o = o->next) {
        if (o->offer == offer)
            return o;
    }
    return NULL;
}

static void offer_destroy(WlWindow *w, Offer *o)
{
    if (!o)
        return;
    Offer **pp = &w->offers;
    while (*pp && *pp != o)
        pp = &(*pp)->next;
    if (*pp == o)
        *pp = o->next;
    if (w->pending_offer == o)
        w->pending_offer = NULL;
    if (w->selection_offer == o)
        w->selection_offer = NULL;
    if (w->dnd_offer == o) {
        w->dnd_offer = NULL;
        free(w->dnd_mime);
        w->dnd_mime = NULL;
    }
    if (w->drop_offer == o)
        w->drop_offer = NULL;
    if (o->offer)
        wl_data_offer_destroy(o->offer);
    for (size_t i = 0; i < o->nmimes; i++)
        free(o->mimes[i]);
    free(o->mimes);
    free(o);
}

static void offer_add_mime(Offer *o, const char *mime)
{
    if (!mime)
        return;
    if (o->nmimes == o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 4;
        char **p = realloc(o->mimes, cap * sizeof(*p));
        if (!p)
            abort();
        o->mimes = p;
        o->cap = cap;
    }
    o->mimes[o->nmimes++] = xstrdup0(mime);
}

static int mime_is_playlist(const char *mime)
{
    return strcasecmp(mime, "audio/x-mpegurl") == 0 ||
           strcasecmp(mime, "audio/mpegurl") == 0 ||
           strcasecmp(mime, "application/x-mpegurl") == 0 ||
           strcasecmp(mime, "application/vnd.apple.mpegurl") == 0 ||
           strcasecmp(mime, "text/x-mpegurl") == 0;
}

static const char *offer_find_text_plain(const Offer *o)
{
    for (size_t i = 0; i < o->nmimes; i++) {
        if (strncasecmp(o->mimes[i], "text/plain", 10) == 0)
            return o->mimes[i];
    }
    for (size_t i = 0; i < o->nmimes; i++) {
        if (strcasecmp(o->mimes[i], "UTF8_STRING") == 0)
            return o->mimes[i];
    }
    return NULL;
}

static const char *offer_find_playlist(const Offer *o)
{
    for (size_t i = 0; i < o->nmimes; i++) {
        if (mime_is_playlist(o->mimes[i]))
            return o->mimes[i];
    }
    return NULL;
}

static const char *choose_dnd_mime(const Offer *o)
{
    for (size_t i = 0; i < o->nmimes; i++) {
        if (strcasecmp(o->mimes[i], "text/uri-list") == 0)
            return o->mimes[i];
    }
    const char *text = offer_find_text_plain(o);
    if (text)
        return text;
    return offer_find_playlist(o);
}

static const char *choose_paste_mime(const Offer *o)
{
    for (size_t i = 0; i < o->nmimes; i++) {
        if (strcasecmp(o->mimes[i], "text/uri-list") == 0)
            return o->mimes[i];
    }
    const char *text = offer_find_text_plain(o);
    if (text)
        return text;
    return offer_find_playlist(o);
}

static void offer_handle_mime(void *data, struct wl_data_offer *offer, const char *mime)
{
    Offer *o = data;
    (void)offer;
    offer_add_mime(o, mime);
}

static void offer_handle_source_actions(void *data, struct wl_data_offer *offer,
                                        uint32_t actions)
{
    (void)data;
    (void)offer;
    (void)actions;
}

static void offer_handle_action(void *data, struct wl_data_offer *offer, uint32_t action)
{
    (void)data;
    (void)offer;
    (void)action;
}

static const struct wl_data_offer_listener data_offer_listener = {
    .offer = offer_handle_mime,
    .source_actions = offer_handle_source_actions,
    .action = offer_handle_action,
};

static void paste_state_cancel(PasteState *st)
{
    if (!st)
        return;
    if (st->fd >= 0)
        close(st->fd);
    st->fd = -1;
    free(st->data);
    st->data = NULL;
    st->len = 0;
    st->cap = 0;
    free(st->mime);
    st->mime = NULL;
}

static void paste_state_begin(PasteState *st, int fd, const char *mime)
{
    st->fd = fd;
    st->mime = xstrdup0(mime ? mime : "");
    st->cap = 4096;
    st->data = malloc(st->cap);
    if (!st->data)
        abort();
    st->data[0] = '\0';
    st->len = 0;
}

/* Returns 1 once EOF/error/max size is reached and data is complete. */
static int paste_state_read(PasteState *st, size_t max_size)
{
    if (!st || st->fd < 0)
        return 0;
    int done = 0;
    for (;;) {
        if (st->len + 2 > st->cap) {
            if (st->len >= max_size) {
                done = 1;
                break;
            }
            size_t ncap = st->cap * 2;
            if (ncap > max_size + 1)
                ncap = max_size + 1;
            char *n = realloc(st->data, ncap);
            if (!n)
                abort();
            st->data = n;
            st->cap = ncap;
        }
        ssize_t n = read(st->fd, st->data + st->len, st->cap - st->len - 1);
        if (n > 0) {
            st->len += (size_t)n;
            continue;
        }
        if (n == 0) {
            done = 1;
            break;
        }
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            break;
        done = 1;
        break;
    }
    if (done && st->data)
        st->data[st->len] = '\0';
    return done;
}

/* --- shm buffers --- */

static void buffer_handle_release(void *data, struct wl_buffer *buffer)
{
    ShmBuffer *b = data;
    (void)buffer;
    b->busy = 0;
    WlWindow *w = b->win;
    if (w->frame_waiting) {
        w->frame_waiting = 0;
        if (w->ready && w->cb.on_redraw)
            w->cb.on_redraw(w->cb.userdata);
    }
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_handle_release,
};

static void buffer_destroy(ShmBuffer *b)
{
    if (!b)
        return;
    if (b->buffer)
        wl_buffer_destroy(b->buffer);
    if (b->data && b->data != MAP_FAILED)
        munmap(b->data, b->size);
    free(b);
}

static ShmBuffer *buffer_create(WlWindow *w, int width, int height)
{
    size_t stride = (size_t)width * 4;
    size_t size = stride * (size_t)height;
    int fd = memfd_create("ulisten-shm", MFD_CLOEXEC);
    if (fd < 0)
        return NULL;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return NULL;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(w->shm, fd, (int32_t)size);
    struct wl_buffer *buffer =
        wl_shm_pool_create_buffer(pool, 0, width, height, (int32_t)stride,
                                  WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!buffer) {
        munmap(data, size);
        return NULL;
    }
    ShmBuffer *b = calloc(1, sizeof(*b));
    if (!b)
        abort();
    b->win = w;
    b->buffer = buffer;
    b->data = data;
    b->size = size;
    b->width = width;
    b->height = height;
    b->busy = 0;
    wl_buffer_add_listener(buffer, &buffer_listener, b);
    return b;
}

static ShmBuffer *buffer_acquire(WlWindow *w, int width, int height)
{
    /* Reuse an idle matching buffer. */
    for (ShmBuffer *b = w->buffers; b; b = b->next) {
        if (!b->busy && b->width == width && b->height == height)
            return b;
    }
    /* Drop idle buffers of the wrong size. */
    ShmBuffer **pp = &w->buffers;
    while (*pp) {
        ShmBuffer *b = *pp;
        if (!b->busy && (b->width != width || b->height != height)) {
            *pp = b->next;
            w->nbufs--;
            buffer_destroy(b);
        } else {
            pp = &b->next;
        }
    }
    if (w->nbufs >= 4) {
        w->frame_waiting = 1;
        return NULL;
    }
    ShmBuffer *nb = buffer_create(w, width, height);
    if (!nb) {
        w->frame_waiting = 1;
        return NULL;
    }
    nb->next = w->buffers;
    w->buffers = nb;
    w->nbufs++;
    return nb;
}

/* --- xdg-shell --- */

static void wm_base_ping(void *data, struct xdg_wm_base *base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = wm_base_ping,
};

static void xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
    WlWindow *w = data;
    xdg_surface_ack_configure(surface, serial);
    int new_w = w->width;
    int new_h = w->height;
    if (w->pending_width > 0 && w->pending_height > 0) {
        new_w = w->pending_width;
        new_h = w->pending_height;
    }
    w->pending_width = 0;
    w->pending_height = 0;
    int changed = (new_w != w->width || new_h != w->height);
    w->width = new_w;
    w->height = new_h;
    int first = !w->configured;
    w->configured = 1;
    if (changed && w->ready && w->cb.on_resize)
        w->cb.on_resize(w->cb.userdata, w->width, w->height);
    if ((first || changed) && w->ready && w->cb.on_redraw)
        w->cb.on_redraw(w->cb.userdata);
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

static void toplevel_configure(void *data, struct xdg_toplevel *toplevel,
                               int32_t width, int32_t height,
                               struct wl_array *states)
{
    WlWindow *w = data;
    (void)toplevel;
    (void)states;
    if (width > 0 && height > 0) {
        w->pending_width = width;
        w->pending_height = height;
    }
}

static void toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
    WlWindow *w = data;
    (void)toplevel;
    w->closed = 1;
    if (w->ready && w->cb.on_close)
        w->cb.on_close(w->cb.userdata);
}

static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_configure,
    .close = toplevel_close,
};

static void toplevel_icon_size(void *data,
                               struct xdg_toplevel_icon_manager_v1 *manager,
                               int32_t size)
{
    (void)data;
    (void)manager;
    (void)size;
}

static void toplevel_icon_done(void *data,
                               struct xdg_toplevel_icon_manager_v1 *manager)
{
    (void)data;
    (void)manager;
}

static const struct xdg_toplevel_icon_manager_v1_listener
    toplevel_icon_manager_listener = {
        .icon_size = toplevel_icon_size,
        .done = toplevel_icon_done,
    };

static char *find_icon_path(void)
{
    const char *env = getenv("ULISTEN_ICON");
    if (env && env[0] && access(env, R_OK) == 0)
        return xstrdup0(env);

    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            char path[PATH_MAX + 128];
            snprintf(path, sizeof(path),
                     "%s/../share/icons/hicolor/256x256/apps/ulisten.png", exe);
            if (access(path, R_OK) == 0)
                return xstrdup0(path);
            snprintf(path, sizeof(path),
                     "%s/../share/icons/hicolor/320x320/apps/ulisten.png", exe);
            if (access(path, R_OK) == 0)
                return xstrdup0(path);
            snprintf(path, sizeof(path), "%s/../assets/ulisten.png", exe);
            if (access(path, R_OK) == 0)
                return xstrdup0(path);
        }
    }
    if (access("assets/ulisten.png", R_OK) == 0)
        return xstrdup0("assets/ulisten.png");
    return NULL;
}

static struct wl_buffer *create_icon_buffer(WlWindow *w, const char *path)
{
    cairo_surface_t *loaded = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(loaded) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(loaded);
        return NULL;
    }
    int width = cairo_image_surface_get_width(loaded);
    int height = cairo_image_surface_get_height(loaded);
    if (width <= 0 || width != height) {
        cairo_surface_destroy(loaded);
        return NULL;
    }
    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        cairo_surface_destroy(loaded);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
    cairo_set_source_surface(cr, loaded, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(loaded);
    cairo_surface_flush(surf);

    int src_stride = cairo_image_surface_get_stride(surf);
    const unsigned char *src = cairo_image_surface_get_data(surf);
    size_t size = (size_t)width * (size_t)height * 4;
    int fd = memfd_create("ulisten-icon", MFD_CLOEXEC);
    if (fd < 0) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        cairo_surface_destroy(surf);
        return NULL;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        cairo_surface_destroy(surf);
        return NULL;
    }
    unsigned char *dst = data;
    for (int y = 0; y < height; y++)
        memcpy(dst + (size_t)y * width * 4, src + (size_t)y * src_stride,
               (size_t)width * 4);
    munmap(data, size);
    cairo_surface_destroy(surf);

    struct wl_shm_pool *pool = wl_shm_create_pool(w->shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(
        pool, 0, width, height, width * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer;
}

/* --- seat / input --- */

static uint32_t get_mods(WlWindow *w)
{
    uint32_t mods = 0;
    if (!w->xkb_state)
        return 0;
    if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_CTRL,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_CTRL;
    if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_SHIFT,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_SHIFT;
    if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_ALT,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_ALT;
    if (xkb_state_mod_name_is_active(w->xkb_state, XKB_MOD_NAME_LOGO,
                                     XKB_STATE_MODS_EFFECTIVE) > 0)
        mods |= WL_MOD_SUPER;
    return mods;
}

static void stop_repeat(WlWindow *w)
{
    w->repeat_active = 0;
}

static void keyboard_keymap(void *data, struct wl_keyboard *kb, uint32_t format,
                            int32_t fd, uint32_t size)
{
    WlWindow *w = data;
    (void)kb;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
        close(fd);
        return;
    }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return;
    }
    struct xkb_keymap *keymap = xkb_keymap_new_from_string(
        w->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    close(fd);
    if (!keymap)
        return;
    struct xkb_state *state = xkb_state_new(keymap);
    if (!state) {
        xkb_keymap_unref(keymap);
        return;
    }
    if (w->xkb_state)
        xkb_state_unref(w->xkb_state);
    if (w->xkb_keymap)
        xkb_keymap_unref(w->xkb_keymap);
    w->xkb_keymap = keymap;
    w->xkb_state = state;
}

static void keyboard_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys)
{
    WlWindow *w = data;
    (void)kb;
    (void)surface;
    (void)keys;
    w->last_serial = serial;
}

static void keyboard_leave(void *data, struct wl_keyboard *kb, uint32_t serial,
                           struct wl_surface *surface)
{
    WlWindow *w = data;
    (void)kb;
    (void)surface;
    (void)serial;
    stop_repeat(w);
}

static void keyboard_key(void *data, struct wl_keyboard *kb, uint32_t serial,
                         uint32_t time, uint32_t key, uint32_t state)
{
    WlWindow *w = data;
    (void)kb;
    (void)time;
    w->last_serial = serial;
    int pressed = state == WL_KEYBOARD_KEY_STATE_PRESSED;
    uint32_t keysym = 0;
    char utf8[32] = "";
    uint32_t mods = get_mods(w);
    if (w->xkb_state) {
        xkb_keysym_t sym = xkb_state_key_get_one_sym(w->xkb_state, key + 8);
        keysym = (uint32_t)sym;
        xkb_state_key_get_utf8(w->xkb_state, key + 8, utf8, sizeof(utf8));
    }
    if (pressed) {
        if (w->ready && w->cb.on_key)
            w->cb.on_key(w->cb.userdata, keysym, utf8, mods, 1);
        w->repeat_active = 1;
        w->repeat_key = key;
        w->repeat_keysym = keysym;
        snprintf(w->repeat_utf8, sizeof(w->repeat_utf8), "%s", utf8);
        w->repeat_mods = mods;
        w->repeat_first = 1;
        int delay = w->repeat_delay > 0 ? w->repeat_delay : 500;
        w->repeat_next_ms = now_ms() + delay;
    } else {
        if (w->repeat_active && w->repeat_key == key)
            stop_repeat(w);
        if (w->ready && w->cb.on_key)
            w->cb.on_key(w->cb.userdata, keysym, utf8, mods, 0);
    }
}

static void keyboard_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                               uint32_t dep, uint32_t lat, uint32_t lock,
                               uint32_t group)
{
    WlWindow *w = data;
    (void)kb;
    w->last_serial = serial;
    if (w->xkb_state)
        xkb_state_update_mask(w->xkb_state, dep, lat, lock, 0, 0, group);
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *kb, int32_t rate,
                                 int32_t delay)
{
    WlWindow *w = data;
    (void)kb;
    w->repeat_rate = rate;
    w->repeat_delay = delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy)
{
    WlWindow *w = data;
    (void)pointer;
    (void)surface;
    w->last_serial = serial;
    w->pointer_x = wl_fixed_to_double(sx);
    w->pointer_y = wl_fixed_to_double(sy);
    if (w->ready && w->cb.on_pointer_motion)
        w->cb.on_pointer_motion(w->cb.userdata, w->pointer_x, w->pointer_y);
}

static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                          struct wl_surface *surface)
{
    WlWindow *w = data;
    (void)pointer;
    (void)surface;
    (void)serial;
    if (w->ready && w->cb.on_pointer_leave)
        w->cb.on_pointer_leave(w->cb.userdata);
}

static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time,
                           wl_fixed_t sx, wl_fixed_t sy)
{
    WlWindow *w = data;
    (void)pointer;
    (void)time;
    w->pointer_x = wl_fixed_to_double(sx);
    w->pointer_y = wl_fixed_to_double(sy);
    if (w->ready && w->cb.on_pointer_motion)
        w->cb.on_pointer_motion(w->cb.userdata, w->pointer_x, w->pointer_y);
}

static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial,
                           uint32_t time, uint32_t button, uint32_t state)
{
    WlWindow *w = data;
    (void)pointer;
    (void)time;
    w->last_serial = serial;
    if (w->ready && w->cb.on_pointer_button)
        w->cb.on_pointer_button(w->cb.userdata, button,
                                state == WL_POINTER_BUTTON_STATE_PRESSED,
                                w->pointer_x, w->pointer_y);
}

static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time,
                         uint32_t axis, wl_fixed_t value)
{
    WlWindow *w = data;
    (void)pointer;
    (void)time;
    double v = wl_fixed_to_double(value);
    if (w->ready && w->cb.on_pointer_axis) {
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
            w->cb.on_pointer_axis(w->cb.userdata, 0, v);
        else if (axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL)
            w->cb.on_pointer_axis(w->cb.userdata, v, 0);
    }
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
};

/* --- data device / clipboard / dnd --- */

static void data_offer_event(void *data, struct wl_data_device *dd,
                             struct wl_data_offer *offer)
{
    (void)dd;
    WlWindow *w = data;
    Offer *o = calloc(1, sizeof(*o));
    if (!o)
        abort();
    o->win = w;
    o->offer = offer;
    wl_data_offer_add_listener(offer, &data_offer_listener, o);
    if (w->pending_offer)
        offer_destroy(w, w->pending_offer);
    o->next = w->offers;
    w->offers = o;
    w->pending_offer = o;
}

static void device_enter(void *data, struct wl_data_device *dd, uint32_t serial,
                         struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
                         struct wl_data_offer *id)
{
    (void)dd;
    (void)surface;
    WlWindow *w = data;
    w->pointer_x = wl_fixed_to_double(x);
    w->pointer_y = wl_fixed_to_double(y);
    Offer *o = offer_find(w, id);
    if (!o)
        return;
    if (w->pending_offer == o)
        w->pending_offer = NULL;
    if (w->dnd_offer && w->dnd_offer != o)
        offer_destroy(w, w->dnd_offer);
    w->dnd_offer = o;
    free(w->dnd_mime);
    const char *mime = choose_dnd_mime(o);
    w->dnd_mime = mime ? xstrdup0(mime) : NULL;
    if (mime) {
        if (wl_data_offer_get_version(o->offer) >= 3) {
            wl_data_offer_set_actions(o->offer,
                                      WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
                                      WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        }
        wl_data_offer_accept(o->offer, serial, mime);
    }
}

static void device_leave(void *data, struct wl_data_device *dd)
{
    (void)dd;
    WlWindow *w = data;
    if (w->dnd_offer)
        offer_destroy(w, w->dnd_offer);
}

static void device_motion(void *data, struct wl_data_device *dd, uint32_t time,
                          wl_fixed_t x, wl_fixed_t y)
{
    (void)dd;
    (void)time;
    WlWindow *w = data;
    w->pointer_x = wl_fixed_to_double(x);
    w->pointer_y = wl_fixed_to_double(y);
}

static void device_drop(void *data, struct wl_data_device *dd)
{
    (void)dd;
    WlWindow *w = data;
    Offer *o = w->dnd_offer;
    if (!o)
        return;
    w->dnd_offer = NULL;
    char *mime = w->dnd_mime;
    w->dnd_mime = NULL;
    if (!mime) {
        offer_destroy(w, o);
        return;
    }

    /* A new drop supersedes any unfinished previous one. */
    if (w->drop.fd >= 0)
        paste_state_cancel(&w->drop);
    if (w->drop_offer) {
        offer_destroy(w, w->drop_offer);
        w->drop_offer = NULL;
    }

    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) {
        offer_destroy(w, o);
        free(mime);
        return;
    }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    wl_data_offer_receive(o->offer, mime, fds[1]);
    close(fds[1]);
    wl_display_flush(w->display);
    paste_state_begin(&w->drop, fds[0], mime);
    free(mime);
    w->drop_offer = o;
}

static void device_selection(void *data, struct wl_data_device *dd,
                             struct wl_data_offer *id)
{
    (void)dd;
    WlWindow *w = data;
    if (!id) {
        if (w->selection_offer)
            offer_destroy(w, w->selection_offer);
        if (!w->selection_is_ours && w->ready && w->cb.on_selection_changed)
            w->cb.on_selection_changed(w->cb.userdata);
        return;
    }
    Offer *o = offer_find(w, id);
    if (!o)
        return;
    if (w->pending_offer == o)
        w->pending_offer = NULL;
    if (w->selection_offer && w->selection_offer != o)
        offer_destroy(w, w->selection_offer);
    w->selection_offer = o;
    if (!w->selection_is_ours && w->ready && w->cb.on_selection_changed)
        w->cb.on_selection_changed(w->cb.userdata);
}

static const struct wl_data_device_listener data_device_listener = {
    .data_offer = data_offer_event,
    .enter = device_enter,
    .leave = device_leave,
    .motion = device_motion,
    .drop = device_drop,
    .selection = device_selection,
};

static void source_target(void *data, struct wl_data_source *src, const char *mime)
{
    (void)data;
    (void)src;
    (void)mime;
}

static void source_send(void *data, struct wl_data_source *src, const char *mime,
                        int32_t fd)
{
    (void)src;
    (void)mime;
    WlWindow *w = data;
    size_t off = 0;
    while (off < w->selection_len) {
        ssize_t n = write(fd, w->selection_text + off, w->selection_len - off);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    close(fd);
}

static void source_cancelled(void *data, struct wl_data_source *src)
{
    WlWindow *w = data;
    if (w->data_source == src) {
        w->data_source = NULL;
        w->selection_is_ours = 0;
        free(w->selection_text);
        w->selection_text = NULL;
        w->selection_len = 0;
    }
    wl_data_source_destroy(src);
}

static const struct wl_data_source_listener data_source_listener = {
    .target = source_target,
    .send = source_send,
    .cancelled = source_cancelled,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    WlWindow *w = data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !w->keyboard) {
        w->keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(w->keyboard, &keyboard_listener, w);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && w->keyboard) {
        wl_keyboard_destroy(w->keyboard);
        w->keyboard = NULL;
        stop_repeat(w);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !w->pointer) {
        w->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(w->pointer, &pointer_listener, w);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && w->pointer) {
        wl_pointer_destroy(w->pointer);
        w->pointer = NULL;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name)
{
    (void)data;
    (void)seat;
    (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

static void registry_global(void *data, struct wl_registry *registry, uint32_t name,
                            const char *iface, uint32_t version)
{
    WlWindow *w = data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t v = version < 4 ? version : 4;
        w->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, v);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        w->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0) {
        uint32_t v = version < 4 ? version : 4;
        w->seat = wl_registry_bind(registry, name, &wl_seat_interface, v);
        w->seat_name = name;
        w->has_seat_name = 1;
        wl_seat_add_listener(w->seat, &seat_listener, w);
    } else if (strcmp(iface, wl_data_device_manager_interface.name) == 0) {
        uint32_t v = version < 3 ? version : 3;
        w->ddm = wl_registry_bind(registry, name, &wl_data_device_manager_interface, v);
    } else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        uint32_t v = version < 2 ? version : 2;
        w->wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, v);
        xdg_wm_base_add_listener(w->wm_base, &wm_base_listener, w);
    } else if (strcmp(iface, xdg_toplevel_icon_manager_v1_interface.name) == 0) {
        w->toplevel_icon_manager = wl_registry_bind(
            registry, name, &xdg_toplevel_icon_manager_v1_interface, 1);
        xdg_toplevel_icon_manager_v1_add_listener(
            w->toplevel_icon_manager, &toplevel_icon_manager_listener, w);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry,
                                   uint32_t name)
{
    (void)registry;
    WlWindow *w = data;
    if (w->has_seat_name && w->seat_name == name) {
        if (w->keyboard) {
            wl_keyboard_destroy(w->keyboard);
            w->keyboard = NULL;
        }
        if (w->pointer) {
            wl_pointer_destroy(w->pointer);
            w->pointer = NULL;
        }
        stop_repeat(w);
    }
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* --- public API --- */

WlWindow *wl_window_new(const WlCallbacks *callbacks)
{
    WlWindow *w = calloc(1, sizeof(*w));
    if (!w)
        abort();
    if (callbacks)
        w->cb = *callbacks;
    w->width = 960;
    w->height = 640;
    w->paste.fd = -1;
    w->paste.mime = NULL;
    w->drop.fd = -1;
    w->drop.mime = NULL;
    w->repeat_rate = 25;
    w->repeat_delay = 600;

    w->display = wl_display_connect(NULL);
    if (!w->display) {
        fprintf(stderr, "ulisten: failed to connect to Wayland display\n");
        free(w);
        return NULL;
    }
    w->registry = wl_display_get_registry(w->display);
    wl_registry_add_listener(w->registry, &registry_listener, w);
    if (wl_display_roundtrip(w->display) < 0) {
        fprintf(stderr, "ulisten: Wayland roundtrip failed\n");
        wl_window_free(w);
        return NULL;
    }
    if (!w->compositor || !w->shm || !w->wm_base) {
        fprintf(stderr, "ulisten: compositor missing required Wayland globals\n");
        wl_window_free(w);
        return NULL;
    }

    w->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (w->seat && w->ddm) {
        w->data_device = wl_data_device_manager_get_data_device(w->ddm, w->seat);
        if (w->data_device)
            wl_data_device_add_listener(w->data_device, &data_device_listener, w);
    }

    w->surface = wl_compositor_create_surface(w->compositor);
    w->xdg_surface = xdg_wm_base_get_xdg_surface(w->wm_base, w->surface);
    xdg_surface_add_listener(w->xdg_surface, &xdg_surface_listener, w);
    w->xdg_toplevel = xdg_surface_get_toplevel(w->xdg_surface);
    xdg_toplevel_add_listener(w->xdg_toplevel, &toplevel_listener, w);
    xdg_toplevel_set_title(w->xdg_toplevel, "ulisten");
    xdg_toplevel_set_app_id(w->xdg_toplevel, "ulisten");
    if (w->toplevel_icon_manager) {
        struct xdg_toplevel_icon_v1 *icon =
            xdg_toplevel_icon_manager_v1_create_icon(w->toplevel_icon_manager);
        xdg_toplevel_icon_v1_set_name(icon, "ulisten");
        char *icon_path = find_icon_path();
        if (icon_path) {
            struct wl_buffer *buf = create_icon_buffer(w, icon_path);
            if (buf) {
                xdg_toplevel_icon_v1_add_buffer(icon, buf, 1);
                w->toplevel_icon_buffer = buf;
            }
            free(icon_path);
        }
        xdg_toplevel_icon_manager_v1_set_icon(w->toplevel_icon_manager,
                                              w->xdg_toplevel, icon);
        w->toplevel_icon = icon;
    }
    wl_surface_commit(w->surface);

    if (wl_display_roundtrip(w->display) < 0) {
        wl_window_free(w);
        return NULL;
    }
    w->ready = 1;
    return w;
}

void wl_window_free(WlWindow *w)
{
    if (!w)
        return;
    if (w->data_source) {
        wl_data_source_destroy(w->data_source);
        w->data_source = NULL;
    }
    while (w->offers) {
        Offer *o = w->offers;
        w->offers = o->next;
        if (o->offer)
            wl_data_offer_destroy(o->offer);
        for (size_t i = 0; i < o->nmimes; i++)
            free(o->mimes[i]);
        free(o->mimes);
        free(o);
    }
    if (w->keyboard)
        wl_keyboard_destroy(w->keyboard);
    if (w->pointer)
        wl_pointer_destroy(w->pointer);
    if (w->data_device)
        wl_data_device_destroy(w->data_device);
    if (w->xdg_toplevel)
        xdg_toplevel_destroy(w->xdg_toplevel);
    if (w->toplevel_icon)
        xdg_toplevel_icon_v1_destroy(w->toplevel_icon);
    if (w->toplevel_icon_buffer)
        wl_buffer_destroy(w->toplevel_icon_buffer);
    if (w->xdg_surface)
        xdg_surface_destroy(w->xdg_surface);
    if (w->surface)
        wl_surface_destroy(w->surface);
    while (w->buffers) {
        ShmBuffer *b = w->buffers;
        w->buffers = b->next;
        buffer_destroy(b);
    }
    if (w->wm_base)
        xdg_wm_base_destroy(w->wm_base);
    if (w->toplevel_icon_manager)
        xdg_toplevel_icon_manager_v1_destroy(w->toplevel_icon_manager);
    if (w->seat)
        wl_seat_destroy(w->seat);
    if (w->ddm)
        wl_data_device_manager_destroy(w->ddm);
    if (w->shm)
        wl_shm_destroy(w->shm);
    if (w->compositor)
        wl_compositor_destroy(w->compositor);
    if (w->registry)
        wl_registry_destroy(w->registry);
    if (w->xkb_state)
        xkb_state_unref(w->xkb_state);
    if (w->xkb_keymap)
        xkb_keymap_unref(w->xkb_keymap);
    if (w->xkb_ctx)
        xkb_context_unref(w->xkb_ctx);
    if (w->display)
        wl_display_disconnect(w->display);

    paste_state_cancel(&w->paste);
    paste_state_cancel(&w->drop);
    free(w->selection_text);
    free(w->dnd_mime);
    free(w);
}

int wl_window_fd(const WlWindow *w)
{
    return w && w->display ? wl_display_get_fd(w->display) : -1;
}

int wl_window_prepare_read(WlWindow *w)
{
    if (!w || !w->display)
        return -1;
    while (wl_display_prepare_read(w->display) != 0) {
        if (wl_display_dispatch_pending(w->display) < 0)
            return -1;
    }
    if (wl_display_flush(w->display) < 0 && errno != EAGAIN) {
        wl_display_cancel_read(w->display);
        return -1;
    }
    return 0;
}

int wl_window_read_events(WlWindow *w)
{
    if (!w || !w->display)
        return -1;
    if (wl_display_read_events(w->display) < 0)
        return -1;
    if (wl_display_dispatch_pending(w->display) < 0)
        return -1;
    return 0;
}

void wl_window_cancel_read(WlWindow *w)
{
    if (w && w->display)
        wl_display_cancel_read(w->display);
}

int wl_window_width(const WlWindow *w)
{
    return w ? w->width : 0;
}

int wl_window_height(const WlWindow *w)
{
    return w ? w->height : 0;
}

cairo_t *wl_window_begin_frame(WlWindow *w, int *width, int *height)
{
    if (!w || !w->surface || w->width <= 0 || w->height <= 0)
        return NULL;
    ShmBuffer *b = buffer_acquire(w, w->width, w->height);
    if (!b)
        return NULL;
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, w->width, w->height, w->width * 4);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
    if (cairo_status(cr) != CAIRO_STATUS_SUCCESS) {
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return NULL;
    }
    w->current = b;
    w->current_surface = surf;
    if (width)
        *width = w->width;
    if (height)
        *height = w->height;
    return cr;
}

void wl_window_end_frame(WlWindow *w, cairo_t *cr)
{
    if (!w || !cr || !w->current)
        return;
    cairo_destroy(cr);
    if (w->current_surface) {
        cairo_surface_destroy(w->current_surface);
        w->current_surface = NULL;
    }
    ShmBuffer *b = w->current;
    w->current = NULL;
    b->busy = 1;
    wl_surface_attach(w->surface, b->buffer, 0, 0);
    wl_surface_damage(w->surface, 0, 0, w->width, w->height);
    wl_surface_commit(w->surface);
}

int wl_window_next_timeout_ms(WlWindow *w)
{
    if (!w || !w->repeat_active)
        return -1;
    int64_t diff = w->repeat_next_ms - now_ms();
    if (diff < 0)
        diff = 0;
    if (diff > 10000)
        diff = 10000;
    return (int)diff;
}

void wl_window_tick(WlWindow *w)
{
    if (!w || !w->repeat_active)
        return;
    int64_t now = now_ms();
    if (now < w->repeat_next_ms)
        return;
    if (w->ready && w->cb.on_key)
        w->cb.on_key(w->cb.userdata, w->repeat_keysym, w->repeat_utf8,
                     w->repeat_mods, 1);
    int interval = 1000 / (w->repeat_rate > 0 ? w->repeat_rate : 25);
    if (interval < 10)
        interval = 10;
    w->repeat_next_ms = now + interval;
}

void wl_window_copy(WlWindow *w, const char *text, size_t len)
{
    if (!w || !w->data_device || !w->ddm)
        return;
    if (w->data_source) {
        wl_data_source_destroy(w->data_source);
        w->data_source = NULL;
    }
    w->selection_is_ours = 0;
    free(w->selection_text);
    w->selection_text = malloc(len + 1);
    if (!w->selection_text)
        abort();
    if (len)
        memcpy(w->selection_text, text, len);
    w->selection_text[len] = '\0';
    w->selection_len = len;

    struct wl_data_source *source = wl_data_device_manager_create_data_source(w->ddm);
    if (!source)
        return;
    wl_data_source_add_listener(source, &data_source_listener, w);
    wl_data_source_offer(source, "text/plain;charset=utf-8");
    wl_data_source_offer(source, "text/plain");
    w->data_source = source;
    w->selection_is_ours = 1;
    wl_data_device_set_selection(w->data_device, source, w->last_serial);
}

static void cancel_paste(WlWindow *w)
{
    paste_state_cancel(&w->paste);
}

int wl_window_paste(WlWindow *w)
{
    if (!w)
        return 0;
    cancel_paste(w);
    if (!w->selection_offer)
        return 0;
    const char *mime = choose_paste_mime(w->selection_offer);
    if (!mime)
        return 0;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) < 0)
        return 0;
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL, 0) | O_NONBLOCK);
    wl_data_offer_receive(w->selection_offer->offer, mime, fds[1]);
    close(fds[1]);
    paste_state_begin(&w->paste, fds[0], mime);
    return 1;
}

int wl_window_paste_fd(const WlWindow *w)
{
    return w ? w->paste.fd : -1;
}

void wl_window_handle_paste_fd(WlWindow *w)
{
    if (!w || w->paste.fd < 0)
        return;
    if (!paste_state_read(&w->paste, MAX_PASTE_SIZE))
        return;
    int fd = w->paste.fd;
    char *data = w->paste.data;
    size_t len = w->paste.len;
    char *mime = w->paste.mime;
    w->paste.fd = -1;
    w->paste.data = NULL;
    w->paste.len = 0;
    w->paste.cap = 0;
    w->paste.mime = NULL;
    close(fd);
    if (w->ready && w->cb.on_paste_data)
        w->cb.on_paste_data(w->cb.userdata, mime ? mime : "", data, len);
    free(mime);
    free(data);
}

int wl_window_drop_fd(const WlWindow *w)
{
    return w ? w->drop.fd : -1;
}

void wl_window_handle_drop_fd(WlWindow *w)
{
    if (!w || w->drop.fd < 0)
        return;
    if (!paste_state_read(&w->drop, MAX_DROP_SIZE))
        return;
    int fd = w->drop.fd;
    char *data = w->drop.data;
    size_t len = w->drop.len;
    char *mime = w->drop.mime;
    w->drop.fd = -1;
    w->drop.data = NULL;
    w->drop.len = 0;
    w->drop.cap = 0;
    w->drop.mime = NULL;
    close(fd);

    Offer *o = w->drop_offer;
    w->drop_offer = NULL;
    if (o) {
        if (o->offer && wl_data_offer_get_version(o->offer) >= 3)
            wl_data_offer_finish(o->offer);
        offer_destroy(w, o);
    }

    if (w->ready && w->cb.on_drop_data)
        w->cb.on_drop_data(w->cb.userdata, mime ? mime : "", data ? data : "", len);
    free(mime);
    free(data);
}
