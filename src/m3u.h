#ifndef ULISTEN_M3U_H
#define ULISTEN_M3U_H

#include <stddef.h>

typedef struct {
    char *url;          /* local path or stream URL (without |header suffix) */
    char *title;        /* full display title, from #EXTINF or derived from URL */
    char *name;         /* title without "Artist - " prefix */
    char *artist;       /* NULL if title had no " - " separator */
    double duration;    /* seconds, -1 if unknown */
    int is_stream;
    int line;           /* 0-based line number of the URL in the source text */
    char *http_headers; /* value for mpv http-header-fields, or NULL */
} M3uEntry;

typedef struct {
    M3uEntry *entries;
    size_t count;
    char *name; /* from #PLAYLIST:, or NULL */
} M3uPlaylist;

M3uPlaylist *m3u_parse(const char *text, size_t len);
void m3u_free(M3uPlaylist *pl);

#endif
