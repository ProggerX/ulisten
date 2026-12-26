#include "lyrics.h"

#include <ctype.h>
#include <curl/curl.h>
#include <json-c/json.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "scrobble.h"

static char *xstrdup0(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

static char *xstrndup0(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (!p)
        abort();
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

void lyrics_free(Lyrics *lyrics)
{
    if (!lyrics)
        return;
    for (size_t i = 0; i < lyrics->count; i++)
        free(lyrics->lines[i].text);
    free(lyrics->lines);
    free(lyrics->source);
    memset(lyrics, 0, sizeof(*lyrics));
}

static void lyrics_add_line(Lyrics *l, int64_t time_ms, const char *text)
{
    LyricLine *n = realloc(l->lines, (l->count + 1) * sizeof(*n));
    if (!n)
        abort();
    l->lines = n;
    l->lines[l->count].time_ms = time_ms;
    l->lines[l->count].text = xstrdup0(text);
    l->count++;
}

static int line_time_cmp(const void *a, const void *b)
{
    const LyricLine *la = a;
    const LyricLine *lb = b;
    if (la->time_ms < lb->time_ms)
        return -1;
    if (la->time_ms > lb->time_ms)
        return 1;
    return 0;
}

static int parse_lrc_timestamp(const char *s, size_t len, int64_t *out_ms)
{
    const char *colon = memchr(s, ':', len);
    if (!colon || colon == s)
        return -1;
    int64_t minutes = 0;
    for (const char *p = s; p < colon; p++) {
        if (!isdigit((unsigned char)*p))
            return -1;
        minutes = minutes * 10 + (*p - '0');
    }
    const char *p = colon + 1;
    const char *end = s + len;
    if (p >= end || !isdigit((unsigned char)*p))
        return -1;
    int64_t seconds = 0;
    int digits = 0;
    while (p < end && isdigit((unsigned char)*p)) {
        seconds = seconds * 10 + (*p - '0');
        p++;
        digits++;
    }
    if (digits == 0)
        return -1;
    int64_t frac_ms = 0;
    if (p < end && (*p == '.' || *p == ':')) {
        p++;
        int fdigits = 0;
        int64_t frac = 0;
        while (p < end && isdigit((unsigned char)*p) && fdigits < 3) {
            frac = frac * 10 + (*p - '0');
            p++;
            fdigits++;
        }
        while (p < end && isdigit((unsigned char)*p))
            p++;
        if (fdigits == 0 || p != end)
            return -1;
        if (fdigits == 1)
            frac *= 100;
        else if (fdigits == 2)
            frac *= 10;
        frac_ms = frac;
    } else if (p != end) {
        return -1;
    }
    *out_ms = (minutes * 60 + seconds) * 1000 + frac_ms;
    return 0;
}

int lyrics_parse_lrc(const char *text, Lyrics *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    if (!text)
        return -1;
    char *copy = xstrdup0(text);
    int64_t offset = 0;
    char *p = copy;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        size_t len = strlen(p);
        while (len > 0 && p[len - 1] == '\r')
            p[--len] = '\0';
        const char *s = p;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s == '[') {
            int64_t times[16];
            int ntimes = 0;
            const char *q = s;
            while (*q == '[') {
                const char *close = strchr(q + 1, ']');
                if (!close)
                    break;
                size_t clen = (size_t)(close - (q + 1));
                const char *content = q + 1;
                int64_t ts = 0;
                if (clen >= 7 && strncasecmp(content, "offset:", 7) == 0) {
                    char tmp[32];
                    size_t n = clen - 7;
                    if (n >= sizeof(tmp))
                        n = sizeof(tmp) - 1;
                    memcpy(tmp, content + 7, n);
                    tmp[n] = '\0';
                    offset = strtoll(tmp, NULL, 10);
                } else if (parse_lrc_timestamp(content, clen, &ts) == 0) {
                    if (ntimes < 16)
                        times[ntimes++] = ts;
                } else {
                    break;
                }
                q = close + 1;
            }
            if (ntimes > 0) {
                const char *lyr = q;
                while (*lyr == ' ')
                    lyr++;
                size_t llen = strlen(lyr);
                while (llen > 0 && lyr[llen - 1] == ' ')
                    llen--;
                char *line_text = xstrndup0(lyr, llen);
                for (int i = 0; i < ntimes; i++)
                    lyrics_add_line(out, times[i], line_text);
                free(line_text);
            }
        }
        p = nl ? nl + 1 : NULL;
    }
    free(copy);
    if (out->count == 0) {
        lyrics_free(out);
        return -1;
    }
    if (offset != 0) {
        for (size_t i = 0; i < out->count; i++)
            out->lines[i].time_ms += offset;
    }
    qsort(out->lines, out->count, sizeof(*out->lines), line_time_cmp);
    out->synced = 1;
    out->source = xstrdup0("LRC");
    return 0;
}

static int parse_plain_lines(const char *text, Lyrics *out, const char *source)
{
    memset(out, 0, sizeof(*out));
    if (!text)
        return -1;
    char *copy = xstrdup0(text);
    char *p = copy;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        size_t len = strlen(p);
        while (len > 0 && p[len - 1] == '\r')
            p[--len] = '\0';
        if (p[0] || (nl && nl[1]))
            lyrics_add_line(out, 0, p);
        p = nl ? nl + 1 : NULL;
    }
    free(copy);
    if (out->count == 0) {
        lyrics_free(out);
        return -1;
    }
    out->synced = 0;
    out->source = xstrdup0(source);
    return 0;
}

static int64_t json_number(json_object *obj, int64_t fallback)
{
    if (!obj)
        return fallback;
    enum json_type type = json_object_get_type(obj);
    if (type == json_type_int)
        return (int64_t)json_object_get_int64(obj);
    if (type == json_type_double)
        return (int64_t)llround(json_object_get_double(obj));
    return fallback;
}

int lyrics_parse_subsonic_json(const char *json, Lyrics *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    if (!json)
        return -1;
    json_object *root = json_tokener_parse(json);
    if (!root)
        return -1;
    json_object *sr = NULL, *status = NULL, *list = NULL, *structured = NULL;
    if (!json_object_object_get_ex(root, "subsonic-response", &sr) || !sr)
        goto fail;
    if (json_object_object_get_ex(sr, "status", &status) && status &&
        strcmp(json_object_get_string(status), "ok") != 0)
        goto fail;
    if (!json_object_object_get_ex(sr, "lyricsList", &list) || !list)
        goto fail;
    if (!json_object_object_get_ex(list, "structuredLyrics", &structured) ||
        !structured || json_object_get_type(structured) != json_type_array)
        goto fail;

    size_t n = json_object_array_length(structured);
    json_object *synced_entry = NULL, *unsynced_entry = NULL;
    for (size_t i = 0; i < n; i++) {
        json_object *entry = json_object_array_get_idx(structured, i);
        if (!entry)
            continue;
        json_object *synced_obj = NULL, *line = NULL;
        int is_synced = 0;
        if (json_object_object_get_ex(entry, "synced", &synced_obj) && synced_obj)
            is_synced = json_object_get_boolean(synced_obj);
        if (!json_object_object_get_ex(entry, "line", &line) || !line ||
            json_object_get_type(line) != json_type_array ||
            json_object_array_length(line) == 0)
            continue;
        if (is_synced && !synced_entry) {
            synced_entry = entry;
            break;
        }
        if (!unsynced_entry)
            unsynced_entry = entry;
    }
    json_object *chosen = synced_entry ? synced_entry : unsynced_entry;
    if (!chosen)
        goto fail;
    int is_synced = synced_entry != NULL;
    int64_t offset = 0;
    json_object *off = NULL;
    if (json_object_object_get_ex(chosen, "offset", &off) && off)
        offset = json_number(off, 0);
    json_object *lines = NULL;
    json_object_object_get_ex(chosen, "line", &lines);
    size_t ln = json_object_array_length(lines);
    for (size_t i = 0; i < ln; i++) {
        json_object *item = json_object_array_get_idx(lines, i);
        if (!item)
            continue;
        json_object *val = NULL;
        if (!json_object_object_get_ex(item, "value", &val) || !val)
            continue;
        const char *text = json_object_get_string(val);
        if (!text)
            continue;
        int64_t t = 0;
        if (is_synced) {
            json_object *start = NULL;
            if (!json_object_object_get_ex(item, "start", &start) || !start)
                continue;
            /* Positive offset means lyrics appear sooner. */
            t = json_number(start, 0) - offset;
        }
        lyrics_add_line(out, t, text);
    }
    json_object_put(root);
    if (out->count == 0) {
        lyrics_free(out);
        return -1;
    }
    if (is_synced)
        qsort(out->lines, out->count, sizeof(*out->lines), line_time_cmp);
    out->synced = is_synced;
    out->source = xstrdup0("OpenSubsonic");
    return 0;

fail:
    json_object_put(root);
    lyrics_free(out);
    return -1;
}

int lyrics_parse_lrclib_json(const char *json, double duration_sec, Lyrics *out)
{
    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    if (!json)
        return -1;
    json_object *root = json_tokener_parse(json);
    if (!root)
        return -1;
    if (json_object_get_type(root) != json_type_array) {
        json_object_put(root);
        return -1;
    }
    size_t n = json_object_array_length(root);
    Lyrics best_synced, best_plain;
    memset(&best_synced, 0, sizeof(best_synced));
    memset(&best_plain, 0, sizeof(best_plain));
    double best_synced_diff = HUGE_VAL;
    double best_plain_diff = HUGE_VAL;

    for (size_t i = 0; i < n; i++) {
        json_object *item = json_object_array_get_idx(root, i);
        if (!item)
            continue;
        double diff = 0;
        json_object *dur = NULL;
        if (duration_sec > 0 &&
            json_object_object_get_ex(item, "duration", &dur) && dur) {
            double d = json_object_get_double(dur);
            if (d > 0)
                diff = fabs(d - duration_sec);
        }
        json_object *synced_lyrics = NULL;
        if (json_object_object_get_ex(item, "syncedLyrics", &synced_lyrics) &&
            synced_lyrics &&
            json_object_get_type(synced_lyrics) == json_type_string) {
            const char *text = json_object_get_string(synced_lyrics);
            if (text && text[0]) {
                Lyrics parsed;
                if (lyrics_parse_lrc(text, &parsed) == 0 && parsed.synced &&
                    parsed.count > 0) {
                    if (diff < best_synced_diff) {
                        best_synced_diff = diff;
                        lyrics_free(&best_synced);
                        best_synced = parsed;
                    } else {
                        lyrics_free(&parsed);
                    }
                } else {
                    lyrics_free(&parsed);
                }
            }
        }
        json_object *plain_lyrics = NULL;
        if (json_object_object_get_ex(item, "plainLyrics", &plain_lyrics) &&
            plain_lyrics &&
            json_object_get_type(plain_lyrics) == json_type_string) {
            const char *text = json_object_get_string(plain_lyrics);
            if (text && text[0] && best_synced.count == 0) {
                Lyrics parsed;
                if (parse_plain_lines(text, &parsed, "LRCLIB") == 0) {
                    if (diff < best_plain_diff) {
                        best_plain_diff = diff;
                        lyrics_free(&best_plain);
                        best_plain = parsed;
                    } else {
                        lyrics_free(&parsed);
                    }
                } else {
                    lyrics_free(&parsed);
                }
            }
        }
    }
    json_object_put(root);
    if (best_synced.count > 0) {
        lyrics_free(&best_plain);
        free(best_synced.source);
        best_synced.source = xstrdup0("LRCLIB");
        *out = best_synced;
        return 0;
    }
    if (best_plain.count > 0) {
        *out = best_plain;
        return 0;
    }
    return -1;
}

/* --- async fetching --- */

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} HttpBuf;

static size_t http_write_cb(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    HttpBuf *buf = userdata;
    size_t n = size * nmemb;
    if (buf->len + n + 1 > buf->cap) {
        size_t cap = buf->cap ? buf->cap : 4096;
        while (cap < buf->len + n + 1)
            cap *= 2;
        char *p = realloc(buf->data, cap);
        if (!p)
            abort();
        buf->data = p;
        buf->cap = cap;
    }
    memcpy(buf->data + buf->len, ptr, n);
    buf->len += n;
    buf->data[buf->len] = '\0';
    return n;
}

static int http_get(const char *url, char **out_body)
{
    *out_body = NULL;
    CURL *curl = curl_easy_init();
    if (!curl)
        return -1;
    HttpBuf buf = { 0 };
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, http_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT,
                     "ulisten/0.1.0 (https://github.com/ProggerX/ulisten)");
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (rc != CURLE_OK || status != 200) {
        free(buf.data);
        return -1;
    }
    if (!buf.data)
        buf.data = xstrdup0("");
    *out_body = buf.data;
    return 0;
}

static char *url_encode(const char *s)
{
    if (!s)
        return xstrdup0("");
    size_t n = strlen(s);
    char *out = malloc(n * 3 + 1);
    if (!out)
        abort();
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out[o++] = (char)c;
        } else {
            static const char hex[] = "0123456789ABCDEF";
            out[o++] = '%';
            out[o++] = hex[c >> 4];
            out[o++] = hex[c & 0xF];
        }
    }
    out[o] = '\0';
    return out;
}

typedef struct {
    uint64_t id;
    char *stream_url;
    char *title;
    char *artist;
    double duration;
} LyricsJob;

typedef struct ResultNode {
    uint64_t id;
    Lyrics lyrics;
    struct ResultNode *next;
} ResultNode;

static pthread_mutex_t result_mutex = PTHREAD_MUTEX_INITIALIZER;
static ResultNode *result_head;
static ResultNode *result_tail;
static uint64_t next_request_id = 1;

static void result_push(uint64_t id, Lyrics *lyrics)
{
    ResultNode *node = calloc(1, sizeof(*node));
    if (!node)
        abort();
    node->id = id;
    node->lyrics = *lyrics;
    memset(lyrics, 0, sizeof(*lyrics));
    pthread_mutex_lock(&result_mutex);
    if (result_tail)
        result_tail->next = node;
    else
        result_head = node;
    result_tail = node;
    pthread_mutex_unlock(&result_mutex);
}

static char *expand_tilde(const char *path)
{
    if (!path)
        return NULL;
    if (path[0] != '~' || (path[1] != '\0' && path[1] != '/'))
        return xstrdup0(path);
    const char *home = getenv("HOME");
    if (!home || !home[0])
        return xstrdup0(path);
    if (path[1] == '\0')
        return xstrdup0(home);
    char *out = NULL;
    if (asprintf(&out, "%s%s", home, path + 1) < 0)
        out = NULL;
    return out;
}

static char *local_path_from_url(const char *url)
{
    if (!url || !url[0])
        return NULL;
    if (strncasecmp(url, "file://", 7) == 0) {
        const char *p = url + 7;
        const char *slash = strchr(p, '/');
        if (!slash)
            return NULL;
        size_t host_len = (size_t)(slash - p);
        if (host_len > 0 && !(host_len == 9 && strncasecmp(p, "localhost", 9) == 0))
            return NULL;
        size_t n = strlen(slash);
        char *out = malloc(n + 1);
        if (!out)
            abort();
        size_t o = 0;
        for (size_t i = 0; i < n; i++) {
            if (slash[i] == '%' && i + 2 < n) {
                int h1 = slash[i + 1], h2 = slash[i + 2];
                int a = h1 >= '0' && h1 <= '9' ? h1 - '0'
                      : h1 >= 'a' && h1 <= 'f' ? h1 - 'a' + 10
                      : h1 >= 'A' && h1 <= 'F' ? h1 - 'A' + 10 : -1;
                int b = h2 >= '0' && h2 <= '9' ? h2 - '0'
                      : h2 >= 'a' && h2 <= 'f' ? h2 - 'a' + 10
                      : h2 >= 'A' && h2 <= 'F' ? h2 - 'A' + 10 : -1;
                if (a >= 0 && b >= 0) {
                    out[o++] = (char)((a << 4) | b);
                    i += 2;
                    continue;
                }
            }
            out[o++] = slash[i];
        }
        out[o] = '\0';
        char *expanded = expand_tilde(out);
        free(out);
        return expanded;
    }
    if (strstr(url, "://"))
        return NULL;
    return expand_tilde(url);
}

static char *read_local_file(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    size_t cap = 4096, len = 0;
    char *buf = malloc(cap);
    if (!buf)
        abort();
    for (;;) {
        if (len + 2048 + 1 > cap) {
            cap *= 2;
            char *n = realloc(buf, cap);
            if (!n)
                abort();
            buf = n;
        }
        size_t n = fread(buf + len, 1, cap - len - 1, fp);
        len += n;
        if (n == 0)
            break;
    }
    fclose(fp);
    buf[len] = '\0';
    return buf;
}

/* Look for a sidecar .lrc file next to a local audio file. */
static int try_local_lrc(const char *url, Lyrics *out)
{
    char *path = local_path_from_url(url);
    if (!path)
        return -1;
    char *slash = strrchr(path, '/');
    char *dot = strrchr(path, '.');
    if (dot && (!slash || dot > slash))
        *dot = '\0';
    char *lrc_path = NULL;
    if (asprintf(&lrc_path, "%s.lrc", path) < 0) {
        free(path);
        return -1;
    }
    free(path);
    if (access(lrc_path, R_OK) != 0) {
        size_t n = strlen(lrc_path);
        if (n >= 4)
            memcpy(lrc_path + n - 4, ".LRC", 4);
        if (access(lrc_path, R_OK) != 0) {
            free(lrc_path);
            return -1;
        }
    }
    char *data = read_local_file(lrc_path);
    free(lrc_path);
    if (!data)
        return -1;
    Lyrics parsed;
    int rc = -1;
    if (lyrics_parse_lrc(data, &parsed) == 0) {
        *out = parsed;
        rc = 0;
    } else if (parse_plain_lines(data, &parsed, "LRC") == 0) {
        *out = parsed;
        rc = 0;
    }
    free(data);
    return rc;
}

static void *lyrics_worker(void *arg)
{
    LyricsJob *job = arg;
    Lyrics best;
    memset(&best, 0, sizeof(best));
    int have_synced = 0;

    if (job->stream_url) {
        Lyrics local;
        if (try_local_lrc(job->stream_url, &local) == 0) {
            best = local;
            if (local.synced)
                have_synced = 1;
        }
    }

    if (job->stream_url) {
        PlaybackReport report;
        if (playback_report_parse(job->stream_url, &report)) {
            char *url = playback_report_subsonic_url(
                &report, "getLyricsBySongId", NULL);
            if (url) {
                char *body = NULL;
                if (http_get(url, &body) == 0) {
                    Lyrics parsed;
                    if (lyrics_parse_subsonic_json(body, &parsed) == 0) {
                        if (parsed.synced && parsed.count > 0) {
                            lyrics_free(&best);
                            best = parsed;
                            have_synced = 1;
                        } else if (best.count == 0) {
                            best = parsed;
                        } else {
                            lyrics_free(&parsed);
                        }
                    }
                    free(body);
                }
                free(url);
            }
            playback_report_free(&report);
        }
    }

    if (!have_synced && job->title && job->title[0]) {
        char *enc_title = url_encode(job->title);
        char *enc_artist = NULL;
        if (job->artist && job->artist[0])
            enc_artist = url_encode(job->artist);
        const char *base = getenv("ULISTEN_LRCLIB_URL");
        if (!base || !base[0])
            base = "https://lrclib.net";
        size_t base_len = strlen(base);
        while (base_len > 0 && base[base_len - 1] == '/')
            base_len--;
        char *url = NULL;
        if (asprintf(&url, "%.*s/api/search?track_name=%s%s%s", (int)base_len,
                     base, enc_title, enc_artist ? "&artist_name=" : "",
                     enc_artist ? enc_artist : "") > 0) {
            char *body = NULL;
            if (http_get(url, &body) == 0) {
                Lyrics parsed;
                if (lyrics_parse_lrclib_json(body, job->duration, &parsed) == 0) {
                    if (parsed.synced && parsed.count > 0) {
                        lyrics_free(&best);
                        best = parsed;
                        have_synced = 1;
                    } else if (best.count == 0) {
                        best = parsed;
                    } else {
                        lyrics_free(&parsed);
                    }
                }
                free(body);
            }
            free(url);
        }
        free(enc_title);
        free(enc_artist);
    }

    result_push(job->id, &best);
    lyrics_free(&best);
    free(job->stream_url);
    free(job->title);
    free(job->artist);
    free(job);
    return NULL;
}

uint64_t lyrics_fetch_start(const char *stream_url, const char *title,
                            const char *artist, double duration_sec)
{
    LyricsJob *job = calloc(1, sizeof(*job));
    if (!job)
        abort();
    pthread_mutex_lock(&result_mutex);
    job->id = next_request_id++;
    pthread_mutex_unlock(&result_mutex);
    job->stream_url = xstrdup0(stream_url);
    job->title = xstrdup0(title);
    job->artist = xstrdup0(artist);
    job->duration = duration_sec;
    uint64_t id = job->id;
    pthread_t thread;
    if (pthread_create(&thread, NULL, lyrics_worker, job) != 0) {
        free(job->stream_url);
        free(job->title);
        free(job->artist);
        free(job);
        return 0;
    }
    pthread_detach(thread);
    return id;
}

int lyrics_fetch_poll(uint64_t *request_id, Lyrics *out)
{
    if (!request_id || !out)
        return 0;
    pthread_mutex_lock(&result_mutex);
    ResultNode *node = result_head;
    if (node) {
        result_head = node->next;
        if (!result_head)
            result_tail = NULL;
    }
    pthread_mutex_unlock(&result_mutex);
    if (!node)
        return 0;
    *request_id = node->id;
    *out = node->lyrics;
    free(node);
    return 1;
}
