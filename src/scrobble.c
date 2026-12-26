#include "scrobble.h"

#include <curl/curl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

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

static int key_should_drop(const char *key, size_t len)
{
    static const char *const drop[] = {
        "id",
        "format",
        "maxBitRate",
        "timeOffset",
        "estimateContentLength",
        "submission",
        "time",
        "mediaId",
        "mediaType",
        "positionMs",
        "state",
        "playbackRate",
        "ignoreScrobble",
    };
    for (size_t i = 0; i < sizeof(drop) / sizeof(drop[0]); i++) {
        if (strlen(drop[i]) == len && strncasecmp(key, drop[i], len) == 0)
            return 1;
    }
    return 0;
}

static void append_bytes(char **buf, size_t *len, size_t *cap,
                         const char *data, size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t ncap = *cap ? *cap : 64;
        while (ncap < *len + n + 1)
            ncap *= 2;
        char *p = realloc(*buf, ncap);
        if (!p)
            abort();
        *buf = p;
        *cap = ncap;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = '\0';
}

int playback_report_parse(const char *stream_url, PlaybackReport *out)
{
    if (!out)
        return 0;
    out->base = NULL;
    out->media_id = NULL;
    if (!stream_url)
        return 0;

    const char *query = strchr(stream_url, '?');
    const char *frag = strchr(stream_url, '#');
    if (frag && query && frag < query)
        query = NULL;
    const char *url_end = frag ? frag : stream_url + strlen(stream_url);
    if (!query)
        return 0;

    const char *scheme = strstr(stream_url, "://");
    const char *host_start = scheme ? scheme + 3 : stream_url;
    size_t base_end_len = (size_t)((query < url_end ? query : url_end) - stream_url);
    if (base_end_len <= (size_t)(host_start - stream_url))
        return 0;
    const char *path = memchr(host_start, '/', base_end_len - (size_t)(host_start - stream_url));
    if (!path)
        return 0;

    size_t path_len = (size_t)((query < url_end ? query : url_end) - path);
    char *path_buf = xstrndup0(path, path_len);
    char *match = strstr(path_buf, "/rest/stream");
    if (!match) {
        free(path_buf);
        return 0;
    }
    size_t after_len = strlen(match + strlen("/rest/stream"));
    if (after_len > 0 && match[strlen("/rest/stream")] != '/') {
        free(path_buf);
        return 0;
    }

    const char *id_val = NULL;
    size_t id_len = 0;
    char *keep = NULL;
    size_t keep_len = 0, keep_cap = 0;
    const char *p = query + 1;
    while (p < url_end) {
        const char *amp = memchr(p, '&', (size_t)(url_end - p));
        const char *tok_end = amp ? amp : url_end;
        if (tok_end > p) {
            const char *eq = memchr(p, '=', (size_t)(tok_end - p));
            size_t klen = eq ? (size_t)(eq - p) : (size_t)(tok_end - p);
            if (klen == 2 && strncasecmp(p, "id", 2) == 0 && eq) {
                id_val = eq + 1;
                id_len = (size_t)(tok_end - id_val);
            } else if (!key_should_drop(p, klen)) {
                if (keep_len > 0)
                    append_bytes(&keep, &keep_len, &keep_cap, "&", 1);
                append_bytes(&keep, &keep_len, &keep_cap, p, (size_t)(tok_end - p));
            }
        }
        if (!amp)
            break;
        p = amp + 1;
    }
    if (!id_val || id_len == 0) {
        free(path_buf);
        free(keep);
        return 0;
    }

    size_t prefix_len = (size_t)(match - path_buf);
    size_t base_prefix_len = (size_t)(path - stream_url) + prefix_len;
    const char static_suffix[] = "/rest/reportPlayback";
    char *base = malloc(base_prefix_len + sizeof(static_suffix) + keep_len + 2);
    if (!base)
        abort();
    size_t blen = 0;
    memcpy(base + blen, stream_url, base_prefix_len);
    blen += base_prefix_len;
    memcpy(base + blen, static_suffix, sizeof(static_suffix) - 1);
    blen += sizeof(static_suffix) - 1;
    if (keep_len > 0) {
        base[blen++] = '?';
        memcpy(base + blen, keep, keep_len);
        blen += keep_len;
    }
    base[blen] = '\0';

    out->base = base;
    out->media_id = xstrndup0(id_val, id_len);
    free(path_buf);
    free(keep);
    return 1;
}

void playback_report_free(PlaybackReport *report)
{
    if (!report)
        return;
    free(report->base);
    free(report->media_id);
    report->base = NULL;
    report->media_id = NULL;
}

char *playback_report_make_url(const PlaybackReport *report, double position_sec,
                               const char *state, int ignore_scrobble)
{
    if (!report || !report->base || !report->media_id)
        return NULL;
    if (!(position_sec >= 0))
        position_sec = 0;
    long long pos_ms = (long long)llround(position_sec * 1000.0);
    if (pos_ms < 0)
        pos_ms = 0;
    if (!state || !state[0])
        state = "playing";
    char sep = strchr(report->base, '?') ? '&' : '?';
    char *out = NULL;
    if (asprintf(&out,
                 "%s%cmediaId=%s&mediaType=song&positionMs=%lld&state=%s"
                 "&playbackRate=1.0&ignoreScrobble=%s",
                 report->base, sep, report->media_id, pos_ms, state,
                 ignore_scrobble ? "true" : "false") < 0)
        return NULL;
    return out;
}

static int query_has_key(const char *query, const char *key)
{
    if (!query || !query[0])
        return 0;
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        size_t len = eq ? (size_t)(eq - p) : (size_t)(end - p);
        if (len == klen && strncasecmp(p, key, len) == 0)
            return 1;
        if (!amp)
            break;
        p = amp + 1;
    }
    return 0;
}

char *playback_report_subsonic_url(const PlaybackReport *report,
                                   const char *endpoint,
                                   const char *extra_params)
{
    if (!report || !report->base || !report->media_id || !endpoint)
        return NULL;
    const char *marker = "/rest/reportPlayback";
    const char *m = strstr(report->base, marker);
    if (!m)
        return NULL;
    const char *q = strchr(m + strlen(marker), '?');
    const char *qstr = (q && q == m + strlen(marker)) ? q + 1 : "";
    size_t prefix_len = (size_t)(m - report->base);

    char *out = NULL;
    size_t len = 0, cap = 0;
    append_bytes(&out, &len, &cap, report->base, prefix_len);
    append_bytes(&out, &len, &cap, "/rest/", 6);
    append_bytes(&out, &len, &cap, endpoint, strlen(endpoint));
    int have_query = qstr[0] != '\0';
    if (have_query) {
        append_bytes(&out, &len, &cap, "?", 1);
        append_bytes(&out, &len, &cap, qstr, strlen(qstr));
    }
    append_bytes(&out, &len, &cap, have_query ? "&" : "?", 1);
    append_bytes(&out, &len, &cap, "id=", 3);
    append_bytes(&out, &len, &cap, report->media_id, strlen(report->media_id));
    if (extra_params && extra_params[0]) {
        append_bytes(&out, &len, &cap, "&", 1);
        append_bytes(&out, &len, &cap, extra_params, strlen(extra_params));
    }
    if (!query_has_key(qstr, "f"))
        append_bytes(&out, &len, &cap, "&f=json", 7);
    return out;
}

void playback_report_curl_init(void)
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

static size_t discard_response(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    (void)ptr;
    (void)userdata;
    return size * nmemb;
}

static pthread_mutex_t queue_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queue_cond = PTHREAD_COND_INITIALIZER;
static char **queue_urls;
static size_t queue_head, queue_tail, queue_cap;
static int worker_started;

static void send_one(const char *url)
{
    CURL *curl = curl_easy_init();
    if (!curl)
        return;
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_response);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ulisten/0.1.0");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        fprintf(stderr, "ulisten: reportPlayback failed: %s\n",
                curl_easy_strerror(rc));
    } else {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        if (status < 200 || status >= 300)
            fprintf(stderr, "ulisten: reportPlayback returned HTTP %ld\n",
                    status);
    }
    curl_easy_cleanup(curl);
}

static void *report_worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&queue_mutex);
        while (queue_head == queue_tail)
            pthread_cond_wait(&queue_cond, &queue_mutex);
        char *url = queue_urls[queue_head];
        queue_head++;
        if (queue_head == queue_tail) {
            queue_head = 0;
            queue_tail = 0;
        }
        pthread_mutex_unlock(&queue_mutex);
        send_one(url);
        free(url);
    }
    return NULL;
}

void playback_report_send(const char *url)
{
    if (!url || !url[0])
        return;
    char *copy = xstrdup0(url);
    pthread_mutex_lock(&queue_mutex);
    if (!worker_started) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, report_worker, NULL) == 0) {
            pthread_detach(thread);
            worker_started = 1;
        }
    }
    if (!worker_started) {
        pthread_mutex_unlock(&queue_mutex);
        free(copy);
        return;
    }
    if (queue_tail == queue_cap) {
        if (queue_head > 0) {
            memmove(queue_urls, queue_urls + queue_head,
                    (queue_tail - queue_head) * sizeof(*queue_urls));
            queue_tail -= queue_head;
            queue_head = 0;
        }
        if (queue_tail == queue_cap) {
            size_t ncap = queue_cap ? queue_cap * 2 : 16;
            char **n = realloc(queue_urls, ncap * sizeof(*n));
            if (!n)
                abort();
            queue_urls = n;
            queue_cap = ncap;
        }
    }
    queue_urls[queue_tail++] = copy;
    pthread_cond_signal(&queue_cond);
    pthread_mutex_unlock(&queue_mutex);
}
