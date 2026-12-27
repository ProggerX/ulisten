#include "app.h"

#include <cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "cover.h"
#include "mpris.h"
#include "player.h"
#include "scrobble.h"
#include "ui.h"
#include "visualizer.h"
#include "wayland.h"

static char *xstrdup0(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

/* Expand a leading "~" or "~/" using $HOME; other paths are copied as-is. */
char *app_expand_path(const char *path)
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

static char *read_file(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    size_t cap = 8192;
    size_t len = 0;
    char *buf = malloc(cap);
    if (!buf)
        abort();
    for (;;) {
        if (len + 4096 + 1 > cap) {
            cap *= 2;
            char *n = realloc(buf, cap);
            if (!n)
                abort();
            buf = n;
        }
        size_t n = fread(buf + len, 1, cap - len - 1, fp);
        len += n;
        if (n == 0) {
            if (ferror(fp)) {
                int e = errno;
                fclose(fp);
                free(buf);
                errno = e;
                return NULL;
            }
            break;
        }
    }
    fclose(fp);
    buf[len] = '\0';
    if (out_len)
        *out_len = len;
    return buf;
}

static int parse_bool_setting(const char *s)
{
    if (!s)
        return -1;
    while (*s && isspace((unsigned char)*s))
        s++;
    if (strcasecmp(s, "1") == 0 || strcasecmp(s, "on") == 0 ||
        strcasecmp(s, "true") == 0 || strcasecmp(s, "yes") == 0)
        return 1;
    if (strcasecmp(s, "0") == 0 || strcasecmp(s, "off") == 0 ||
        strcasecmp(s, "false") == 0 || strcasecmp(s, "no") == 0)
        return 0;
    return -1;
}

static int parse_int_setting(const char *s, int min, int max, int *out)
{
    if (!s || !out)
        return 0;
    while (*s && isspace((unsigned char)*s))
        s++;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || errno == ERANGE)
        return 0;
    while (*end && isspace((unsigned char)*end))
        end++;
    if (*end)
        return 0;
    if (v < min)
        v = min;
    if (v > max)
        v = max;
    *out = (int)v;
    return 1;
}

static int file_stamp(const char *path, FileStamp *st)
{
    memset(st, 0, sizeof(*st));
    if (!path)
        return 0;
    struct stat sb;
    if (stat(path, &sb) != 0)
        return 0;
    st->exists = 1;
    st->dev = (uint64_t)sb.st_dev;
    st->ino = (uint64_t)sb.st_ino;
    st->mtime_sec = (int64_t)sb.st_mtim.tv_sec;
    st->mtime_nsec = (int64_t)sb.st_mtim.tv_nsec;
    st->size = (int64_t)sb.st_size;
    return 1;
}

static int stamp_equal(const FileStamp *a, const FileStamp *b)
{
    return a->exists == b->exists && a->dev == b->dev && a->ino == b->ino &&
           a->mtime_sec == b->mtime_sec && a->mtime_nsec == b->mtime_nsec &&
           a->size == b->size;
}

static char *config_dir_path(void)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char *path = NULL;
    if (xdg && xdg[0]) {
        if (asprintf(&path, "%s/ulisten", xdg) < 0)
            path = NULL;
    } else if (home && home[0]) {
        if (asprintf(&path, "%s/.config/ulisten", home) < 0)
            path = NULL;
    }
    return path;
}

static char *config_file_path(void)
{
    char *dir = config_dir_path();
    if (!dir)
        return NULL;
    char *path = NULL;
    if (asprintf(&path, "%s/config", dir) < 0)
        path = NULL;
    free(dir);
    return path;
}

typedef struct ConfigValues {
    int lyrics_enabled;
    int cover_enabled;
    int visualizer_enabled;
    int visualizer_fps;
    int streamer_mode;
    int font_size;
    char *theme_name;
} ConfigValues;

static void config_defaults(ConfigValues *v)
{
    v->lyrics_enabled = 1;
    v->cover_enabled = 1;
    v->visualizer_enabled = 1;
    v->visualizer_fps = VISUALIZER_DEFAULT_FPS;
    v->streamer_mode = 0;
    v->font_size = UI_FONT_SIZE_DEFAULT;
    v->theme_name = NULL;
}

static void config_free(ConfigValues *v)
{
    free(v->theme_name);
    v->theme_name = NULL;
}

static void config_read_file(const char *path, ConfigValues *v)
{
    if (!path || access(path, R_OK) != 0)
        return;
    size_t len = 0;
    char *data = read_file(path, &len);
    if (!data)
        return;
    char *p = data;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl)
            *nl = '\0';
        char *line = p;
        while (*line && isspace((unsigned char)*line))
            line++;
        size_t llen = strlen(line);
        while (llen > 0 && isspace((unsigned char)line[llen - 1]))
            line[--llen] = '\0';
        if (*line && *line != '#' && *line != ';') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0';
                char *key = line;
                size_t klen = strlen(key);
                while (klen > 0 && isspace((unsigned char)key[klen - 1]))
                    key[--klen] = '\0';
                char *val = eq + 1;
                while (*val && isspace((unsigned char)*val))
                    val++;
                int b = parse_bool_setting(val);
                if (strcasecmp(key, "lyrics") == 0 && b >= 0)
                    v->lyrics_enabled = b;
                else if (strcasecmp(key, "cover") == 0 && b >= 0)
                    v->cover_enabled = b;
                else if (strcasecmp(key, "visualizer") == 0 && b >= 0)
                    v->visualizer_enabled = b;
                else if (strcasecmp(key, "visualizer_fps") == 0) {
                    int fps;
                    if (parse_int_setting(val, VISUALIZER_MIN_FPS,
                                          VISUALIZER_MAX_FPS, &fps))
                        v->visualizer_fps = fps;
                } else if (strcasecmp(key, "streamer_mode") == 0 && b >= 0)
                    v->streamer_mode = b;
                else if (strcasecmp(key, "font_size") == 0) {
                    int size;
                    if (parse_int_setting(val, UI_FONT_SIZE_MIN,
                                          UI_FONT_SIZE_MAX, &size))
                        v->font_size = size;
                } else if (strcasecmp(key, "theme") == 0) {
                    size_t n = strlen(val);
                    while (n > 0 && isspace((unsigned char)val[n - 1]))
                        val[--n] = '\0';
                    if (n >= 2 && ((val[0] == '"' && val[n - 1] == '"') ||
                                   (val[0] == '\'' && val[n - 1] == '\''))) {
                        val[n - 1] = '\0';
                        val++;
                    }
                    free(v->theme_name);
                    v->theme_name = val[0] ? xstrdup0(val) : NULL;
                }
            }
        }
        p = nl ? nl + 1 : NULL;
    }
    free(data);
}

static void config_apply_env(ConfigValues *v)
{
    const char *env = getenv("ULISTEN_LYRICS");
    if (env && env[0]) {
        int b = parse_bool_setting(env);
        if (b >= 0)
            v->lyrics_enabled = b;
    }
    env = getenv("ULISTEN_COVER");
    if (env && env[0]) {
        int b = parse_bool_setting(env);
        if (b >= 0)
            v->cover_enabled = b;
    }
    env = getenv("ULISTEN_VISUALIZER");
    if (env && env[0]) {
        int b = parse_bool_setting(env);
        if (b >= 0)
            v->visualizer_enabled = b;
    }
    env = getenv("ULISTEN_VISUALIZER_FPS");
    if (env && env[0]) {
        int fps;
        if (parse_int_setting(env, VISUALIZER_MIN_FPS, VISUALIZER_MAX_FPS,
                              &fps))
            v->visualizer_fps = fps;
    }
    env = getenv("ULISTEN_STREAMER_MODE");
    if (env && env[0]) {
        int b = parse_bool_setting(env);
        if (b >= 0)
            v->streamer_mode = b;
    }
    env = getenv("ULISTEN_FONT_SIZE");
    if (env && env[0]) {
        int size;
        if (parse_int_setting(env, UI_FONT_SIZE_MIN, UI_FONT_SIZE_MAX, &size))
            v->font_size = size;
    }
}

static void load_config(App *app)
{
    ConfigValues v;
    config_defaults(&v);
    char *path = config_file_path();
    config_read_file(path, &v);
    config_apply_env(&v);
    app->lyrics_enabled = v.lyrics_enabled;
    app->cover_enabled = v.cover_enabled;
    app->visualizer_enabled = v.visualizer_enabled;
    app->visualizer_fps = v.visualizer_fps;
    app->streamer_mode = v.streamer_mode;
    app->font_size = v.font_size;
    free(app->theme_name);
    app->theme_name = v.theme_name;
    v.theme_name = NULL;
    config_free(&v);
    if (path)
        file_stamp(path, &app->config_stamp);
    free(path);
}

static void mkdir_p(const char *dir)
{
    if (!dir || !dir[0])
        return;
    char *tmp = xstrdup0(dir);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
    free(tmp);
}

static void buf_append(char **buf, size_t *len, size_t *cap, const char *s,
                       size_t n)
{
    if (*len + n + 1 > *cap) {
        size_t ncap = *cap ? *cap * 2 : 256;
        while (ncap < *len + n + 1)
            ncap *= 2;
        char *p = realloc(*buf, ncap);
        if (!p)
            abort();
        *buf = p;
        *cap = ncap;
    }
    if (n)
        memcpy(*buf + *len, s, n);
    *len += n;
    (*buf)[*len] = '\0';
}

static void buf_append_str(char **buf, size_t *len, size_t *cap, const char *s)
{
    if (s)
        buf_append(buf, len, cap, s, strlen(s));
}

int app_save_config(App *app)
{
    char *path = config_file_path();
    if (!path) {
        errno = ENOENT;
        return -1;
    }
    char *slash = strrchr(path, '/');
    if (slash) {
        *slash = '\0';
        mkdir_p(path);
        *slash = '/';
    }

    size_t inlen = 0;
    char *data = NULL;
    if (access(path, R_OK) == 0)
        data = read_file(path, &inlen);

    char *out = NULL;
    size_t olen = 0, ocap = 0;
    int seen_lyrics = 0, seen_cover = 0, seen_visualizer = 0;
    int seen_visualizer_fps = 0, seen_streamer_mode = 0, seen_font_size = 0;
    int seen_theme = 0;
    char *p = data;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        size_t line_len = nl ? (size_t)(nl - p) : strlen(p);
        char *line = malloc(line_len + 1);
        if (!line)
            abort();
        memcpy(line, p, line_len);
        line[line_len] = '\0';
        char *trim = line;
        while (*trim && isspace((unsigned char)*trim))
            trim++;
        size_t tlen = strlen(trim);
        while (tlen > 0 && isspace((unsigned char)trim[tlen - 1]))
            trim[--tlen] = '\0';
        int handled = 0;
        if (*trim && *trim != '#' && *trim != ';') {
            char *eq = strchr(trim, '=');
            if (eq) {
                *eq = '\0';
                char *key = trim;
                size_t klen = strlen(key);
                while (klen > 0 && isspace((unsigned char)key[klen - 1]))
                    key[--klen] = '\0';
                if (strcasecmp(key, "lyrics") == 0) {
                    buf_append_str(&out, &olen, &ocap, "lyrics = ");
                    buf_append_str(&out, &olen, &ocap,
                                   app->lyrics_enabled ? "on" : "off");
                    buf_append_str(&out, &olen, &ocap, "\n");
                    seen_lyrics = 1;
                    handled = 1;
                } else if (strcasecmp(key, "cover") == 0) {
                    buf_append_str(&out, &olen, &ocap, "cover = ");
                    buf_append_str(&out, &olen, &ocap,
                                   app->cover_enabled ? "on" : "off");
                    buf_append_str(&out, &olen, &ocap, "\n");
                    seen_cover = 1;
                    handled = 1;
                } else if (strcasecmp(key, "visualizer") == 0) {
                    buf_append_str(&out, &olen, &ocap, "visualizer = ");
                    buf_append_str(&out, &olen, &ocap,
                                   app->visualizer_enabled ? "on" : "off");
                    buf_append_str(&out, &olen, &ocap, "\n");
                    seen_visualizer = 1;
                    handled = 1;
                } else if (strcasecmp(key, "visualizer_fps") == 0) {
                    char num[32];
                    snprintf(num, sizeof(num), "visualizer_fps = %d\n",
                             app->visualizer_fps);
                    buf_append_str(&out, &olen, &ocap, num);
                    seen_visualizer_fps = 1;
                    handled = 1;
                } else if (strcasecmp(key, "streamer_mode") == 0) {
                    buf_append_str(&out, &olen, &ocap, "streamer_mode = ");
                    buf_append_str(&out, &olen, &ocap,
                                   app->streamer_mode ? "on" : "off");
                    buf_append_str(&out, &olen, &ocap, "\n");
                    seen_streamer_mode = 1;
                    handled = 1;
                } else if (strcasecmp(key, "font_size") == 0) {
                    char num[32];
                    snprintf(num, sizeof(num), "font_size = %d\n",
                             app->font_size);
                    buf_append_str(&out, &olen, &ocap, num);
                    seen_font_size = 1;
                    handled = 1;
                } else if (strcasecmp(key, "theme") == 0) {
                    if (app->theme_name && app->theme_name[0]) {
                        buf_append_str(&out, &olen, &ocap, "theme = ");
                        buf_append_str(&out, &olen, &ocap, app->theme_name);
                        buf_append_str(&out, &olen, &ocap, "\n");
                    }
                    seen_theme = 1;
                    handled = 1;
                }
            }
        }
        if (!handled) {
            buf_append(&out, &olen, &ocap, p, line_len);
            buf_append(&out, &olen, &ocap, "\n", 1);
        }
        free(line);
        p = nl ? nl + 1 : NULL;
    }
    free(data);
    if (!seen_lyrics) {
        buf_append_str(&out, &olen, &ocap, "lyrics = ");
        buf_append_str(&out, &olen, &ocap, app->lyrics_enabled ? "on" : "off");
        buf_append_str(&out, &olen, &ocap, "\n");
    }
    if (!seen_cover) {
        buf_append_str(&out, &olen, &ocap, "cover = ");
        buf_append_str(&out, &olen, &ocap, app->cover_enabled ? "on" : "off");
        buf_append_str(&out, &olen, &ocap, "\n");
    }
    if (!seen_visualizer) {
        buf_append_str(&out, &olen, &ocap, "visualizer = ");
        buf_append_str(&out, &olen, &ocap,
                       app->visualizer_enabled ? "on" : "off");
        buf_append_str(&out, &olen, &ocap, "\n");
    }
    if (!seen_visualizer_fps) {
        char num[32];
        snprintf(num, sizeof(num), "visualizer_fps = %d\n",
                 app->visualizer_fps);
        buf_append_str(&out, &olen, &ocap, num);
    }
    if (!seen_streamer_mode) {
        buf_append_str(&out, &olen, &ocap, "streamer_mode = ");
        buf_append_str(&out, &olen, &ocap,
                       app->streamer_mode ? "on" : "off");
        buf_append_str(&out, &olen, &ocap, "\n");
    }
    if (!seen_font_size) {
        char num[32];
        snprintf(num, sizeof(num), "font_size = %d\n", app->font_size);
        buf_append_str(&out, &olen, &ocap, num);
    }
    if (!seen_theme && app->theme_name && app->theme_name[0]) {
        buf_append_str(&out, &olen, &ocap, "theme = ");
        buf_append_str(&out, &olen, &ocap, app->theme_name);
        buf_append_str(&out, &olen, &ocap, "\n");
    }

    FILE *fp = fopen(path, "wb");
    if (!fp) {
        free(out);
        free(path);
        return -1;
    }
    int bad = 0;
    if (olen && fwrite(out, 1, olen, fp) != olen)
        bad = 1;
    if (fflush(fp) != 0 || ferror(fp))
        bad = 1;
    if (fclose(fp) != 0)
        bad = 1;
    free(out);
    if (!bad)
        file_stamp(path, &app->config_stamp);
    free(path);
    return bad ? -1 : 0;
}

static char *user_themes_dir(void)
{
    char *dir = config_dir_path();
    if (!dir)
        return NULL;
    char *themes = NULL;
    if (asprintf(&themes, "%s/themes", dir) < 0)
        themes = NULL;
    free(dir);
    return themes;
}

static void theme_dir_push(char ***dirs, size_t *count, char *dir)
{
    if (!dir || !dir[0]) {
        free(dir);
        return;
    }
    char **n = realloc(*dirs, (*count + 1) * sizeof(*n));
    if (!n)
        abort();
    *dirs = n;
    (*dirs)[(*count)++] = dir;
}

static char **theme_search_dirs(size_t *count)
{
    char **dirs = NULL;
    *count = 0;
    theme_dir_push(&dirs, count, user_themes_dir());

    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *slash = strrchr(exe, '/');
        if (slash) {
            *slash = '\0';
            char *p = NULL;
            if (asprintf(&p, "%s/../share/ulisten/themes", exe) > 0)
                theme_dir_push(&dirs, count, p);
            if (asprintf(&p, "%s/../themes", exe) > 0)
                theme_dir_push(&dirs, count, p);
        }
    }
    theme_dir_push(&dirs, count, xstrdup0("themes"));
    return dirs;
}

static void theme_dirs_free(char **dirs, size_t count)
{
    for (size_t i = 0; i < count; i++)
        free(dirs[i]);
    free(dirs);
}

static int has_theme_ext(const char *filename)
{
    size_t n = strlen(filename);
    if (n > 5 && strcasecmp(filename + n - 5, ".yaml") == 0)
        return 1;
    if (n > 4 && strcasecmp(filename + n - 4, ".yml") == 0)
        return 1;
    return 0;
}

static char *theme_name_from_file(const char *filename)
{
    size_t n = strlen(filename);
    if (n > 5 && strcasecmp(filename + n - 5, ".yaml") == 0)
        n -= 5;
    else if (n > 4 && strcasecmp(filename + n - 4, ".yml") == 0)
        n -= 4;
    char *name = malloc(n + 1);
    if (!name)
        abort();
    memcpy(name, filename, n);
    name[n] = '\0';
    return name;
}

static int path_under_dir(const char *path, const char *dir)
{
    if (!path || !dir)
        return 0;
    size_t n = strlen(dir);
    if (n > 0 && dir[n - 1] == '/')
        n--;
    if (strncmp(path, dir, n) != 0)
        return 0;
    return path[n] == '/' || path[n] == '\0';
}

typedef struct {
    char *name;
    char *path;
} ThemeFile;

static int theme_file_cmp(const void *a, const void *b)
{
    const ThemeFile *ta = a;
    const ThemeFile *tb = b;
    return strcmp(ta->name, tb->name);
}

static ThemeFile *scan_themes(size_t *count)
{
    char **dirs = NULL;
    size_t ndirs = 0;
    dirs = theme_search_dirs(&ndirs);
    ThemeFile *list = NULL;
    size_t n = 0, cap = 0;
    for (size_t d = 0; d < ndirs; d++) {
        DIR *dp = opendir(dirs[d]);
        if (!dp)
            continue;
        struct dirent *de;
        while ((de = readdir(dp))) {
            if (de->d_name[0] == '.' || !has_theme_ext(de->d_name))
                continue;
            char *name = theme_name_from_file(de->d_name);
            if (!name[0]) {
                free(name);
                continue;
            }
            int dup = 0;
            for (size_t i = 0; i < n; i++) {
                if (strcmp(list[i].name, name) == 0) {
                    dup = 1;
                    break;
                }
            }
            if (dup) {
                free(name);
                continue;
            }
            char *path = NULL;
            if (asprintf(&path, "%s/%s", dirs[d], de->d_name) < 0) {
                free(name);
                continue;
            }
            if (access(path, R_OK) != 0) {
                free(path);
                free(name);
                continue;
            }
            if (n == cap) {
                cap = cap ? cap * 2 : 8;
                ThemeFile *nl = realloc(list, cap * sizeof(*nl));
                if (!nl)
                    abort();
                list = nl;
            }
            list[n].name = name;
            list[n].path = path;
            n++;
        }
        closedir(dp);
    }
    theme_dirs_free(dirs, ndirs);
    if (n > 1)
        qsort(list, n, sizeof(*list), theme_file_cmp);
    *count = n;
    return list;
}

static void theme_files_free(ThemeFile *list, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(list[i].name);
        free(list[i].path);
    }
    free(list);
}

static int find_theme_source(const char *query, char **out_name,
                             char **out_path, int *in_user)
{
    *out_name = NULL;
    *out_path = NULL;
    *in_user = 0;
    if (!query || !query[0])
        return 0;
    if (strchr(query, '/') || query[0] == '~') {
        char *expanded = app_expand_path(query);
        if (!expanded)
            return 0;
        if (access(expanded, R_OK) != 0) {
            free(expanded);
            return 0;
        }
        const char *base = strrchr(expanded, '/');
        base = base ? base + 1 : expanded;
        char *name = theme_name_from_file(base);
        if (!name[0]) {
            free(name);
            free(expanded);
            return 0;
        }
        char *udir = user_themes_dir();
        *in_user = udir && path_under_dir(expanded, udir);
        free(udir);
        *out_name = name;
        *out_path = expanded;
        return 1;
    }
    char *wanted = theme_name_from_file(query);
    if (!wanted[0]) {
        free(wanted);
        return 0;
    }
    size_t n = 0;
    ThemeFile *files = scan_themes(&n);
    int found = 0;
    for (size_t i = 0; i < n; i++) {
        if (strcasecmp(files[i].name, wanted) == 0) {
            *out_name = xstrdup0(files[i].name);
            *out_path = xstrdup0(files[i].path);
            char *udir = user_themes_dir();
            *in_user = udir && path_under_dir(files[i].path, udir);
            free(udir);
            found = 1;
            break;
        }
    }
    theme_files_free(files, n);
    free(wanted);
    return found;
}

static int copy_file_replace(const char *src, const char *dst)
{
    size_t len = 0;
    char *data = read_file(src, &len);
    if (!data)
        return -1;
    char *tmp = NULL;
    if (asprintf(&tmp, "%s.tmp.%ld", dst, (long)getpid()) < 0) {
        free(data);
        return -1;
    }
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(tmp);
        free(data);
        return -1;
    }
    int bad = 0;
    if (len && fwrite(data, 1, len, fp) != len)
        bad = 1;
    if (fflush(fp) != 0 || ferror(fp))
        bad = 1;
    if (fclose(fp) != 0)
        bad = 1;
    if (!bad && rename(tmp, dst) != 0)
        bad = 1;
    if (bad)
        unlink(tmp);
    free(tmp);
    free(data);
    return bad ? -1 : 0;
}

static int install_theme_file(const char *name, const char *src, int in_user,
                              char **out_path)
{
    if (in_user) {
        *out_path = xstrdup0(src);
        return 0;
    }
    char *udir = user_themes_dir();
    if (!udir)
        return -1;
    mkdir_p(udir);
    char *target = NULL;
    if (asprintf(&target, "%s/%s.yaml", udir, name) < 0)
        target = NULL;
    free(udir);
    if (!target)
        return -1;
    if (copy_file_replace(src, target) != 0) {
        free(target);
        return -1;
    }
    *out_path = target;
    return 0;
}

static int apply_theme_path(App *app, const char *path, const char *name,
                            int save_config)
{
    Theme tmp;
    memset(&tmp, 0, sizeof(tmp));
    char *err = NULL;
    if (theme_load_yaml(&tmp, path, &err) != 0) {
        fprintf(stderr, "ulisten: theme %s: %s\n", path,
                err ? err : "failed to load");
        free(err);
        theme_free(&tmp);
        return -2;
    }
    theme_free(&app->theme);
    app->theme = tmp;
    free(app->theme_path);
    app->theme_path = xstrdup0(path);
    file_stamp(path, &app->theme_stamp);
    free(app->theme_name);
    app->theme_name = name ? xstrdup0(name) : NULL;
    app->theme_locked = 0;
    app->dirty = 1;
    if (save_config)
        app_save_config(app);
    return 0;
}

int app_select_theme(App *app, const char *name)
{
    if (!app || !name || !name[0])
        return -1;
    char *src = NULL, *norm = NULL;
    int in_user = 0;
    if (!find_theme_source(name, &norm, &src, &in_user))
        return -1;
    char *installed = NULL;
    if (install_theme_file(norm, src, in_user, &installed) != 0) {
        free(src);
        free(norm);
        return -2;
    }
    int rc = apply_theme_path(app, installed, norm, 1);
    free(installed);
    free(src);
    free(norm);
    return rc;
}

int app_list_themes(App *app, ThemeInfo **out, size_t *count)
{
    if (!out || !count)
        return -1;
    *out = NULL;
    *count = 0;
    size_t n = 0;
    ThemeFile *files = scan_themes(&n);
    ThemeInfo *infos = n ? calloc(n, sizeof(*infos)) : NULL;
    if (n && !infos)
        abort();
    int has_active = app && app->theme_path &&
                     access(app->theme_path, R_OK) == 0;
    size_t active_len = 0;
    char *active_data = has_active ? read_file(app->theme_path, &active_len)
                                   : NULL;
    for (size_t i = 0; i < n; i++) {
        infos[i].name = xstrdup0(files[i].name);
        int active = 0;
        if (app && app->theme_name &&
            strcmp(app->theme_name, files[i].name) == 0) {
            active = 1;
        } else if (has_active && active_data) {
            if (strcmp(app->theme_path, files[i].path) == 0) {
                active = 1;
            } else {
                size_t len = 0;
                char *data = read_file(files[i].path, &len);
                if (data && len == active_len &&
                    memcmp(data, active_data, len) == 0)
                    active = 1;
                free(data);
            }
        }
        if (!active && app && (!app->theme_name || !app->theme_name[0]) &&
            !has_active && strcmp(files[i].name,
                                  "gruvbox-material-dark-medium") == 0)
            active = 1;
        infos[i].active = active;
    }
    free(active_data);
    theme_files_free(files, n);
    *out = infos;
    *count = n;
    return 0;
}

void app_free_themes(ThemeInfo *themes, size_t count)
{
    if (!themes)
        return;
    for (size_t i = 0; i < count; i++)
        free(themes[i].name);
    free(themes);
}

const char *app_active_theme_name(App *app)
{
    return app ? app->theme_name : NULL;
}

static char *resolve_theme_path(App *app, const char *theme_path, int *locked)
{
    *locked = 0;
    const char *path = theme_path;
    if (!path) {
        const char *env = getenv("ULISTEN_THEME");
        if (env && env[0])
            path = env;
    }
    if (path) {
        *locked = 1;
        return app_expand_path(path);
    }
    if (app->theme_name && app->theme_name[0]) {
        char *norm = NULL, *src = NULL;
        int in_user = 0;
        if (find_theme_source(app->theme_name, &norm, &src, &in_user)) {
            free(app->theme_name);
            app->theme_name = norm;
            return src;
        }
        free(norm);
        free(src);
    }
    char *dir = config_dir_path();
    if (!dir)
        return NULL;
    char *theme = NULL;
    if (asprintf(&theme, "%s/theme.yaml", dir) < 0)
        theme = NULL;
    free(dir);
    return theme;
}

static void load_theme(App *app, const char *theme_path)
{
    int locked = 0;
    char *path = resolve_theme_path(app, theme_path, &locked);
    app->theme_locked = locked;
    free(app->theme_path);
    app->theme_path = path;
    theme_free(&app->theme);
    theme_default(&app->theme);
    if (!path) {
        memset(&app->theme_stamp, 0, sizeof(app->theme_stamp));
        return;
    }
    file_stamp(path, &app->theme_stamp);
    if (!app->theme_stamp.exists)
        return;
    char *err = NULL;
    if (theme_load_yaml(&app->theme, path, &err) != 0) {
        fprintf(stderr, "ulisten: theme %s: %s\n", path,
                err ? err : "failed to load");
        free(err);
    }
}

enum {
    REPORT_STATE_NONE = 0,
    REPORT_STATE_STARTING,
    REPORT_STATE_PLAYING,
    REPORT_STATE_PAUSED,
};

static int64_t app_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void app_cover_clear(App *app)
{
    free(app->cover_pixels);
    app->cover_pixels = NULL;
    app->cover_w = 0;
    app->cover_h = 0;
    if (app->cover_file_path) {
        unlink(app->cover_file_path);
        free(app->cover_file_path);
        app->cover_file_path = NULL;
    }
    free(app->cover_art_url);
    app->cover_art_url = NULL;
    app->cover_attempts = 0;
    app->cover_next_try_ms = 0;
    app->cover_req_id = 0;
    app->cover_fetch_done = 0;
}

static void app_set_cover(App *app, unsigned char *pixels, int w, int h)
{
    free(app->cover_pixels);
    app->cover_pixels = pixels;
    app->cover_w = w;
    app->cover_h = h;
    if (app->cover_file_path) {
        unlink(app->cover_file_path);
        free(app->cover_file_path);
        app->cover_file_path = NULL;
    }
    free(app->cover_art_url);
    app->cover_art_url = NULL;

    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !dir[0])
        dir = "/tmp";
    char *path = NULL;
    if (asprintf(&path, "%s/ulisten-cover-%ld-%u.png", dir, (long)getpid(),
                 ++app->cover_seq) > 0) {
        cairo_surface_t *surf = cairo_image_surface_create_for_data(
            pixels, CAIRO_FORMAT_RGB24, w, h, w * 4);
        cairo_status_t st = cairo_surface_write_to_png(surf, path);
        cairo_surface_destroy(surf);
        if (st == CAIRO_STATUS_SUCCESS) {
            app->cover_file_path = path;
            if (asprintf(&app->cover_art_url, "file://%s", path) < 0)
                app->cover_art_url = NULL;
        } else {
            unlink(path);
            free(path);
        }
    }
    app->cover_attempts = 1000;
    app->dirty = 1;
}

static void app_cover_tick(App *app)
{
    for (;;) {
        uint64_t id = 0;
        CoverImage img;
        memset(&img, 0, sizeof(img));
        if (!cover_fetch_poll(&id, &img))
            break;
        if (app->cover_req_id == id) {
            app->cover_req_id = 0;
            app->cover_fetch_done = 1;
            if (app->cover_enabled && !app->cover_pixels && img.pixels) {
                app_set_cover(app, img.pixels, img.width, img.height);
                img.pixels = NULL;
                img.width = 0;
                img.height = 0;
            }
        }
        cover_image_free(&img);
    }
    if (!app->cover_enabled)
        return;
    if (!app->player || !app->current_url)
        return;
    if (player_state(app->player) == PLAYER_STOPPED)
        return;
    if (app->cover_pixels)
        return;
    if (!app->cover_fetch_done && app->cover_req_id == 0) {
        app->cover_req_id = cover_fetch_start(app->current_url);
        if (app->cover_req_id == 0)
            app->cover_fetch_done = 1;
    }
    if (app->cover_attempts >= 15)
        return;
    int64_t now = app_now_ms();
    if (now < app->cover_next_try_ms)
        return;
    app->cover_attempts++;
    app->cover_next_try_ms = now + 100;
    unsigned char *pixels = NULL;
    int w = 0, h = 0;
    if (player_fetch_cover(app->player, &pixels, &w, &h) == 0)
        app_set_cover(app, pixels, w, h);
}

static void app_lyrics_clear(App *app)
{
    lyrics_free(&app->lyrics);
    app->lyrics_req_id = 0;
    app->lyrics_loading = 0;
    ui_reset_lyrics_scroll(app);
}

static void app_lyrics_start(App *app)
{
    app_lyrics_clear(app);
    if (!app->lyrics_enabled)
        return;
    if (!app->playlist || app->current_index < 0 ||
        (size_t)app->current_index >= app->playlist->count)
        return;
    M3uEntry *e = &app->playlist->entries[app->current_index];
    const char *title = (e->name && e->name[0]) ? e->name : e->title;
    const char *artist = e->artist ? e->artist : "";
    app->lyrics_req_id =
        lyrics_fetch_start(e->url, title, artist, e->duration);
    app->lyrics_loading = app->lyrics_req_id != 0;
    app->dirty = 1;
}

static void app_lyrics_tick(App *app)
{
    for (;;) {
        uint64_t id = 0;
        Lyrics parsed;
        if (!lyrics_fetch_poll(&id, &parsed))
            break;
        if (app->lyrics_loading && id == app->lyrics_req_id) {
            lyrics_free(&app->lyrics);
            app->lyrics = parsed;
            app->lyrics_loading = 0;
            ui_reset_lyrics_scroll(app);
            app->dirty = 1;
        } else {
            lyrics_free(&parsed);
        }
    }
}

int app_set_lyrics_enabled(App *app, int on)
{
    on = on ? 1 : 0;
    app->lyrics_enabled = on;
    if (!on) {
        app_lyrics_clear(app);
    } else if (app->current_url && app->player &&
               player_state(app->player) != PLAYER_STOPPED) {
        app_lyrics_start(app);
    }
    app->dirty = 1;
    return app_save_config(app);
}

int app_set_cover_enabled(App *app, int on)
{
    on = on ? 1 : 0;
    app->cover_enabled = on;
    if (!on) {
        app_cover_clear(app);
    } else {
        app->cover_attempts = 0;
        app->cover_next_try_ms = 0;
        app->cover_fetch_done = 0;
    }
    app->dirty = 1;
    return app_save_config(app);
}

int app_set_visualizer_enabled(App *app, int on)
{
    on = on ? 1 : 0;
    app->visualizer_enabled = on;
    if (!on)
        visualizer_stop(app->visualizer);
    app->dirty = 1;
    return app_save_config(app);
}

int app_set_streamer_mode(App *app, int on)
{
    app->streamer_mode = on ? 1 : 0;
    app->dirty = 1;
    return app_save_config(app);
}

static void app_report_send(App *app, const char *state, int state_code, double pos)
{
    if (!app->report_active)
        return;
    if (!(pos >= 0))
        pos = 0;
    char *url = playback_report_make_url(&app->report, pos, state, 0);
    if (url) {
        playback_report_send(url);
        free(url);
    }
    app->report_last_sent_ms = app_now_ms();
    app->report_last_state = state_code;
    app->report_last_pos = pos;
}

static void app_report_finish(App *app, double pos)
{
    if (!app->report_active)
        return;
    app_report_send(app, "stopped", REPORT_STATE_NONE, pos);
    playback_report_free(&app->report);
    app->report_active = 0;
    app->report_last_state = REPORT_STATE_NONE;
    app->report_last_pos = 0;
    app->report_last_sent_ms = 0;
}

static void app_report_start(App *app)
{
    playback_report_free(&app->report);
    app->report_active = 0;
    app->report_last_state = REPORT_STATE_NONE;
    app->report_last_pos = 0;
    app->report_last_sent_ms = 0;
    if (!app->playlist || app->current_index < 0 ||
        (size_t)app->current_index >= app->playlist->count)
        return;
    M3uEntry *e = &app->playlist->entries[app->current_index];
    if (!playback_report_parse(e->url, &app->report))
        return;
    app->report_active = 1;
    app_report_send(app, "starting", REPORT_STATE_STARTING, 0);
}

static double app_report_stop_position(App *app, double fallback)
{
    double pos = fallback;
    if (!(pos >= 0))
        pos = 0;
    if (app->playlist && app->current_index >= 0 &&
        (size_t)app->current_index < app->playlist->count) {
        double dur = app->playlist->entries[app->current_index].duration;
        if (dur <= 0)
            dur = player_duration(app->player);
        if (dur > 0 && pos >= dur * 0.8)
            pos = dur;
    }
    return pos;
}

/* Natural track end: mpv has already reset time-pos for the next entry, so
 * report the previous entry's duration (or last observed position). */
static double app_report_natural_position(App *app, double fallback)
{
    double pos = fallback;
    if (!(pos >= 0))
        pos = 0;
    if (app->playlist && app->current_index >= 0 &&
        (size_t)app->current_index < app->playlist->count) {
        double dur = app->playlist->entries[app->current_index].duration;
        if (dur <= 0)
            dur = player_duration(app->player);
        if (dur > 0)
            pos = dur;
    }
    return pos;
}

/* During gapless transitions mpv resets time-pos to 0 before FILE_LOADED is
 * delivered; do not let that clobber the previous position. */
static void app_report_note_pos(App *app, double pos)
{
    if (pos > 0 || app->report_last_pos <= 0)
        app->report_last_pos = pos;
}

static double app_entry_duration(App *app)
{
    if (app->playlist && app->current_index >= 0 &&
        (size_t)app->current_index < app->playlist->count) {
        double dur = app->playlist->entries[app->current_index].duration;
        if (dur > 0)
            return dur;
    }
    return player_duration(app->player);
}

static void app_report_tick(App *app)
{
    if (!app->report_active || !app->player)
        return;
    PlayerState ps = player_state(app->player);
    if (ps == PLAYER_STOPPED)
        return;
    double pos = player_position(app->player);
    if (!(pos >= 0))
        pos = 0;
    if (ps == PLAYER_PLAYING && app->single) {
        double dur = app_entry_duration(app);
        if (dur > 0 && app->report_last_pos > dur * 0.5 &&
            pos + 0.5 < app->report_last_pos) {
            /* mpv loop-file restarted the entry without file events. */
            app_report_finish(app, dur);
            app_report_start(app);
            app_report_send(app, "playing", REPORT_STATE_PLAYING, pos);
            return;
        }
    }
    int64_t now = app_now_ms();
    if (ps == PLAYER_PLAYING) {
        if (app->report_last_state == REPORT_STATE_STARTING ||
            app->report_last_state == REPORT_STATE_PAUSED) {
            app_report_send(app, "playing", REPORT_STATE_PLAYING, pos);
        } else if (now - app->report_last_sent_ms >= 5000) {
            app_report_send(app, "playing", REPORT_STATE_PLAYING, pos);
        } else {
            app_report_note_pos(app, pos);
        }
    } else if (ps == PLAYER_PAUSED) {
        if (app->report_last_state != REPORT_STATE_PAUSED) {
            app_report_send(app, "paused", REPORT_STATE_PAUSED, pos);
        } else {
            app_report_note_pos(app, pos);
            if (now - app->report_last_sent_ms >= 30000)
                app_report_send(app, "paused", REPORT_STATE_PAUSED, pos);
        }
    }
}

static void app_report_after_seek(App *app, double target_sec)
{
    if (!app->report_active)
        return;
    PlayerState ps = player_state(app->player);
    if (ps == PLAYER_PLAYING)
        app_report_send(app, "playing", REPORT_STATE_PLAYING, target_sec);
    else if (ps == PLAYER_PAUSED)
        app_report_send(app, "paused", REPORT_STATE_PAUSED, target_sec);
}

static void cb_player_change(void *ud)
{
    App *a = ud;
    if (a->player && player_state(a->player) == PLAYER_STOPPED) {
        if (a->report_active)
            app_report_finish(a,
                              app_report_natural_position(a, a->report_last_pos));
        app_cover_clear(a);
        app_lyrics_clear(a);
        if (a->current_url) {
            free(a->current_url);
            a->current_url = NULL;
        }
        a->current_index = -1;
    }
    a->dirty = 1;
}

static void cb_player_track(void *ud, int index, const char *url)
{
    App *a = ud;
    if (!a->playlist || a->playlist->count == 0)
        return;
    int found = -1;
    if (url && url[0]) {
        if (index >= 0 && (size_t)index < a->playlist->count &&
            strcmp(a->playlist->entries[index].url, url) == 0) {
            found = index;
        } else {
            for (size_t i = 0; i < a->playlist->count; i++) {
                if (strcmp(a->playlist->entries[i].url, url) == 0) {
                    found = (int)i;
                    break;
                }
            }
        }
    }
    if (found < 0) {
        if (index < 0 || (size_t)index >= a->playlist->count)
            return;
        found = index;
    }
    if (a->report_active)
        app_report_finish(a, app_report_natural_position(a, a->report_last_pos));
    int same_url = a->current_url && url && strcmp(a->current_url, url) == 0;
    if (!same_url)
        app_cover_clear(a);
    a->current_index = found;
    free(a->current_url);
    a->current_url = xstrdup0(a->playlist->entries[found].url);
    app_report_start(a);
    app_lyrics_start(a);
    a->dirty = 1;
}

static void cb_key(void *ud, uint32_t keysym, const char *utf8, uint32_t mods, int pressed)
{
    ui_handle_key(ud, keysym, utf8, mods, pressed);
}

static void cb_pointer_motion(void *ud, double x, double y)
{
    ui_handle_pointer_motion(ud, x, y);
}

static void cb_pointer_button(void *ud, uint32_t button, int pressed, double x, double y)
{
    ui_handle_pointer_button(ud, button, pressed, x, y);
}

static void cb_pointer_axis(void *ud, double dx, double dy)
{
    ui_handle_pointer_axis(ud, dx, dy);
}

static void cb_pointer_leave(void *ud)
{
    ui_handle_pointer_leave(ud);
}

static void cb_drop_data(void *ud, const char *mime, const char *data, size_t len)
{
    /* The drop gesture ended; make sure no stale text-drag/resize pointer
     * state carries over from before/around the drag-and-drop. */
    ui_handle_pointer_leave(ud);
    app_drop_data(ud, mime, data, len);
}

static void cb_paste_data(void *ud, const char *mime, const char *data, size_t len)
{
    app_paste_data(ud, mime, data, len);
}

static void cb_selection_changed(void *ud)
{
    ui_handle_selection_changed(ud);
}

static void cb_resize(void *ud, int width, int height)
{
    (void)width;
    (void)height;
    App *a = ud;
    a->dirty = 1;
}

static void cb_close(void *ud)
{
    App *a = ud;
    a->running = 0;
}

static void cb_redraw(void *ud)
{
    App *a = ud;
    a->dirty = 1;
}

static void mpris_op_next(void *ud) { app_next(ud); }
static void mpris_op_previous(void *ud) { app_prev(ud); }
static void mpris_op_pause(void *ud) { app_pause(ud); }
static void mpris_op_play_pause(void *ud) { app_toggle_pause(ud); }
static void mpris_op_stop(void *ud) { app_stop(ud); }
static void mpris_op_play(void *ud) { app_play(ud); }
static void mpris_op_seek(void *ud, int64_t offset_us)
{
    app_seek_relative(ud, (double)offset_us / 1e6);
}
static void mpris_op_set_position(void *ud, int64_t position_us)
{
    app_seek_absolute(ud, (double)position_us / 1e6);
}
static void mpris_op_open_uri(void *ud, const char *uri)
{
    app_open_uri(ud, uri);
}
static void mpris_op_set_volume(void *ud, double volume)
{
    App *a = ud;
    player_set_volume(a->player, volume);
    a->dirty = 1;
}
static void mpris_op_quit(void *ud)
{
    App *a = ud;
    a->running = 0;
}

static void mpris_op_set_loop_status(void *ud, const char *status)
{
    App *a = ud;
    if (strcmp(status, "Playlist") == 0) {
        a->repeat = 1;
        a->single = 0;
    } else if (strcmp(status, "Track") == 0) {
        a->repeat = 0;
        a->single = 1;
    } else {
        a->repeat = 0;
        a->single = 0;
    }
    player_set_loop(a->player, a->repeat, a->single);
    a->dirty = 1;
}

static void mpris_op_get_state(void *ud, MprisState *st)
{
    App *a = ud;
    PlayerState ps = player_state(a->player);
    st->playback_status = ps == PLAYER_PLAYING ? "Playing"
                         : ps == PLAYER_PAUSED ? "Paused"
                                               : "Stopped";
    st->loop_status = a->single ? "Track" : a->repeat ? "Playlist" : "None";
    int count = a->playlist ? (int)a->playlist->count : 0;
    int has_track = a->current_index >= 0 && a->current_index < count &&
                    ps != PLAYER_STOPPED && a->playlist;
    st->has_track = has_track;
    if (has_track) {
        M3uEntry *e = &a->playlist->entries[a->current_index];
        st->track_id = a->current_index + 1;
        st->title = e->name ? e->name : e->title;
        st->artist = e->artist;
        st->url = e->url;
        st->art_url = a->cover_art_url;
        double dur = e->duration > 0 ? e->duration : player_duration(a->player);
        st->duration_us = dur > 0 ? (int64_t)(dur * 1e6) : -1;
        double pos = player_position(a->player);
        st->position_us = pos > 0 ? (int64_t)(pos * 1e6) : 0;
    } else {
        st->track_id = 0;
        st->duration_us = -1;
        st->position_us = 0;
    }
    st->volume = player_volume(a->player);
    st->can_play = count > 0;
    st->can_pause = ps != PLAYER_STOPPED;
    st->can_go_next = count > 0;
    st->can_go_previous = count > 0;
    st->can_seek = ps != PLAYER_STOPPED;
}

int app_init(App *app, const char *theme_path)
{
    memset(app, 0, sizeof(*app));
    app->ui_last_sec = -1;
    app->ui_last_lyric_line = -1;
    load_config(app);
    playback_report_curl_init();
    tb_init(&app->text);
    theme_default(&app->theme);
    load_theme(app, theme_path);
    app->current_index = -1;
    app->playlist = m3u_parse("", 0);
    app->dirty = 1;

    PlayerCallbacks pcb = {
        .userdata = app,
        .on_change = cb_player_change,
        .on_track = cb_player_track,
    };
    app->player = player_new(&pcb);
    if (!app->player) {
        fprintf(stderr, "ulisten: failed to initialize mpv\n");
        app_free(app);
        return -1;
    }

    MprisOps mops = {
        .userdata = app,
        .next = mpris_op_next,
        .previous = mpris_op_previous,
        .pause = mpris_op_pause,
        .play_pause = mpris_op_play_pause,
        .stop = mpris_op_stop,
        .play = mpris_op_play,
        .seek = mpris_op_seek,
        .set_position = mpris_op_set_position,
        .open_uri = mpris_op_open_uri,
        .set_volume = mpris_op_set_volume,
        .set_loop_status = mpris_op_set_loop_status,
        .quit = mpris_op_quit,
        .get_state = mpris_op_get_state,
    };
    app->mpris = mpris_new(&mops);

    WlCallbacks wcb = {
        .userdata = app,
        .on_key = cb_key,
        .on_pointer_motion = cb_pointer_motion,
        .on_pointer_button = cb_pointer_button,
        .on_pointer_axis = cb_pointer_axis,
        .on_pointer_leave = cb_pointer_leave,
        .on_drop_data = cb_drop_data,
        .on_paste_data = cb_paste_data,
        .on_selection_changed = cb_selection_changed,
        .on_resize = cb_resize,
        .on_close = cb_close,
        .on_redraw = cb_redraw,
    };
    app->window = wl_window_new(&wcb);
    if (!app->window) {
        app_free(app);
        return -1;
    }

    app->ui = ui_new(app);
    if (!app->ui) {
        app_free(app);
        return -1;
    }
    app->visualizer = visualizer_new(app->visualizer_fps);
    app->running = 1;
    return 0;
}

void app_free(App *app)
{
    if (!app)
        return;
    visualizer_free(app->visualizer);
    app->visualizer = NULL;
    app_cover_clear(app);
    app_lyrics_clear(app);
    if (app->report_active)
        app_report_finish(app,
                          app_report_stop_position(app, app->report_last_pos));
    playback_report_free(&app->report);
    ui_free(app->ui);
    app->ui = NULL;
    if (app->window) {
        wl_window_free(app->window);
        app->window = NULL;
    }
    if (app->player) {
        player_free(app->player);
        app->player = NULL;
    }
    if (app->mpris) {
        mpris_free(app->mpris);
        app->mpris = NULL;
    }
    m3u_free(app->playlist);
    app->playlist = NULL;
    free(app->current_url);
    app->current_url = NULL;
    free(app->source_path);
    app->source_path = NULL;
    tb_free(&app->text);
    theme_free(&app->theme);
    free(app->theme_path);
    app->theme_path = NULL;
    free(app->theme_name);
    app->theme_name = NULL;
}

static void app_sync_player_tracks(App *app)
{
    app->player_tracks_dirty = 0;
    if (!app->player)
        return;
    M3uPlaylist *pl = app->playlist;
    size_t count = pl ? pl->count : 0;
    PlayerTrack *tracks = calloc(count ? count : 1, sizeof(*tracks));
    if (!tracks)
        abort();
    for (size_t i = 0; i < count; i++) {
        tracks[i].url = pl->entries[i].url;
        tracks[i].http_headers = pl->entries[i].http_headers;
    }
    player_set_playlist(app->player, tracks, count);
    free(tracks);
}

static void app_flush_player_tracks(App *app)
{
    if (app->player_tracks_dirty)
        app_sync_player_tracks(app);
}

static void app_sync_player_if_due(App *app)
{
    if (!app->player_tracks_dirty)
        return;
    if (app_now_ms() - app->tracks_dirty_at_ms < 150)
        return;
    app_sync_player_tracks(app);
}

void app_text_changed(App *app)
{
    M3uPlaylist *newpl = m3u_parse(app->text.data, app->text.len);
    int found = -1;
    if (app->current_url) {
        if (app->current_index >= 0 &&
            (size_t)app->current_index < newpl->count &&
            strcmp(newpl->entries[app->current_index].url, app->current_url) == 0) {
            found = app->current_index;
        } else {
            for (size_t i = 0; i < newpl->count; i++) {
                if (strcmp(newpl->entries[i].url, app->current_url) == 0) {
                    found = (int)i;
                    break;
                }
            }
        }
    }
    m3u_free(app->playlist);
    app->playlist = newpl;
    if (app->current_url && found < 0)
        app_stop(app);
    else if (app->current_url)
        app->current_index = found;
    else
        app->current_index = -1;

    app->player_tracks_dirty = 1;
    app->tracks_dirty_at_ms = app_now_ms();
    app->modified = 1;
    app->dirty = 1;
    ui_ensure_cursor(app);
}

void app_load_text(App *app, const char *text, size_t len, const char *source_path)
{
    if (app->current_url || player_state(app->player) != PLAYER_STOPPED)
        app_stop(app);
    tb_set(&app->text, text, len);
    free(app->source_path);
    app->source_path = source_path ? xstrdup0(source_path) : NULL;
    app->current_index = -1;
    app_text_changed(app);
    app->modified = 0;
    ui_reset_view(app);
}

void app_new_file(App *app, const char *path)
{
    char *expanded = app_expand_path(path);
    app_load_text(app, "", 0, expanded);
    free(expanded);
}

int app_load_file(App *app, const char *path)
{
    if (!path || !path[0])
        return -1;
    char *expanded = app_expand_path(path);
    if (!expanded)
        return -1;
    errno = 0;
    size_t len = 0;
    char *data = read_file(expanded, &len);
    if (!data) {
        fprintf(stderr, "ulisten: cannot read %s: %s\n", expanded,
                strerror(errno));
        free(expanded);
        return -1;
    }
    app_load_text(app, data, len, expanded);
    free(data);
    free(expanded);
    return 0;
}

void app_play_index(App *app, int index)
{
    if (!app->playlist || index < 0 || (size_t)index >= app->playlist->count)
        return;
    app_flush_player_tracks(app);
    if (app->report_active) {
        double pos = player_position(app->player);
        if (!(pos > 0))
            pos = app->report_last_pos;
        app_report_finish(app, app_report_stop_position(app, pos));
    }
    M3uEntry *e = &app->playlist->entries[index];
    free(app->current_url);
    app->current_url = xstrdup0(e->url);
    app->current_index = index;
    if (player_play_index(app->player, (size_t)index) != 0) {
        free(app->current_url);
        app->current_url = NULL;
        app->current_index = -1;
    }
    app->dirty = 1;
    mpris_update(app->mpris);
}

void app_play_selected(App *app)
{
    if (!app->playlist || app->playlist->count == 0)
        return;
    size_t cursor_line = tb_line_of_offset(&app->text, app->text.cursor);
    int chosen = -1;
    for (size_t i = 0; i < app->playlist->count; i++) {
        if ((size_t)app->playlist->entries[i].line >= cursor_line) {
            chosen = (int)i;
            break;
        }
    }
    if (chosen < 0)
        chosen = (int)app->playlist->count - 1;
    app_play_index(app, chosen);
}

static void app_apply_loop_modes(App *app)
{
    if (app->player)
        player_set_loop(app->player, app->repeat, app->single);
    app->dirty = 1;
}

void app_set_repeat(App *app, int on)
{
    app->repeat = on ? 1 : 0;
    app_apply_loop_modes(app);
}

void app_toggle_repeat(App *app)
{
    app_set_repeat(app, !app->repeat);
}

void app_set_single(App *app, int on)
{
    app->single = on ? 1 : 0;
    app_apply_loop_modes(app);
}

void app_toggle_single(App *app)
{
    app_set_single(app, !app->single);
}

void app_play(App *app)
{
    PlayerState ps = player_state(app->player);
    if (ps == PLAYER_STOPPED) {
        if (!app->playlist || app->playlist->count == 0)
            return;
        int idx = (app->current_index >= 0 &&
                   (size_t)app->current_index < app->playlist->count)
                      ? app->current_index
                      : 0;
        app_play_index(app, idx);
    } else {
        app_flush_player_tracks(app);
        player_set_pause(app->player, 0);
        app->dirty = 1;
    }
    mpris_update(app->mpris);
}

void app_pause(App *app)
{
    app_flush_player_tracks(app);
    if (player_state(app->player) == PLAYER_PLAYING)
        player_set_pause(app->player, 1);
    app->dirty = 1;
    mpris_update(app->mpris);
}

void app_toggle_pause(App *app)
{
    if (player_state(app->player) == PLAYER_STOPPED)
        app_play(app);
    else {
        app_flush_player_tracks(app);
        player_toggle_pause(app->player);
        app->dirty = 1;
        mpris_update(app->mpris);
    }
}

void app_stop(App *app)
{
    app_cover_clear(app);
    app_lyrics_clear(app);
    if (app->report_active) {
        double pos = player_position(app->player);
        if (!(pos > 0))
            pos = app->report_last_pos;
        app_report_finish(app, app_report_stop_position(app, pos));
    }
    if (app->player)
        player_stop(app->player);
    free(app->current_url);
    app->current_url = NULL;
    app->current_index = -1;
    app->dirty = 1;
    mpris_update(app->mpris);
}

void app_next(App *app)
{
    if (!app->playlist || app->playlist->count == 0)
        return;
    int count = (int)app->playlist->count;
    int idx = app->current_index;
    int next = idx < 0 ? 0 : idx + 1;
    if (next >= count)
        next = 0;
    app_play_index(app, next);
}

void app_prev(App *app)
{
    if (!app->playlist || app->playlist->count == 0)
        return;
    int count = (int)app->playlist->count;
    int idx = app->current_index;
    int prev = idx <= 0 ? (idx == 0 ? count - 1 : 0) : idx - 1;
    app_play_index(app, prev);
}

void app_seek_relative(App *app, double seconds)
{
    PlayerState ps = player_state(app->player);
    if (ps == PLAYER_STOPPED)
        return;
    double pos = player_position(app->player);
    double target = pos + seconds;
    if (target < 0)
        target = 0;
    double dur = player_duration(app->player);
    if (dur > 0 && target > dur)
        target = dur;
    player_seek_relative(app->player, seconds);
    mpris_emit_seeked(app->mpris, (int64_t)(target * 1e6));
    app_report_after_seek(app, target);
    app->dirty = 1;
}

void app_seek_absolute(App *app, double seconds)
{
    if (player_state(app->player) == PLAYER_STOPPED)
        return;
    if (seconds < 0)
        seconds = 0;
    double dur = player_duration(app->player);
    if (dur > 0 && seconds > dur)
        seconds = dur;
    player_seek_absolute(app->player, seconds);
    mpris_emit_seeked(app->mpris, (int64_t)(seconds * 1e6));
    app_report_after_seek(app, seconds);
    app->dirty = 1;
}

int app_save_to(App *app, const char *path)
{
    if (!path || !path[0])
        path = app->source_path;
    if (!path || !path[0])
        path = "playlist.m3u";
    char *target = app_expand_path(path);
    if (!target)
        return -1;
    FILE *fp = fopen(target, "wb");
    if (!fp) {
        fprintf(stderr, "ulisten: cannot save %s: %s\n", target, strerror(errno));
        free(target);
        return -1;
    }
    size_t written = app->text.len ? fwrite(app->text.data, 1, app->text.len, fp) : 0;
    int bad = written != app->text.len || fflush(fp) != 0 || ferror(fp);
    if (fclose(fp) != 0)
        bad = 1;
    if (bad) {
        fprintf(stderr, "ulisten: failed writing %s\n", target);
        free(target);
        return -1;
    }
    free(app->source_path);
    app->source_path = target;
    app->modified = 0;
    return 0;
}

int app_save(App *app)
{
    return app_save_to(app, NULL);
}

void app_open_uri(App *app, const char *uri)
{
    if (!uri || !uri[0])
        return;
    size_t ulen = strlen(uri);
    if (app->text.len > 0 && app->text.data[app->text.len - 1] != '\n')
        tb_insert(&app->text, "\n", 1);
    tb_insert(&app->text, uri, ulen);
    tb_insert(&app->text, "\n", 1);
    app_text_changed(app);
    app_play_index(app, (int)app->playlist->count - 1);
}

static char *uri_to_path(const char *uri, size_t len)
{
    while (len > 0 && (uri[len - 1] == '\r' || uri[len - 1] == ' ')) {
        len--;
    }
    if (len == 0)
        return NULL;
    if (len >= 7 && strncasecmp(uri, "file://", 7) == 0) {
        const char *host = uri + 7;
        size_t rest = len - 7;
        const char *slash = memchr(host, '/', rest);
        if (!slash)
            return NULL;
        size_t host_len = (size_t)(slash - host);
        if (host_len > 0 && !(host_len == 9 && strncasecmp(host, "localhost", 9) == 0))
            return NULL;
        size_t plen = (size_t)((uri + len) - slash);
        char *out = malloc(plen + 1);
        if (!out)
            abort();
        size_t o = 0;
        for (size_t i = 0; i < plen; i++) {
            if (slash[i] == '%' && i + 2 < plen) {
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
        return out;
    }
    if (uri[0] == '/') {
        char *out = malloc(len + 1);
        if (!out)
            abort();
        memcpy(out, uri, len);
        out[len] = '\0';
        return out;
    }
    return NULL;
}

static int has_m3u_ext(const char *path)
{
    size_t n = strlen(path);
    if (n >= 4 && strcasecmp(path + n - 4, ".m3u") == 0)
        return 1;
    if (n >= 5 && strcasecmp(path + n - 5, ".m3u8") == 0)
        return 1;
    return 0;
}

/* Returns 1 if any m3u files were loaded. */
static int process_uri_list(App *app, const char *data, size_t len)
{
    char *combined = NULL;
    size_t combined_len = 0, combined_cap = 0;
    char *single_path = NULL;
    int count = 0;

    size_t pos = 0;
    while (pos < len) {
        size_t start = pos;
        while (pos < len && data[pos] != '\n')
            pos++;
        size_t end = pos;
        if (pos < len)
            pos++;
        while (start < end && (data[start] == ' ' || data[start] == '\r'))
            start++;
        while (end > start && (data[end - 1] == '\r' || data[end - 1] == ' '))
            end--;
        if (start == end || data[start] == '#')
            continue;
        char *uri = malloc(end - start + 1);
        if (!uri)
            abort();
        memcpy(uri, data + start, end - start);
        uri[end - start] = '\0';
        char *path = uri_to_path(uri, end - start);
        free(uri);
        if (!path)
            continue;
        if (!has_m3u_ext(path)) {
            free(path);
            continue;
        }
        size_t flen = 0;
        char *content = read_file(path, &flen);
        if (!content) {
            fprintf(stderr, "ulisten: cannot read %s: %s\n", path, strerror(errno));
            free(path);
            continue;
        }
        if (combined_len + flen + 2 > combined_cap) {
            size_t need = combined_len + flen + 2;
            size_t ncap = combined_cap ? combined_cap : 4096;
            while (ncap < need)
                ncap *= 2;
            char *n = realloc(combined, ncap);
            if (!n)
                abort();
            combined = n;
            combined_cap = ncap;
        }
        if (combined_len > 0 && combined[combined_len - 1] != '\n')
            combined[combined_len++] = '\n';
        memcpy(combined + combined_len, content, flen);
        combined_len += flen;
        combined[combined_len] = '\0';
        free(content);
        count++;
        if (count == 1)
            single_path = path;
        else {
            free(single_path);
            single_path = NULL;
            free(path);
        }
    }

    if (count > 0) {
        app_load_text(app, combined ? combined : "", combined_len, single_path);
    }
    free(combined);
    free(single_path);
    return count > 0;
}

static int mime_is_playlist(const char *mime)
{
    return strcasecmp(mime, "audio/x-mpegurl") == 0 ||
           strcasecmp(mime, "audio/mpegurl") == 0 ||
           strcasecmp(mime, "application/x-mpegurl") == 0 ||
           strcasecmp(mime, "application/vnd.apple.mpegurl") == 0 ||
           strcasecmp(mime, "text/x-mpegurl") == 0;
}

void app_drop_data(App *app, const char *mime, const char *data, size_t len)
{
    if (!mime || !data)
        return;
    if (strncasecmp(mime, "text/uri-list", 13) == 0) {
        process_uri_list(app, data, len);
        return;
    }
    if (strncasecmp(mime, "text/plain", 10) == 0 ||
        strcasecmp(mime, "UTF8_STRING") == 0 || mime_is_playlist(mime)) {
        app_load_text(app, data, len, NULL);
    }
}

void app_paste_data(App *app, const char *mime, const char *data, size_t len)
{
    if (!mime || !data)
        return;
    if (ui_handle_paste_data(app, mime, data, len))
        return;
    if (strncasecmp(mime, "text/uri-list", 13) == 0) {
        process_uri_list(app, data, len);
        return;
    }
    tb_insert(&app->text, data, len);
    app_text_changed(app);
}

/* Redraw only when a visible value (track time in whole seconds or the active
 * synced lyrics line) actually changes instead of on every loop iteration. */
static void app_ui_tick(App *app)
{
    if (!app || !app->player)
        return;
    if (player_state(app->player) == PLAYER_STOPPED) {
        app->ui_last_sec = -1;
        app->ui_last_lyric_line = -1;
        return;
    }
    double pos = player_position(app->player);
    if (!(pos >= 0))
        pos = 0;
    long sec = (long)pos;
    if (sec != app->ui_last_sec) {
        app->ui_last_sec = sec;
        app->dirty = 1;
    }
    if (app->lyrics.synced && app->lyrics.count > 0) {
        int64_t pos_ms = (int64_t)llround(pos * 1000.0);
        int cur = -1;
        for (size_t i = 0; i < app->lyrics.count; i++) {
            if (app->lyrics.lines[i].time_ms <= pos_ms)
                cur = (int)i;
            else
                break;
        }
        if (cur != app->ui_last_lyric_line) {
            app->ui_last_lyric_line = cur;
            app->dirty = 1;
        }
    } else if (app->ui_last_lyric_line != -1) {
        app->ui_last_lyric_line = -1;
    }
}

static void app_apply_config_values(App *app, const ConfigValues *v)
{
    if (v->lyrics_enabled != app->lyrics_enabled) {
        app->lyrics_enabled = v->lyrics_enabled;
        if (!app->lyrics_enabled) {
            app_lyrics_clear(app);
        } else if (app->current_url && app->player &&
                   player_state(app->player) != PLAYER_STOPPED) {
            app_lyrics_start(app);
        }
        app->dirty = 1;
    }
    if (v->cover_enabled != app->cover_enabled) {
        app->cover_enabled = v->cover_enabled;
        if (!app->cover_enabled) {
            app_cover_clear(app);
        } else {
            app->cover_attempts = 0;
            app->cover_next_try_ms = 0;
            app->cover_fetch_done = 0;
        }
        app->dirty = 1;
    }
    if (v->visualizer_enabled != app->visualizer_enabled) {
        app->visualizer_enabled = v->visualizer_enabled;
        if (!app->visualizer_enabled)
            visualizer_stop(app->visualizer);
        app->dirty = 1;
    }
    if (v->visualizer_fps != app->visualizer_fps) {
        app->visualizer_fps = v->visualizer_fps;
        visualizer_set_fps(app->visualizer, app->visualizer_fps);
        visualizer_stop(app->visualizer);
        app->dirty = 1;
    }
    if (v->streamer_mode != app->streamer_mode) {
        app->streamer_mode = v->streamer_mode;
        app->dirty = 1;
    }
    if (v->font_size != app->font_size) {
        app->font_size = v->font_size;
        ui_set_font_size(app, app->font_size);
        app->dirty = 1;
    }
    if (!app->theme_locked) {
        const char *want = (v->theme_name && v->theme_name[0])
                               ? v->theme_name
                               : NULL;
        const char *have = (app->theme_name && app->theme_name[0])
                               ? app->theme_name
                               : NULL;
        int changed = (want && (!have || strcmp(want, have) != 0)) ||
                      (!want && have);
        if (changed) {
            if (want) {
                app_select_theme(app, want);
            } else {
                free(app->theme_name);
                app->theme_name = NULL;
                load_theme(app, NULL);
                app->dirty = 1;
            }
        }
    }
}

/* Poll theme and config files for external edits (hot reload). */
static void app_watch_tick(App *app)
{
    int64_t now = app_now_ms();
    if (now < app->watch_next_ms)
        return;
    app->watch_next_ms = now + 200;

    if (app->theme_path) {
        FileStamp st;
        file_stamp(app->theme_path, &st);
        if (!stamp_equal(&st, &app->theme_stamp)) {
            app->theme_stamp = st;
            int loaded = 0;
            char *err = NULL;
            if (st.exists &&
                theme_load_yaml(&app->theme, app->theme_path, &err) == 0) {
                loaded = 1;
            } else if (st.exists) {
                fprintf(stderr, "ulisten: theme %s: %s\n", app->theme_path,
                        err ? err : "failed to load");
            }
            free(err);
            if (!loaded) {
                theme_free(&app->theme);
                theme_default(&app->theme);
            }
            app->dirty = 1;
        }
    }

    char *path = config_file_path();
    if (path) {
        FileStamp st;
        file_stamp(path, &st);
        if (!stamp_equal(&st, &app->config_stamp)) {
            app->config_stamp = st;
            ConfigValues v;
            config_defaults(&v);
            config_read_file(path, &v);
            config_apply_env(&v);
            app_apply_config_values(app, &v);
            config_free(&v);
        }
        free(path);
    }
}

int app_run(App *app)
{
    while (app->running) {
        app_watch_tick(app);
        int playing = player_state(app->player) == PLAYER_PLAYING;
        if (app->visualizer_enabled && playing)
            visualizer_start(app->visualizer);
        if (visualizer_tick(app->visualizer,
                            app->visualizer_enabled && playing))
            app->dirty = 1;
        app_sync_player_if_due(app);
        app_report_tick(app);
        app_cover_tick(app);
        app_lyrics_tick(app);
        app_ui_tick(app);
        ui_tick(app);
        mpris_update(app->mpris);
        if (app->dirty) {
            app->dirty = 0;
            ui_draw(app);
        }

        int timeout = 100;
        int wt = wl_window_next_timeout_ms(app->window);
        if (wt >= 0 && wt < timeout)
            timeout = wt;

        if (wl_window_prepare_read(app->window) < 0)
            break;

        struct pollfd fds[7];
        int nfds = 0;
        int i_wl = nfds++;
        fds[i_wl] = (struct pollfd){ .fd = wl_window_fd(app->window), .events = POLLIN };
        int i_player = -1;
        int pfd = player_fd(app->player);
        if (pfd >= 0) {
            i_player = nfds++;
            fds[i_player] = (struct pollfd){ .fd = pfd, .events = POLLIN };
        }
        int mfd = mpris_fd(app->mpris);
        if (mfd >= 0)
            fds[nfds++] = (struct pollfd){ .fd = mfd, .events = POLLIN };
        int i_paste = -1;
        int paste_fd = wl_window_paste_fd(app->window);
        if (paste_fd >= 0) {
            i_paste = nfds++;
            fds[i_paste] = (struct pollfd){ .fd = paste_fd, .events = POLLIN };
        }
        int i_drop = -1;
        int drop_fd = wl_window_drop_fd(app->window);
        if (drop_fd >= 0) {
            i_drop = nfds++;
            fds[i_drop] = (struct pollfd){ .fd = drop_fd, .events = POLLIN };
        }
        int i_vis = -1;
        int vis_fd = visualizer_fd(app->visualizer);
        if (vis_fd >= 0) {
            i_vis = nfds++;
            fds[i_vis] = (struct pollfd){ .fd = vis_fd, .events = POLLIN };
        }

        int pr = poll(fds, (nfds_t)nfds, timeout);
        if (pr < 0) {
            wl_window_cancel_read(app->window);
            if (errno == EINTR)
                continue;
            break;
        }

        if (fds[i_wl].revents & (POLLIN | POLLERR | POLLHUP)) {
            if (wl_window_read_events(app->window) < 0)
                break;
        } else {
            wl_window_cancel_read(app->window);
        }

        if (i_player >= 0 && (fds[i_player].revents & POLLIN))
            player_poll(app->player);
        if (i_paste >= 0 && (fds[i_paste].revents & (POLLIN | POLLHUP)))
            wl_window_handle_paste_fd(app->window);
        if (i_drop >= 0 && (fds[i_drop].revents & (POLLIN | POLLHUP)))
            wl_window_handle_drop_fd(app->window);
        if (i_vis >= 0 && (fds[i_vis].revents & (POLLIN | POLLHUP))) {
            if (visualizer_handle_fd(app->visualizer))
                app->dirty = 1;
        }
        /* Drain pending bus work and flush replies/signals. */
        mpris_dispatch(app->mpris);

        wl_window_tick(app->window);
    }
    return 0;
}
