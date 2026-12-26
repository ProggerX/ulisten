#include "player.h"

#include <fcntl.h>
#include <math.h>
#include <mpv/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

struct Player {
    mpv_handle *mpv;
    int wakeup_pipe[2];
    PlayerCallbacks cb;
    int valid;
    int has_file;
    int paused;
    double time_pos;
    double duration;
    double volume; /* 0..1 */

    PlayerTrack *tracks;
    size_t ntracks;
    int playlist_pos;
    int mpv_playlist_count;
    int mpv_playlist_valid;
};

static char *xstrdup0(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

static void wakeup_cb(void *userdata)
{
    Player *p = userdata;
    char b = 1;
    ssize_t r = write(p->wakeup_pipe[1], &b, 1);
    (void)r;
}

static void notify_change(Player *p)
{
    if (p->cb.on_change)
        p->cb.on_change(p->cb.userdata);
}

static void tracks_free(Player *p)
{
    for (size_t i = 0; i < p->ntracks; i++) {
        free((char *)p->tracks[i].url);
        free((char *)p->tracks[i].http_headers);
    }
    free(p->tracks);
    p->tracks = NULL;
    p->ntracks = 0;
}

static void tracks_replace(Player *p, const PlayerTrack *tracks, size_t count)
{
    tracks_free(p);
    if (count == 0 || !tracks)
        return;
    p->tracks = calloc(count, sizeof(*p->tracks));
    if (!p->tracks)
        abort();
    p->ntracks = count;
    for (size_t i = 0; i < count; i++) {
        p->tracks[i].url = xstrdup0(tracks[i].url);
        p->tracks[i].http_headers =
            tracks[i].http_headers ? xstrdup0(tracks[i].http_headers) : NULL;
    }
}

static int tracks_equal(const Player *p, const PlayerTrack *tracks, size_t count)
{
    if (p->ntracks != count)
        return 0;
    for (size_t i = 0; i < count; i++) {
        const char *a = p->tracks[i].url ? p->tracks[i].url : "";
        const char *b = tracks[i].url ? tracks[i].url : "";
        if (strcmp(a, b) != 0)
            return 0;
        const char *ha = p->tracks[i].http_headers ? p->tracks[i].http_headers : "";
        const char *hb = tracks[i].http_headers ? tracks[i].http_headers : "";
        if (strcmp(ha, hb) != 0)
            return 0;
    }
    return 1;
}

/* Convert our M3U "Name: Value,Name2: Value2" header list into mpv per-file
 * option values. */
static void parse_headers(const char *headers, char **ua, char **referrer,
                          char **extra)
{
    *ua = NULL;
    *referrer = NULL;
    *extra = NULL;
    if (!headers || !headers[0])
        return;
    char *copy = xstrdup0(headers);
    char *save = NULL;
    for (char *item = strtok_r(copy, ",", &save); item;
         item = strtok_r(NULL, ",", &save)) {
        while (*item == ' ')
            item++;
        char *colon = strchr(item, ':');
        if (!colon)
            continue;
        *colon = '\0';
        char *name = item;
        char *val = colon + 1;
        while (*val == ' ')
            val++;
        size_t nlen = strlen(name);
        while (nlen > 0 && name[nlen - 1] == ' ')
            name[--nlen] = '\0';
        if (strcasecmp(name, "User-Agent") == 0) {
            free(*ua);
            *ua = xstrdup0(val);
        } else if (strcasecmp(name, "Referer") == 0 ||
                   strcasecmp(name, "Referrer") == 0) {
            free(*referrer);
            *referrer = xstrdup0(val);
        } else {
            size_t old_len = *extra ? strlen(*extra) : 0;
            size_t need = old_len + (old_len ? 1 : 0) + strlen(name) + 2 +
                          strlen(val) + 1;
            char *n = realloc(*extra, need);
            if (!n)
                abort();
            *extra = n;
            if (old_len) {
                (*extra)[old_len] = ',';
                (*extra)[old_len + 1] = '\0';
            } else {
                (*extra)[0] = '\0';
            }
            strcat(*extra, name);
            strcat(*extra, ": ");
            strcat(*extra, val);
        }
    }
    free(copy);
}

/* loadfile <url> <flags> <index> <options-map> */
static int mpv_loadfile(Player *p, const char *url, const char *flags, int index,
                        const char *headers)
{
    char *ua = NULL, *ref = NULL, *extra = NULL;
    parse_headers(headers, &ua, &ref, &extra);

    mpv_node vals[3];
    char *keys[3];
    int n = 0;
    if (ua && ua[0]) {
        keys[n] = (char *)"user-agent";
        vals[n].format = MPV_FORMAT_STRING;
        vals[n].u.string = ua;
        n++;
    }
    if (ref && ref[0]) {
        keys[n] = (char *)"referrer";
        vals[n].format = MPV_FORMAT_STRING;
        vals[n].u.string = ref;
        n++;
    }
    if (extra && extra[0]) {
        keys[n] = (char *)"http-header-fields";
        vals[n].format = MPV_FORMAT_STRING;
        vals[n].u.string = extra;
        n++;
    }
    mpv_node_list maplist = { .num = n, .values = vals, .keys = keys };
    mpv_node optnode;
    optnode.format = MPV_FORMAT_NODE_MAP;
    optnode.u.list = &maplist;

    mpv_node args[5];
    args[0].format = MPV_FORMAT_STRING;
    args[0].u.string = (char *)"loadfile";
    args[1].format = MPV_FORMAT_STRING;
    args[1].u.string = (char *)url;
    args[2].format = MPV_FORMAT_STRING;
    args[2].u.string = (char *)flags;
    args[3].format = MPV_FORMAT_INT64;
    args[3].u.int64 = index;
    args[4] = optnode;
    mpv_node_list arglist = { .num = 5, .values = args, .keys = NULL };
    mpv_node cmd;
    cmd.format = MPV_FORMAT_NODE_ARRAY;
    cmd.u.list = &arglist;

    int rc = mpv_command_node(p->mpv, &cmd, NULL);
    if (rc < 0)
        fprintf(stderr, "ulisten: loadfile failed for %s: %s\n", url,
                mpv_error_string(rc));
    free(ua);
    free(ref);
    free(extra);
    return rc;
}

static void mpv_playlist_remove(Player *p, int index)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", index);
    const char *cmd[] = { "playlist-remove", buf, NULL };
    mpv_command(p->mpv, cmd);
}

static int mpv_playlist_play_index(Player *p, size_t index)
{
    char buf[32];
    snprintf(buf, sizeof(buf), "%zu", index);
    const char *cmd[] = { "playlist-play-index", buf, NULL };
    return mpv_command(p->mpv, cmd);
}

static void mpv_stop_clear(Player *p)
{
    const char *cmd[] = { "stop", NULL };
    mpv_command(p->mpv, cmd);
    p->mpv_playlist_valid = 0;
    p->mpv_playlist_count = 0;
    p->playlist_pos = -1;
}

Player *player_new(const PlayerCallbacks *callbacks)
{
    Player *p = calloc(1, sizeof(*p));
    if (!p)
        abort();
    if (callbacks)
        p->cb = *callbacks;
    p->volume = 1.0;
    p->duration = -1.0;
    p->playlist_pos = -1;
    p->wakeup_pipe[0] = p->wakeup_pipe[1] = -1;
    if (pipe2(p->wakeup_pipe, O_NONBLOCK | O_CLOEXEC) < 0) {
        free(p);
        return NULL;
    }

    p->mpv = mpv_create();
    if (!p->mpv) {
        close(p->wakeup_pipe[0]);
        close(p->wakeup_pipe[1]);
        free(p);
        return NULL;
    }

    mpv_set_option_string(p->mpv, "terminal", "no");
    mpv_set_option_string(p->mpv, "msg-level", "all=warn");
    mpv_set_option_string(p->mpv, "vo", "null");
    mpv_set_option_string(p->mpv, "audio-display", "embedded-first");
    mpv_set_option_string(p->mpv, "idle", "yes");
    mpv_set_option_string(p->mpv, "keep-open", "no");
    mpv_set_option_string(p->mpv, "force-window", "no");
    mpv_set_option_string(p->mpv, "input-default-bindings", "no");
    mpv_set_option_string(p->mpv, "input-vo-keyboard", "no");
    mpv_set_option_string(p->mpv, "osc", "no");
    mpv_set_option_string(p->mpv, "osd-level", "0");
    mpv_set_option_string(p->mpv, "load-scripts", "no");
    mpv_set_option_string(p->mpv, "audio-client-name", "ulisten");
    /* Gapless playback is delegated to mpv's internal playlist; prefetch
     * opens the next entry (local file or HTTP stream) as soon as the current
     * URL has been fully read/cached. */
    mpv_set_option_string(p->mpv, "gapless-audio", "yes");
    mpv_set_option_string(p->mpv, "prefetch-playlist", "yes");
    mpv_set_option_string(p->mpv, "loop-playlist", "no");
    mpv_set_option_string(p->mpv, "loop-file", "no");
    const char *ao = getenv("ULISTEN_AO");
    if (ao && ao[0])
        mpv_set_option_string(p->mpv, "ao", ao);

    if (mpv_initialize(p->mpv) < 0) {
        mpv_destroy(p->mpv);
        close(p->wakeup_pipe[0]);
        close(p->wakeup_pipe[1]);
        free(p);
        return NULL;
    }
    mpv_set_wakeup_callback(p->mpv, wakeup_cb, p);

    mpv_observe_property(p->mpv, 1, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(p->mpv, 2, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(p->mpv, 3, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(p->mpv, 4, "volume", MPV_FORMAT_DOUBLE);
    mpv_observe_property(p->mpv, 5, "idle-active", MPV_FORMAT_FLAG);
    mpv_observe_property(p->mpv, 6, "playlist-pos", MPV_FORMAT_INT64);
    p->valid = 1;
    return p;
}

void player_free(Player *p)
{
    if (!p)
        return;
    if (p->mpv) {
        mpv_set_wakeup_callback(p->mpv, NULL, NULL);
        mpv_terminate_destroy(p->mpv);
    }
    if (p->wakeup_pipe[0] >= 0)
        close(p->wakeup_pipe[0]);
    if (p->wakeup_pipe[1] >= 0)
        close(p->wakeup_pipe[1]);
    tracks_free(p);
    free(p);
}

int player_fd(const Player *p)
{
    return p && p->valid ? p->wakeup_pipe[0] : -1;
}

static void drain_wakeup(Player *p)
{
    char buf[64];
    while (read(p->wakeup_pipe[0], buf, sizeof(buf)) > 0) {
    }
}

void player_set_playlist(Player *p, const PlayerTrack *tracks, size_t count)
{
    if (!p || !p->valid)
        return;
    if (tracks_equal(p, tracks, count))
        return;

    int active = p->has_file && p->mpv_playlist_valid && p->ntracks > 0 &&
                 p->mpv_playlist_count == (int)p->ntracks;
    int old_cur = -1;
    char *cur_url = NULL;
    if (active) {
        int64_t pos64 = -1;
        if (mpv_get_property(p->mpv, "playlist-pos", MPV_FORMAT_INT64, &pos64) >= 0 &&
            pos64 >= 0 && (size_t)pos64 < p->ntracks) {
            old_cur = (int)pos64;
            p->playlist_pos = old_cur;
            cur_url = xstrdup0(p->tracks[old_cur].url);
        } else {
            active = 0;
        }
    }

    if (active) {
        int new_cur = -1;
        if ((size_t)old_cur < count &&
            strcmp(tracks[old_cur].url, cur_url) == 0) {
            new_cur = old_cur;
        } else {
            for (size_t i = 0; i < count; i++) {
                if (strcmp(tracks[i].url, cur_url) == 0) {
                    new_cur = (int)i;
                    break;
                }
            }
        }
        if (new_cur >= 0) {
            /* Keep the currently playing playlist entry untouched and rebuild
             * the rest of mpv's playlist around it. */
            for (int i = p->mpv_playlist_count - 1; i >= 0; i--) {
                if (i != old_cur)
                    mpv_playlist_remove(p, i);
            }
            for (int i = 0; i < new_cur; i++)
                mpv_loadfile(p, tracks[i].url, "insert-at", i,
                             tracks[i].http_headers);
            for (size_t i = (size_t)new_cur + 1; i < count; i++)
                mpv_loadfile(p, tracks[i].url, "insert-at", (int)i,
                             tracks[i].http_headers);
            tracks_replace(p, tracks, count);
            p->mpv_playlist_count = (int)count;
            p->mpv_playlist_valid = 1;
            p->playlist_pos = new_cur;
            free(cur_url);
            notify_change(p);
            return;
        }
        free(cur_url);
        cur_url = NULL;
    }

    if (p->mpv_playlist_valid || p->mpv_playlist_count > 0)
        mpv_stop_clear(p);
    p->mpv_playlist_valid = 0;
    p->mpv_playlist_count = 0;
    p->playlist_pos = -1;
    tracks_replace(p, tracks, count);
    notify_change(p);
}

int player_play_index(Player *p, size_t index)
{
    if (!p || !p->valid || index >= p->ntracks)
        return -1;

    if (!p->mpv_playlist_valid || !p->has_file ||
        p->mpv_playlist_count != (int)p->ntracks) {
        mpv_stop_clear(p);
        p->has_file = 0;
        p->paused = 0;
        for (size_t i = 0; i < p->ntracks; i++) {
            if (mpv_loadfile(p, p->tracks[i].url, "append", -1,
                             p->tracks[i].http_headers) < 0)
                return -1;
        }
        p->mpv_playlist_count = (int)p->ntracks;
        p->mpv_playlist_valid = 1;
    }

    int pause = 0;
    mpv_set_property(p->mpv, "pause", MPV_FORMAT_FLAG, &pause);
    int rc = mpv_playlist_play_index(p, index);
    if (rc < 0) {
        fprintf(stderr, "ulisten: playlist-play-index failed: %s\n",
                mpv_error_string(rc));
        return -1;
    }
    p->has_file = 1;
    p->paused = 0;
    p->time_pos = 0;
    p->duration = -1.0;
    p->playlist_pos = (int)index;
    notify_change(p);
    return 0;
}

static int cover_find_value(mpv_node_list *list, const char *key, mpv_node **out)
{
    for (int i = 0; i < list->num; i++) {
        if (list->keys && list->keys[i] && strcmp(list->keys[i], key) == 0) {
            *out = &list->values[i];
            return 1;
        }
    }
    return 0;
}

int player_fetch_cover(Player *p, unsigned char **pixels, int *width, int *height)
{
    if (!p || !p->valid || !pixels || !width || !height)
        return -1;
    *pixels = NULL;
    *width = 0;
    *height = 0;

    mpv_node arg;
    arg.format = MPV_FORMAT_STRING;
    arg.u.string = (char *)"screenshot-raw";
    mpv_node_list args = { .num = 1, .values = &arg, .keys = NULL };
    mpv_node cmd;
    cmd.format = MPV_FORMAT_NODE_ARRAY;
    cmd.u.list = &args;
    mpv_node result;
    memset(&result, 0, sizeof(result));
    int rc = mpv_command_node(p->mpv, &cmd, &result);
    if (rc < 0 || result.format != MPV_FORMAT_NODE_MAP || !result.u.list) {
        if (result.format != MPV_FORMAT_NONE)
            mpv_free_node_contents(&result);
        return -1;
    }

    mpv_node *nw = NULL, *nh = NULL, *ns = NULL, *nf = NULL, *nd = NULL;
    cover_find_value(result.u.list, "w", &nw);
    cover_find_value(result.u.list, "h", &nh);
    cover_find_value(result.u.list, "stride", &ns);
    cover_find_value(result.u.list, "format", &nf);
    cover_find_value(result.u.list, "data", &nd);
    if (!nw || !nh || !ns || !nf || !nd ||
        nw->format != MPV_FORMAT_INT64 || nh->format != MPV_FORMAT_INT64 ||
        ns->format != MPV_FORMAT_INT64 || nf->format != MPV_FORMAT_STRING ||
        nd->format != MPV_FORMAT_BYTE_ARRAY || !nd->u.ba || !nd->u.ba->data) {
        mpv_free_node_contents(&result);
        return -1;
    }
    int w = (int)nw->u.int64;
    int h = (int)nh->u.int64;
    int src_stride = (int)ns->u.int64;
    const char *fmt = nf->u.string;
    const unsigned char *src = nd->u.ba->data;
    size_t src_size = nd->u.ba->size;
    if (w <= 0 || h <= 0 || src_stride < w * 4 ||
        (size_t)src_stride * (size_t)h > src_size) {
        mpv_free_node_contents(&result);
        return -1;
    }
    int src_rgb = 0;
    if (strcmp(fmt, "bgr0") == 0 || strcmp(fmt, "bgra") == 0) {
        src_rgb = 0;
    } else if (strcmp(fmt, "rgb0") == 0 || strcmp(fmt, "rgba") == 0) {
        src_rgb = 1;
    } else {
        mpv_free_node_contents(&result);
        return -1;
    }

    unsigned char *out = malloc((size_t)w * (size_t)h * 4);
    if (!out)
        abort();
    for (int y = 0; y < h; y++) {
        const unsigned char *row = src + (size_t)y * (size_t)src_stride;
        unsigned char *dst = out + (size_t)y * (size_t)w * 4;
        if (!src_rgb) {
            memcpy(dst, row, (size_t)w * 4);
            if (strcmp(fmt, "bgra") == 0)
                for (int x = 0; x < w; x++)
                    dst[x * 4 + 3] = 0xFF;
        } else {
            for (int x = 0; x < w; x++) {
                dst[x * 4 + 0] = row[x * 4 + 2];
                dst[x * 4 + 1] = row[x * 4 + 1];
                dst[x * 4 + 2] = row[x * 4 + 0];
                dst[x * 4 + 3] = 0xFF;
            }
        }
    }
    mpv_free_node_contents(&result);
    *pixels = out;
    *width = w;
    *height = h;
    return 0;
}

void player_poll(Player *p)
{
    if (!p || !p->valid)
        return;
    drain_wakeup(p);

    int changed = 0;
    int track_changed = 0;
    int new_track_index = -1;
    for (;;) {
        mpv_event *ev = mpv_wait_event(p->mpv, 0);
        if (!ev || ev->event_id == MPV_EVENT_NONE)
            break;
        switch (ev->event_id) {
        case MPV_EVENT_PROPERTY_CHANGE: {
            mpv_event_property *prop = ev->data;
            if (!prop || !prop->name)
                break;
            if (strcmp(prop->name, "pause") == 0) {
                int paused = 0;
                if (prop->format == MPV_FORMAT_FLAG && prop->data)
                    paused = *(int *)prop->data;
                if (p->paused != paused) {
                    p->paused = paused;
                    changed = 1;
                }
            } else if (strcmp(prop->name, "time-pos") == 0) {
                double v = 0;
                if (prop->format == MPV_FORMAT_DOUBLE && prop->data)
                    v = *(double *)prop->data;
                /* Position updates happen many times per second; the app's
                 * UI tick decides when a redraw is actually needed. */
                p->time_pos = v;
            } else if (strcmp(prop->name, "duration") == 0) {
                double v = -1.0;
                if (prop->format == MPV_FORMAT_DOUBLE && prop->data)
                    v = *(double *)prop->data;
                if (v != p->duration) {
                    p->duration = v;
                    changed = 1;
                }
            } else if (strcmp(prop->name, "volume") == 0) {
                double v = 100.0;
                if (prop->format == MPV_FORMAT_DOUBLE && prop->data)
                    v = *(double *)prop->data;
                v /= 100.0;
                if (v != p->volume) {
                    p->volume = v;
                    changed = 1;
                }
            } else if (strcmp(prop->name, "playlist-pos") == 0) {
                int pos = -1;
                if (prop->format == MPV_FORMAT_INT64 && prop->data)
                    pos = (int)*(int64_t *)prop->data;
                if (p->playlist_pos != pos) {
                    p->playlist_pos = pos;
                    changed = 1;
                }
            } else if (strcmp(prop->name, "idle-active") == 0) {
                int idle = 0;
                if (prop->format == MPV_FORMAT_FLAG && prop->data)
                    idle = *(int *)prop->data;
                if (idle) {
                    if (p->has_file) {
                        p->has_file = 0;
                        p->paused = 0;
                        p->time_pos = 0;
                        p->duration = -1.0;
                        p->playlist_pos = -1;
                        changed = 1;
                    }
                } else if (!p->has_file) {
                    /* A queued idle=true during a playlist rebuild can precede
                     * the idle=false event from the actual play command. */
                    p->has_file = 1;
                    changed = 1;
                }
            }
            break;
        }
        case MPV_EVENT_FILE_LOADED: {
            int64_t pos64 = -1;
            if (mpv_get_property(p->mpv, "playlist-pos", MPV_FORMAT_INT64,
                                 &pos64) >= 0 &&
                pos64 >= 0 && (size_t)pos64 < p->ntracks) {
                p->playlist_pos = (int)pos64;
                new_track_index = (int)pos64;
                track_changed = 1;
            }
            if (!p->has_file) {
                p->has_file = 1;
                changed = 1;
            }
            break;
        }
        case MPV_EVENT_END_FILE: {
            mpv_event_end_file *ef = ev->data;
            if (ef && ef->reason == MPV_END_FILE_REASON_ERROR && ef->error < 0) {
                fprintf(stderr, "ulisten: playback error: %s\n",
                        mpv_error_string(ef->error));
            }
            /* Playlist advancement (and gapless transition) is handled
             * internally by mpv; idle-active signals end of the playlist. */
            break;
        }
        case MPV_EVENT_SHUTDOWN:
            p->valid = 0;
            break;
        default:
            break;
        }
    }

    if (track_changed && new_track_index >= 0 && p->cb.on_track) {
        const char *url = "";
        if ((size_t)new_track_index < p->ntracks && p->tracks[new_track_index].url)
            url = p->tracks[new_track_index].url;
        p->cb.on_track(p->cb.userdata, new_track_index, url);
    }
    if (changed)
        notify_change(p);
}

void player_set_pause(Player *p, int paused)
{
    if (!p || !p->valid || !p->has_file)
        return;
    paused = paused ? 1 : 0;
    mpv_set_property(p->mpv, "pause", MPV_FORMAT_FLAG, &paused);
    if (p->paused != paused) {
        p->paused = paused;
        notify_change(p);
    }
}

void player_toggle_pause(Player *p)
{
    if (!p || !p->valid || !p->has_file)
        return;
    player_set_pause(p, !p->paused);
}

void player_stop(Player *p)
{
    if (!p || !p->valid)
        return;
    const char *cmd[] = { "stop", NULL };
    mpv_command(p->mpv, cmd);
    int had = p->has_file || p->paused || p->time_pos != 0 ||
              p->mpv_playlist_valid || p->mpv_playlist_count > 0;
    p->has_file = 0;
    p->paused = 0;
    p->time_pos = 0;
    p->duration = -1.0;
    p->playlist_pos = -1;
    p->mpv_playlist_valid = 0;
    p->mpv_playlist_count = 0;
    if (had)
        notify_change(p);
}

void player_set_loop(Player *p, int repeat_playlist, int repeat_single)
{
    if (!p || !p->valid)
        return;
    mpv_set_property_string(p->mpv, "loop-playlist",
                            repeat_playlist ? "inf" : "no");
    mpv_set_property_string(p->mpv, "loop-file",
                            repeat_single ? "inf" : "no");
}

void player_seek_relative(Player *p, double seconds)
{
    if (!p || !p->valid || !p->has_file)
        return;
    char buf[64];
    snprintf(buf, sizeof(buf), "%.6f", seconds);
    const char *cmd[] = { "seek", buf, "relative", NULL };
    mpv_command(p->mpv, cmd);
    notify_change(p);
}

void player_seek_absolute(Player *p, double seconds)
{
    if (!p || !p->valid || !p->has_file)
        return;
    if (seconds < 0)
        seconds = 0;
    if (p->duration > 0 && seconds > p->duration)
        seconds = p->duration;
    char buf[64];
    snprintf(buf, sizeof(buf), "%.6f", seconds);
    const char *cmd[] = { "seek", buf, "absolute", NULL };
    mpv_command(p->mpv, cmd);
    p->time_pos = seconds;
    notify_change(p);
}

void player_set_volume(Player *p, double volume)
{
    if (!p || !p->valid)
        return;
    if (volume < 0)
        volume = 0;
    if (volume > 1)
        volume = 1;
    double v = volume * 100.0;
    mpv_set_property(p->mpv, "volume", MPV_FORMAT_DOUBLE, &v);
    if (fabs(p->volume - volume) > 1e-9) {
        p->volume = volume;
        notify_change(p);
    }
}

double player_volume(const Player *p)
{
    return p ? p->volume : 1.0;
}

PlayerState player_state(const Player *p)
{
    if (!p || !p->valid || !p->has_file)
        return PLAYER_STOPPED;
    return p->paused ? PLAYER_PAUSED : PLAYER_PLAYING;
}

double player_position(const Player *p)
{
    return p ? p->time_pos : 0;
}

double player_duration(const Player *p)
{
    return p ? p->duration : -1.0;
}

int player_playlist_pos(const Player *p)
{
    return p ? p->playlist_pos : -1;
}
