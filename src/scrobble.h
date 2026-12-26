#ifndef ULISTEN_SCROBBLE_H
#define ULISTEN_SCROBBLE_H

typedef struct {
    char *base;     /* /rest/reportPlayback URL with original auth params */
    char *media_id; /* raw URL-escaped id from the /rest/stream URL */
} PlaybackReport;

/* Initialize libcurl once. */
void playback_report_curl_init(void);

/* Parse an OpenSubsonic /rest/stream URL. Returns 1 if the URL can be
 * reported via reportPlayback. */
int playback_report_parse(const char *stream_url, PlaybackReport *out);

void playback_report_free(PlaybackReport *report);

/* Build a reportPlayback URL for one report. Caller owns the result. */
char *playback_report_make_url(const PlaybackReport *report, double position_sec,
                               const char *state, int ignore_scrobble);

/* Send a reportPlayback request asynchronously in a detached thread. */
void playback_report_send(const char *url);

#endif
