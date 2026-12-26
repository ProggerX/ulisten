#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app.h"

static void print_usage(const char *argv0)
{
    fprintf(stderr,
            "usage: %s [--theme FILE] [PLAYLIST.m3u]\n"
            "\n"
            "Minimal M3U music player (raw Wayland + Cairo/Pango + libmpv).\n"
            "\n"
            "options:\n"
            "  -t, --theme FILE   base16 YAML color scheme (also ULISTEN_THEME)\n"
            "  -h, --help         show this help\n",
            argv0);
}

int main(int argc, char **argv)
{
    const char *theme = NULL;
    const char *file = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--theme") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "%s: --theme requires a file\n", argv[0]);
                return 2;
            }
            theme = argv[++i];
            continue;
        }
        if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "%s: unknown option %s\n", argv[0], argv[i]);
            print_usage(argv[0]);
            return 2;
        }
        if (!file) {
            file = argv[i];
        } else {
            fprintf(stderr, "%s: only one playlist file is supported\n", argv[0]);
            return 2;
        }
    }

    App app;
    if (app_init(&app, theme) != 0)
        return 1;
    if (file) {
        char *expanded = app_expand_path(file);
        if (!expanded) {
            app_free(&app);
            return 1;
        }
        if (access(expanded, R_OK) != 0 && errno == ENOENT) {
            app_new_file(&app, expanded);
        } else if (app_load_file(&app, expanded) != 0) {
            free(expanded);
            app_free(&app);
            return 1;
        }
        free(expanded);
    }
    int rc = app_run(&app);
    app_free(&app);
    return rc;
}
