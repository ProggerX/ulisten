#include "m3u.h"
#include "test.h"

#include <math.h>

static void test_full_playlist(void)
{
    const char *text =
        "\xEF\xBB\xBF#EXTM3U\r\n"
        "#PLAYLIST:Road\r\n"
        "#EXTINF:213,Artist - Song\r\n"
        "#EXTVLCOPT:http-user-agent=MyAgent/1.0\r\n"
        "#EXTVLCOPT:http-referrer=https://ref.example/\r\n"
        "http://stream.example/live.m3u8?token=a%2Cb\r\n"
        "#EXTINF:-1 tvg-id=\"c1\" group-title=\"News, World\",Radio One\r\n"
        "#EXTHTTP:{\"User-Agent\":\"JsonUA\",\"Referer\":\"http://jref/\",\"X-Token\":\"abc\"}\r\n"
        "https://radio.example/stream\r\n"
        "#EXTINF:-1,\r\n"
        "http://host/stream.ts|User-Agent=Pipe%20UA&Referer=http%3A%2F%2Fpipe%2F&X-Custom=val\r\n"
        "#comment\r\n"
        "\r\n"
        "music/local.mp3\r\n"
        "#EXTINF:180.5, - noleft\r\n"
        "/abs/song.ogg\r\n";

    M3uPlaylist *pl = m3u_parse(text, strlen(text));
    CHECK(pl != NULL);
    CHECK_STR(pl->name, "Road");
    CHECK(pl->count == 5);

    if (pl->count == 5) {
        M3uEntry *e = &pl->entries[0];
        CHECK_STR(e->url, "http://stream.example/live.m3u8?token=a%2Cb");
        CHECK_STR(e->title, "Artist - Song");
        CHECK_STR(e->artist, "Artist");
        CHECK_STR(e->name, "Song");
        CHECK(fabs(e->duration - 213.0) < 1e-9);
        CHECK(e->is_stream == 1);
        CHECK(e->line == 5);
        CHECK_STR(e->http_headers, "User-Agent: MyAgent/1.0,Referer: https://ref.example/");

        e = &pl->entries[1];
        CHECK_STR(e->url, "https://radio.example/stream");
        CHECK_STR(e->title, "Radio One");
        CHECK(e->artist == NULL);
        CHECK_STR(e->name, "Radio One");
        CHECK(e->duration == -1.0);
        CHECK(e->is_stream == 1);
        CHECK(e->line == 8);
        CHECK_STR(e->http_headers,
                  "User-Agent: JsonUA,Referer: http://jref/,X-Token: abc");

        e = &pl->entries[2];
        CHECK_STR(e->url, "http://host/stream.ts");
        CHECK_STR(e->title, "stream.ts");
        CHECK(e->is_stream == 1);
        CHECK(e->line == 10);
        CHECK_STR(e->http_headers,
                  "User-Agent: Pipe UA,Referer: http://pipe/,X-Custom: val");

        e = &pl->entries[3];
        CHECK_STR(e->url, "music/local.mp3");
        CHECK_STR(e->title, "local.mp3");
        CHECK_STR(e->name, "local.mp3");
        CHECK(e->artist == NULL);
        CHECK(e->is_stream == 0);
        CHECK(e->line == 13);
        CHECK(e->http_headers == NULL);

        e = &pl->entries[4];
        CHECK_STR(e->url, "/abs/song.ogg");
        CHECK_STR(e->title, "- noleft");
        CHECK_STR(e->name, "- noleft");
        CHECK(e->artist == NULL);
        CHECK(fabs(e->duration - 180.5) < 1e-9);
        CHECK(e->line == 15);
        CHECK(e->is_stream == 0);
    }
    m3u_free(pl);
}

static void test_title_and_urls(void)
{
    const char *text =
        "#EXTINF:10,A, B - C\n"
        "https://example.com/dir/file%20name.mp3?x=1\n"
        "#EXTINF:5,Just Title\n"
        "file:///home/user/song.flac\n"
        "http://example.com/\n"
        "relative/song.ogg?query\n";

    M3uPlaylist *pl = m3u_parse(text, strlen(text));
    CHECK(pl->count == 4);
    if (pl->count == 4) {
        CHECK_STR(pl->entries[0].title, "A, B - C");
        CHECK_STR(pl->entries[0].artist, "A, B");
        CHECK_STR(pl->entries[0].name, "C");
        CHECK_STR(pl->entries[0].url, "https://example.com/dir/file%20name.mp3?x=1");

        CHECK_STR(pl->entries[1].title, "Just Title");
        CHECK(pl->entries[1].artist == NULL);
        CHECK_STR(pl->entries[1].url, "file:///home/user/song.flac");
        CHECK(pl->entries[1].is_stream == 0);

        CHECK_STR(pl->entries[2].title, "example.com");
        CHECK(pl->entries[2].is_stream == 1);

        CHECK_STR(pl->entries[3].url, "relative/song.ogg?query");
        CHECK_STR(pl->entries[3].title, "song.ogg");
        CHECK(pl->entries[3].is_stream == 0);
    }
    m3u_free(pl);
}

static void test_empty(void)
{
    M3uPlaylist *pl = m3u_parse("", 0);
    CHECK(pl != NULL);
    CHECK(pl->count == 0);
    CHECK(pl->name == NULL);
    m3u_free(pl);

    pl = m3u_parse(NULL, 0);
    CHECK(pl != NULL);
    CHECK(pl->count == 0);
    m3u_free(pl);

    pl = m3u_parse("#EXTM3U\n#EXTINF:-1,No URL\n", strlen("#EXTM3U\n#EXTINF:-1,No URL\n"));
    CHECK(pl->count == 0);
    m3u_free(pl);
    m3u_free(NULL);
}

int main(void)
{
    test_full_playlist();
    test_title_and_urls();
    test_empty();
    return test_summary("test_m3u");
}
