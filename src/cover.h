#ifndef ULISTEN_COVER_H
#define ULISTEN_COVER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned char *pixels; /* BGRX, width * height * 4 */
    int width;
    int height;
} CoverImage;

/* Fetch cover art from the OpenSubsonic server that owns a /rest/stream URL,
 * asynchronously. Returns a nonzero request id, or 0 if the URL isn't a
 * Subsonic stream URL. Poll results carry the request id; a failed fetch
 * yields a result with pixels == NULL so callers know it finished. */
uint64_t cover_fetch_start(const char *stream_url);
int cover_fetch_poll(uint64_t *request_id, CoverImage *out);
void cover_image_free(CoverImage *img);

#endif
