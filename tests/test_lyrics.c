#include "lyrics.h"
#include "test.h"

int main(void)
{
    Lyrics l;
    const char *lrc =
        "[ar:Artist]\r\n"
        "[ti:Title]\r\n"
        "[offset:500]\r\n"
        "[00:01.00]First line\r\n"
        "[00:03.250][00:06.5]Repeated line\r\n"
        "[00:05]Last line\r\n";
    CHECK(lyrics_parse_lrc(lrc, &l) == 0);
    CHECK(l.synced == 1);
    CHECK(l.count == 4);
    if (l.count == 4) {
        CHECK(l.lines[0].time_ms == 1500);
        CHECK_STR(l.lines[0].text, "First line");
        CHECK(l.lines[1].time_ms == 3750);
        CHECK_STR(l.lines[1].text, "Repeated line");
        CHECK(l.lines[2].time_ms == 5500);
        CHECK_STR(l.lines[2].text, "Last line");
        CHECK(l.lines[3].time_ms == 7000);
        CHECK_STR(l.lines[3].text, "Repeated line");
    }
    lyrics_free(&l);
    CHECK(lyrics_parse_lrc("[ar:Only metadata]\n", &l) == -1);
    CHECK(l.count == 0);

    const char *subsonic =
        "{\"subsonic-response\":{\"status\":\"ok\",\"version\":\"1.16.1\","
        "\"lyricsList\":{\"structuredLyrics\":["
        "{\"lang\":\"eng\",\"synced\":true,\"offset\":1000,"
        "\"line\":[{\"start\":3000,\"value\":\"Hello\"},"
        "{\"start\":1000,\"value\":\"Intro\"}]},"
        "{\"lang\":\"eng\",\"synced\":false,"
        "\"line\":[{\"value\":\"Plain one\"},{\"value\":\"Plain two\"}]}"
        "]}}}";
    CHECK(lyrics_parse_subsonic_json(subsonic, &l) == 0);
    CHECK(l.synced == 1);
    CHECK(l.count == 2);
    if (l.count == 2) {
        CHECK(l.lines[0].time_ms == 0);
        CHECK_STR(l.lines[0].text, "Intro");
        CHECK(l.lines[1].time_ms == 2000);
        CHECK_STR(l.lines[1].text, "Hello");
    }
    lyrics_free(&l);

    const char *subsonic_plain =
        "{\"subsonic-response\":{\"status\":\"ok\",\"lyricsList\":{"
        "\"structuredLyrics\":[{\"lang\":\"und\",\"synced\":false,"
        "\"line\":[{\"value\":\"A\"},{\"value\":\"B\"}]}]}}}";
    CHECK(lyrics_parse_subsonic_json(subsonic_plain, &l) == 0);
    CHECK(l.synced == 0);
    CHECK(l.count == 2);
    lyrics_free(&l);
    CHECK(lyrics_parse_subsonic_json("{\"subsonic-response\":{\"status\":\"failed\"}}", &l) == -1);

    const char *lrclib =
        "["
        "{\"id\":1,\"duration\":200,\"plainLyrics\":\"Plain A\\nPlain B\","
        "\"syncedLyrics\":\"[00:10.00]Wrong duration\"},"
        "{\"id\":2,\"duration\":100,\"plainLyrics\":\"Plain X\","
        "\"syncedLyrics\":\"[00:01.00]Right duration\"},"
        "{\"id\":3,\"duration\":100,\"plainLyrics\":\"Plain Y\","
        "\"syncedLyrics\":null}"
        "]";
    CHECK(lyrics_parse_lrclib_json(lrclib, 101.0, &l) == 0);
    CHECK(l.synced == 1);
    CHECK(l.count == 1);
    if (l.count == 1) {
        CHECK(l.lines[0].time_ms == 1000);
        CHECK_STR(l.lines[0].text, "Right duration");
        CHECK_STR(l.source, "LRCLIB");
    }
    lyrics_free(&l);

    const char *lrclib_plain =
        "[{\"id\":1,\"duration\":100,\"plainLyrics\":\"Line one\\r\\nLine two\","
        "\"syncedLyrics\":\"\"}]";
    CHECK(lyrics_parse_lrclib_json(lrclib_plain, 100.0, &l) == 0);
    CHECK(l.synced == 0);
    CHECK(l.count == 2);
    if (l.count == 2) {
        CHECK_STR(l.lines[0].text, "Line one");
        CHECK_STR(l.lines[1].text, "Line two");
    }
    lyrics_free(&l);
    CHECK(lyrics_parse_lrclib_json("[]", 100.0, &l) == -1);
    CHECK(lyrics_parse_lrclib_json("not json", 100.0, &l) == -1);

    return test_summary("test_lyrics");
}
