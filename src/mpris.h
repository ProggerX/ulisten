#ifndef ULISTEN_MPRIS_H
#define ULISTEN_MPRIS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct Mpris Mpris;

typedef struct {
    const char *playback_status; /* "Playing", "Paused", "Stopped" */
    const char *loop_status;     /* "None", "Playlist", "Track" */
    bool can_play;
    bool can_pause;
    bool can_go_next;
    bool can_go_previous;
    bool can_seek;
    bool has_track;
    int64_t track_id;
    const char *title;
    const char *artist;
    const char *url;
    const char *art_url; /* file:// URI for cover art, or NULL */
    int64_t duration_us; /* -1 if unknown */
    int64_t position_us;
    double volume; /* 0..1 */
} MprisState;

typedef struct {
    void *userdata;
    void (*next)(void *ud);
    void (*previous)(void *ud);
    void (*pause)(void *ud);
    void (*play_pause)(void *ud);
    void (*stop)(void *ud);
    void (*play)(void *ud);
    void (*seek)(void *ud, int64_t offset_us);
    void (*set_position)(void *ud, int64_t position_us);
    void (*open_uri)(void *ud, const char *uri);
    void (*set_volume)(void *ud, double volume);
    void (*set_loop_status)(void *ud, const char *status);
    void (*quit)(void *ud);
    void (*get_state)(void *ud, MprisState *out);
} MprisOps;

Mpris *mpris_new(const MprisOps *ops);
void mpris_free(Mpris *m);
int mpris_fd(const Mpris *m);
void mpris_dispatch(Mpris *m);
void mpris_update(Mpris *m);
void mpris_emit_seeked(Mpris *m, int64_t position_us);

#endif
