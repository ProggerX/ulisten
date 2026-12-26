#include "scrobble.h"
#include "test.h"

int main(void)
{
    char *now = NULL, *sub = NULL;

    const char *u1 =
        "https://music.example/rest/stream?u=user&t=token&s=salt&v=1.16.1"
        "&c=ulisten&f=json&id=abc%2F1&format=raw&maxBitRate=320";
    CHECK(scrobble_build_urls(u1, &now, &sub) == 1);
    CHECK_STR(now,
              "https://music.example/rest/scrobble?u=user&t=token&s=salt"
              "&v=1.16.1&c=ulisten&f=json&id=abc%2F1&submission=false");
    CHECK_STR(sub,
              "https://music.example/rest/scrobble?u=user&t=token&s=salt"
              "&v=1.16.1&c=ulisten&f=json&id=abc%2F1&submission=true");
    free(now);
    free(sub);
    now = sub = NULL;

    const char *u2 = "http://host/subsonic/rest/stream?id=s1&u=u&t=t&s=s&v=1&c=c&f=json";
    CHECK(scrobble_build_urls(u2, &now, &sub) == 1);
    CHECK_STR(now,
              "http://host/subsonic/rest/scrobble?u=u&t=t&s=s&v=1&c=c&f=json"
              "&id=s1&submission=false");
    CHECK_STR(sub,
              "http://host/subsonic/rest/scrobble?u=u&t=t&s=s&v=1&c=c&f=json"
              "&id=s1&submission=true");
    free(now);
    free(sub);
    now = sub = NULL;

    CHECK(scrobble_build_urls("https://host/rest/stream", &now, &sub) == 0);
    CHECK(now == NULL && sub == NULL);
    CHECK(scrobble_build_urls("https://host/rest/stream?u=u&t=t", &now, &sub) == 0);
    CHECK(now == NULL && sub == NULL);
    CHECK(scrobble_build_urls("https://host/rest/streamx?id=1", &now, &sub) == 0);
    CHECK(now == NULL && sub == NULL);
    CHECK(scrobble_build_urls("https://host/rest/get?id=1", &now, &sub) == 0);
    CHECK(now == NULL && sub == NULL);

    const char *u3 = "https://host/rest/stream?id=one&id=two&u=u#frag";
    CHECK(scrobble_build_urls(u3, &now, &sub) == 1);
    CHECK_STR(now, "https://host/rest/scrobble?u=u&id=two&submission=false");
    free(now);
    free(sub);

    return test_summary("test_scrobble");
}
