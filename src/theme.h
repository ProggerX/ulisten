#ifndef ULISTEN_THEME_H
#define ULISTEN_THEME_H

#include <stdint.h>

typedef struct {
    char *scheme;
    char *author;
    uint32_t base[16]; /* base00..base0F as 0xRRGGBB */
} Theme;

void theme_default(Theme *theme);
void theme_free(Theme *theme);
/* Returns 0 on success. On failure returns -1 and sets *err (malloc'd) if err. */
int theme_load_yaml(Theme *theme, const char *path, char **err);

#endif
