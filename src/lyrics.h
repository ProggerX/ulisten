#ifndef ULISTEN_LYRICS_H
#define ULISTEN_LYRICS_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int64_t time_ms;
    char *text;
} LyricLine;

typedef struct {
    LyricLine *lines;
    size_t count;
    int synced;
    char *source;
} Lyrics;

void lyrics_free(Lyrics *lyrics);

/* Parsers return 0 on success and -1 if no usable lyrics were found. */
int lyrics_parse_lrc(const char *text, Lyrics *out);
int lyrics_parse_subsonic_json(const char *json, Lyrics *out);
int lyrics_parse_lrclib_json(const char *json, double duration_sec, Lyrics *out);

/* Start an async fetch (OpenSubsonic getLyricsBySongId first, then LRCLIB).
 * Returns a nonzero request id, or 0 if nothing could be requested. */
uint64_t lyrics_fetch_start(const char *stream_url, const char *title,
                            const char *artist, double duration_sec);

/* Poll for a completed fetch. Returns 1 if a result was returned; caller owns
 * *out and should compare *request_id with its current request. */
int lyrics_fetch_poll(uint64_t *request_id, Lyrics *out);

#endif
