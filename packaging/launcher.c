#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef LOADER_NAME
#error "LOADER_NAME must be defined"
#endif

int main(int argc, char **argv)
{
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n <= 0)
        return 127;
    exe[n] = '\0';

    char root[PATH_MAX];
    const char *rel_prefix = "";
#ifdef ULISTEN_LAYOUT_USR
    const char *appdir = getenv("APPDIR");
    if (appdir && appdir[0]) {
        if (snprintf(root, sizeof(root), "%s", appdir) >= (int)sizeof(root))
            return 127;
    } else {
        char *slash = strrchr(exe, '/');
        if (!slash)
            return 127;
        *slash = '\0';
        if (snprintf(root, sizeof(root), "%s", exe) >= (int)sizeof(root))
            return 127;
    }
    rel_prefix = "/usr";
#else
    char *slash = strrchr(exe, '/');
    if (!slash)
        return 127;
    *slash = '\0';
    slash = strrchr(exe, '/');
    if (slash)
        *slash = '\0';
    else
        strcpy(exe, ".");
    if (snprintf(root, sizeof(root), "%s", exe) >= (int)sizeof(root))
        return 127;
#endif

    char libdir[PATH_MAX];
    char loader[PATH_MAX];
    char binary[PATH_MAX];
    char etcdir[PATH_MAX];
    char path[PATH_MAX];
    if (snprintf(libdir, sizeof(libdir), "%s%s/lib", root, rel_prefix) >=
            (int)sizeof(libdir) ||
        snprintf(loader, sizeof(loader), "%s/%s", libdir, LOADER_NAME) >=
            (int)sizeof(loader) ||
        snprintf(binary, sizeof(binary), "%s/ulisten/ulisten", libdir) >=
            (int)sizeof(binary) ||
        snprintf(etcdir, sizeof(etcdir), "%s%s/etc", root, rel_prefix) >=
            (int)sizeof(etcdir))
        return 127;

    snprintf(path, sizeof(path), "%s/fonts/fonts.conf", etcdir);
    setenv("FONTCONFIG_FILE", path, 1);
    snprintf(path, sizeof(path), "%s/ssl/certs/ca-bundle.crt", etcdir);
    setenv("SSL_CERT_FILE", path, 1);
    setenv("CURL_CA_BUNDLE", path, 1);

    snprintf(path, sizeof(path), "%s/spa-0.2", libdir);
    setenv("SPA_PLUGIN_DIR", path, 1);
    snprintf(path, sizeof(path), "%s/pipewire-0.3", libdir);
    setenv("PIPEWIRE_MODULE_DIR", path, 1);
    snprintf(path, sizeof(path), "%s/alsa-lib", libdir);
    setenv("ALSA_PLUGIN_DIR", path, 1);

    /* Never let the host or caller inject foreign libraries into the
     * bundled glibc/loader. */
    unsetenv("LD_LIBRARY_PATH");
    unsetenv("LD_PRELOAD");
    unsetenv("LD_AUDIT");

    char **args = calloc((size_t)argc + 4, sizeof(*args));
    if (!args)
        return 127;
    int o = 0;
    args[o++] = loader;
    args[o++] = (char *)"--library-path";
    args[o++] = libdir;
    args[o++] = binary;
    for (int i = 1; i < argc; i++)
        args[o++] = argv[i];
    args[o] = NULL;
    execv(loader, args);
    fprintf(stderr, "ulisten: cannot execute %s: %s\n", loader,
            strerror(errno));
    return 127;
}
