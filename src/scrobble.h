#ifndef ULISTEN_SCROBBLE_H
#define ULISTEN_SCROBBLE_H

/* Initialize libcurl (call once before scrobble_send). */
void scrobble_init(void);

/* If stream_url is an OpenSubsonic /rest/stream URL with an id parameter,
 * build now-playing (submission=false) and scrobble (submission=true) URLs
 * using the same auth/query parameters. Returns 1 on success. */
int scrobble_build_urls(const char *stream_url, char **now_playing_url,
                        char **submit_url);

/* Send a scrobble request asynchronously in a detached thread. */
void scrobble_send(const char *url);

#endif
