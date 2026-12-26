#include "m3u.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static char *xstrdup(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

static char *xstrndup(const char *s, size_t n)
{
    char *p = malloc(n + 1);
    if (!p)
        abort();
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static const char *skip_ws(const char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    return s;
}

static char *trim_dup(const char *s, size_t n)
{
    while (n > 0 && isspace((unsigned char)*s)) {
        s++;
        n--;
    }
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        n--;
    return xstrndup(s, n);
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static char *percent_decode(const char *s)
{
    size_t n = strlen(s);
    char *out = malloc(n + 1);
    if (!out)
        abort();
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '%' && i + 2 < n) {
            int h = hexval((unsigned char)s[i + 1]);
            int l = hexval((unsigned char)s[i + 2]);
            if (h >= 0 && l >= 0) {
                out[o++] = (char)((h << 4) | l);
                i += 2;
                continue;
            }
        }
        out[o++] = s[i];
    }
    out[o] = '\0';
    return out;
}

static int is_stream_url(const char *url)
{
    const char *p = strstr(url, "://");
    if (!p || p == url)
        return 0;
    if (!isalpha((unsigned char)url[0]))
        return 0;
    for (const char *q = url + 1; q < p; q++) {
        if (!isalnum((unsigned char)*q) && *q != '+' && *q != '-' && *q != '.')
            return 0;
    }
    size_t scheme_len = (size_t)(p - url);
    if (scheme_len == 4 && strncasecmp(url, "file", 4) == 0)
        return 0;
    return 1;
}

static char *derive_title(const char *url)
{
    const char *start = url;
    const char *scheme = strstr(url, "://");
    if (scheme && scheme != url) {
        start = scheme + 3;
        /* host part for fallback */
    }

    const char *end = url + strlen(url);
    const char *q = memchr(start, '?', (size_t)(end - start));
    if (q)
        end = q;
    const char *hash = memchr(start, '#', (size_t)(end - start));
    if (hash)
        end = hash;

    const char *seg_end = end;
    while (seg_end > start && seg_end[-1] == '/')
        seg_end--;
    const char *base = seg_end;
    while (base > start && base[-1] != '/')
        base--;

    char *raw;
    if (base == seg_end) {
        /* no path segment: use host */
        const char *host_end = base;
        while (host_end > start && host_end[-1] != '/')
            host_end--;
        raw = xstrndup(start, (size_t)(host_end - start));
    } else {
        raw = xstrndup(base, (size_t)(seg_end - base));
    }
    char *decoded = percent_decode(raw);
    free(raw);
    return decoded;
}

typedef struct {
    double duration;
    char *title;
    char *user_agent;
    char *referrer;
    char *extra_headers; /* comma-separated "Name: Value" pairs */
} Pending;

static void pending_reset(Pending *p)
{
    free(p->title);
    free(p->user_agent);
    free(p->referrer);
    free(p->extra_headers);
    memset(p, 0, sizeof(*p));
    p->duration = -1.0;
}

static void append_extra(Pending *p, const char *name, const char *value)
{
    size_t need;
    char *item;
    if (asprintf(&item, "%s: %s", name, value) < 0)
        abort();
    if (!p->extra_headers) {
        p->extra_headers = item;
        return;
    }
    need = strlen(p->extra_headers) + 1 + strlen(item) + 1;
    char *joined = malloc(need);
    if (!joined)
        abort();
    snprintf(joined, need, "%s,%s", p->extra_headers, item);
    free(p->extra_headers);
    free(item);
    p->extra_headers = joined;
}

static void pending_add_header(Pending *p, const char *name, const char *value)
{
    if (strcasecmp(name, "user-agent") == 0 || strcasecmp(name, "user_agent") == 0) {
        free(p->user_agent);
        p->user_agent = xstrdup(value);
    } else if (strcasecmp(name, "referer") == 0 ||
               strcasecmp(name, "referrer") == 0) {
        free(p->referrer);
        p->referrer = xstrdup(value);
    } else {
        append_extra(p, name, value);
    }
}

static char *build_headers(const Pending *p)
{
    int need_ua = p->user_agent && p->user_agent[0];
    int need_ref = p->referrer && p->referrer[0];
    int need_extra = p->extra_headers && p->extra_headers[0];
    if (!need_ua && !need_ref && !need_extra)
        return NULL;

    size_t cap = 64 + (need_ua ? strlen(p->user_agent) + 16 : 0) +
                 (need_ref ? strlen(p->referrer) + 12 : 0) +
                 (need_extra ? strlen(p->extra_headers) + 1 : 0);
    char *out = malloc(cap);
    if (!out)
        abort();
    out[0] = '\0';
    if (need_ua)
        strcat(out, "User-Agent: ");
    if (need_ua)
        strcat(out, p->user_agent);
    if (need_ref) {
        if (out[0])
            strcat(out, ",");
        strcat(out, "Referer: ");
        strcat(out, p->referrer);
    }
    if (need_extra) {
        if (out[0])
            strcat(out, ",");
        strcat(out, p->extra_headers);
    }
    return out;
}

/* Parse the "<duration> [attrs],<title>" part of #EXTINF. */
static void parse_extinf(Pending *p, const char *args)
{
    const char *s = skip_ws(args);
    char *end = NULL;
    double d = strtod(s, &end);
    double duration = -1.0;
    if (end != s && isfinite(d) && d >= 0)
        duration = d;

    const char *comma = NULL;
    int in_quotes = 0;
    for (const char *q = s; *q; q++) {
        if (*q == '"') {
            in_quotes = !in_quotes;
        } else if (*q == ',' && !in_quotes) {
            comma = q;
            break;
        }
    }
    free(p->title);
    p->title = NULL;
    if (comma) {
        char *title = trim_dup(comma + 1, strlen(comma + 1));
        if (title[0])
            p->title = title;
        else
            free(title);
    }
    p->duration = duration;
}

static void parse_vlcopt(Pending *p, const char *args)
{
    const char *eq = strchr(args, '=');
    if (!eq)
        return;
    char *key = trim_dup(args, (size_t)(eq - args));
    char *val = trim_dup(eq + 1, strlen(eq + 1));
    if (strcasecmp(key, "http-user-agent") == 0 || strcasecmp(key, "user-agent") == 0 ||
        strcasecmp(key, "user_agent") == 0) {
        free(p->user_agent);
        p->user_agent = val;
        val = NULL;
    } else if (strcasecmp(key, "http-referrer") == 0 ||
               strcasecmp(key, "http-referer") == 0 ||
               strcasecmp(key, "referrer") == 0 ||
               strcasecmp(key, "referer") == 0) {
        free(p->referrer);
        p->referrer = val;
        val = NULL;
    } else if (strcasecmp(key, "http-origin") == 0) {
        append_extra(p, "Origin", val);
    }
    free(key);
    free(val);
}

static char *parse_json_string(const char **pp)
{
    const char *p = *pp;
    if (*p != '"')
        return NULL;
    p++;
    size_t cap = 32, len = 0;
    char *out = malloc(cap);
    if (!out)
        abort();
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c == '\\') {
            char e = *p++;
            switch (e) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'u': {
                unsigned cp = 0;
                int ok = 1;
                for (int i = 0; i < 4; i++) {
                    int h = hexval((unsigned char)p[i]);
                    if (h < 0) {
                        ok = 0;
                        break;
                    }
                    cp = (cp << 4) | (unsigned)h;
                }
                if (ok) {
                    p += 4;
                    char utf8[4];
                    size_t ulen = 0;
                    if (cp < 0x80) {
                        utf8[ulen++] = (char)cp;
                    } else if (cp < 0x800) {
                        utf8[ulen++] = (char)(0xC0 | (cp >> 6));
                        utf8[ulen++] = (char)(0x80 | (cp & 0x3F));
                    } else {
                        utf8[ulen++] = (char)(0xE0 | (cp >> 12));
                        utf8[ulen++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        utf8[ulen++] = (char)(0x80 | (cp & 0x3F));
                    }
                    if (len + ulen + 1 > cap) {
                        cap *= 2;
                        out = realloc(out, cap);
                        if (!out)
                            abort();
                    }
                    memcpy(out + len, utf8, ulen);
                    len += ulen;
                }
                continue;
            }
            default:
                c = (unsigned char)e;
                break;
            }
        }
        if (len + 2 > cap) {
            cap *= 2;
            out = realloc(out, cap);
            if (!out)
                abort();
        }
        out[len++] = (char)c;
    }
    if (*p == '"')
        p++;
    out[len] = '\0';
    *pp = p;
    return out;
}

/* Flat JSON object of strings, as used by #EXTHTTP. */
static void parse_exthttp(Pending *p, const char *args)
{
    const char *q = skip_ws(args);
    if (*q != '{')
        return;
    q++;
    for (;;) {
        q = skip_ws(q);
        if (*q == '}' || !*q)
            break;
        if (*q == ',') {
            q++;
            continue;
        }
        char *key = parse_json_string(&q);
        if (!key)
            break;
        q = skip_ws(q);
        if (*q != ':') {
            free(key);
            break;
        }
        q++;
        q = skip_ws(q);
        char *val = parse_json_string(&q);
        if (!val) {
            free(key);
            break;
        }
        pending_add_header(p, key, val);
        free(key);
        free(val);
    }
}

static void parse_pipe_suffix(Pending *p, char *url)
{
    char *bar = strchr(url, '|');
    if (!bar)
        return;
    *bar = '\0';
    char *suffix = bar + 1;
    char *save = NULL;
    for (char *pair = strtok_r(suffix, "&", &save); pair;
         pair = strtok_r(NULL, "&", &save)) {
        char *eq = strchr(pair, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = trim_dup(skip_ws(pair), strlen(skip_ws(pair)));
        char *raw_val = trim_dup(eq + 1, strlen(eq + 1));
        char *val = percent_decode(raw_val);
        free(raw_val);
        if (key[0] && val[0])
            pending_add_header(p, key, val);
        free(key);
        free(val);
    }
}

static void split_artist_title(const char *title, char **artist, char **name)
{
    *artist = NULL;
    *name = NULL;
    const char *sep = strstr(title, " - ");
    if (sep && sep != title) {
        const char *after = sep + 3;
        while (*after == ' ')
            after++;
        if (*after) {
            *artist = trim_dup(title, (size_t)(sep - title));
            if (!(*artist)[0]) {
                free(*artist);
                *artist = NULL;
            }
            *name = xstrdup(after);
            return;
        }
    }
    *name = xstrdup(title);
}

typedef struct {
    M3uEntry *entries;
    size_t count;
    size_t cap;
} EntryVec;

static M3uEntry *vec_push(EntryVec *v)
{
    if (v->count == v->cap) {
        size_t cap = v->cap ? v->cap * 2 : 8;
        M3uEntry *p = realloc(v->entries, cap * sizeof(*p));
        if (!p)
            abort();
        v->entries = p;
        v->cap = cap;
    }
    M3uEntry *e = &v->entries[v->count++];
    memset(e, 0, sizeof(*e));
    e->duration = -1.0;
    return e;
}

M3uPlaylist *m3u_parse(const char *text, size_t len)
{
    if (!text)
        len = 0;
    M3uPlaylist *pl = calloc(1, sizeof(*pl));
    if (!pl)
        abort();
    if (!text)
        return pl;

    if (len >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) {
        text += 3;
        len -= 3;
    }

    EntryVec vec = { 0 };
    Pending pending = { .duration = -1.0 };
    size_t lineno = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && text[pos] != '\n')
            pos++;
        size_t end = pos;
        if (pos < len && text[pos] == '\n')
            pos++;

        /* Strip trailing CR and surrounding whitespace. */
        while (end > start && text[end - 1] == '\r')
            end--;
        char *line = trim_dup(text + start, end - start);

        if (line[0] == '#') {
            if (strncasecmp(line, "#EXTINF:", 8) == 0) {
                parse_extinf(&pending, line + 8);
            } else if (strncasecmp(line, "#EXTVLCOPT:", 11) == 0) {
                parse_vlcopt(&pending, line + 11);
            } else if (strncasecmp(line, "#EXTHTTP:", 9) == 0) {
                parse_exthttp(&pending, line + 9);
            } else if (strncasecmp(line, "#PLAYLIST:", 10) == 0) {
                free(pl->name);
                pl->name = trim_dup(line + 10, strlen(line + 10));
            }
            free(line);
            lineno++;
            continue;
        }
        if (line[0]) {
            parse_pipe_suffix(&pending, line);
            char *url = trim_dup(line, strlen(line));
            if (url[0]) {
                M3uEntry *e = vec_push(&vec);
                e->url = url;
                e->line = (int)lineno;
                e->duration = pending.duration;
                e->is_stream = is_stream_url(url);
                e->http_headers = build_headers(&pending);
                if (pending.title) {
                    e->title = xstrdup(pending.title);
                } else {
                    e->title = derive_title(url);
                }
                split_artist_title(e->title, &e->artist, &e->name);
            } else {
                free(url);
            }
            pending_reset(&pending);
        }
        free(line);
        lineno++;
    }
    pending_reset(&pending);
    pl->entries = vec.entries;
    pl->count = vec.count;
    return pl;
}

void m3u_free(M3uPlaylist *pl)
{
    if (!pl)
        return;
    for (size_t i = 0; i < pl->count; i++) {
        M3uEntry *e = &pl->entries[i];
        free(e->url);
        free(e->title);
        free(e->name);
        free(e->artist);
        free(e->http_headers);
    }
    free(pl->entries);
    free(pl->name);
    free(pl);
}
