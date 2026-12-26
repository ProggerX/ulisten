#ifndef ULISTEN_PLAYER_H
#define ULISTEN_PLAYER_H

#include <stddef.h>

typedef enum {
    PLAYER_STOPPED = 0,
    PLAYER_PLAYING,
    PLAYER_PAUSED,
} PlayerState;

typedef struct Player Player;

typedef struct {
    const char *url;
    const char *http_headers;
} PlayerTrack;

typedef struct {
    void *userdata;
    void (*on_change)(void *userdata);
    /* Called when mpv actually starts/loads a different playlist entry
     * (including automatic gapless transitions). */
    void (*on_track)(void *userdata, int index, const char *url);
} PlayerCallbacks;

Player *player_new(const PlayerCallbacks *callbacks);
void player_free(Player *p);

int player_fd(const Player *p);
void player_poll(Player *p);

/* Fetch the current video/album-art frame as a malloc'd BGRX (Cairo RGB24)
 * image. Returns 0 on success, -1 if there is no embedded image. */
int player_fetch_cover(Player *p, unsigned char **pixels, int *width, int *height);

/* Replace the track list (mirrors mpv's internal playlist). While playing or
 * paused, the current entry keeps playing and the rest of the playlist is
 * updated around it. */
void player_set_playlist(Player *p, const PlayerTrack *tracks, size_t count);

/* Start playback of the given index in the current track list. */
int player_play_index(Player *p, size_t index);

void player_set_pause(Player *p, int paused);
void player_toggle_pause(Player *p);
void player_stop(Player *p);
/* Enable/disable mpv's native playlist and single-entry loops. */
void player_set_loop(Player *p, int repeat_playlist, int repeat_single);
void player_seek_relative(Player *p, double seconds);
void player_seek_absolute(Player *p, double seconds);
void player_set_volume(Player *p, double volume);
double player_volume(const Player *p);

PlayerState player_state(const Player *p);
double player_position(const Player *p);
double player_duration(const Player *p);
int player_playlist_pos(const Player *p);

#endif
