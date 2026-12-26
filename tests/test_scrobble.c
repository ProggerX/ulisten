#include "scrobble.h"
#include "test.h"

int main(void)
{
    PlaybackReport r;

    const char *u1 =
        "https://music.example/rest/stream?u=user&t=token&s=salt&v=1.16.1"
        "&c=ulisten&f=json&id=abc%2F1&format=raw&maxBitRate=320";
    CHECK(playback_report_parse(u1, &r) == 1);
    CHECK_STR(r.base,
              "https://music.example/rest/reportPlayback?u=user&t=token&s=salt"
              "&v=1.16.1&c=ulisten&f=json");
    CHECK_STR(r.media_id, "abc%2F1");
    char *url = playback_report_make_url(&r, 12.3456, "playing", 0);
    CHECK_STR(url,
              "https://music.example/rest/reportPlayback?u=user&t=token&s=salt"
              "&v=1.16.1&c=ulisten&f=json&mediaId=abc%2F1&mediaType=song"
              "&positionMs=12346&state=playing&playbackRate=1.0"
              "&ignoreScrobble=false");
    free(url);
    url = playback_report_make_url(&r, -3, "paused", 1);
    CHECK_STR(url,
              "https://music.example/rest/reportPlayback?u=user&t=token&s=salt"
              "&v=1.16.1&c=ulisten&f=json&mediaId=abc%2F1&mediaType=song"
              "&positionMs=0&state=paused&playbackRate=1.0"
              "&ignoreScrobble=true");
    free(url);
    playback_report_free(&r);

    const char *u2 = "http://host/subsonic/rest/stream?id=s1";
    CHECK(playback_report_parse(u2, &r) == 1);
    CHECK_STR(r.base, "http://host/subsonic/rest/reportPlayback");
    CHECK_STR(r.media_id, "s1");
    url = playback_report_make_url(&r, 1.5, "starting", 0);
    CHECK_STR(url,
              "http://host/subsonic/rest/reportPlayback?mediaId=s1&mediaType=song"
              "&positionMs=1500&state=starting&playbackRate=1.0"
              "&ignoreScrobble=false");
    free(url);
    playback_report_free(&r);

    CHECK(playback_report_parse("https://host/rest/stream", &r) == 0);
    CHECK(r.base == NULL && r.media_id == NULL);
    CHECK(playback_report_parse("https://host/rest/stream?u=u&t=t", &r) == 0);
    CHECK(r.base == NULL && r.media_id == NULL);
    CHECK(playback_report_parse("https://host/rest/streamx?id=1", &r) == 0);
    CHECK(r.base == NULL && r.media_id == NULL);
    CHECK(playback_report_parse("https://host/rest/get?id=1", &r) == 0);
    CHECK(r.base == NULL && r.media_id == NULL);

    const char *u3 = "https://host/rest/stream?id=one&id=two&u=u&state=bogus#frag";
    CHECK(playback_report_parse(u3, &r) == 1);
    CHECK_STR(r.base, "https://host/rest/reportPlayback?u=u");
    CHECK_STR(r.media_id, "two");
    playback_report_free(&r);

    return test_summary("test_scrobble");
}
