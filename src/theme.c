#include "theme.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yaml.h>

static char *xstrdup(const char *s)
{
    char *p = strdup(s ? s : "");
    if (!p)
        abort();
    return p;
}

void theme_default(Theme *t)
{
    memset(t, 0, sizeof(*t));
    t->scheme = xstrdup("Gruvbox Material Dark, Medium");
    t->author = xstrdup(
        "Mayush Kumar (https://github.com/MayushKumar), "
        "sainnhe (https://github.com/sainnhe/gruvbox-material-vscode)");
    static const uint32_t colors[16] = {
        0x292828, 0x32302f, 0x504945, 0x665c54,
        0xbdae93, 0xddc7a1, 0xebdbb2, 0xfbf1c7,
        0xea6962, 0xe78a4e, 0xd8a657, 0xa9b665,
        0x89b482, 0x7daea3, 0xd3869b, 0xbd6f3e,
    };
    memcpy(t->base, colors, sizeof(colors));
}

void theme_free(Theme *t)
{
    if (!t)
        return;
    free(t->scheme);
    free(t->author);
    memset(t, 0, sizeof(*t));
}

static int parse_hex_color(const char *s, uint32_t *out)
{
    if (!s)
        return -1;
    while (*s && isspace((unsigned char)*s))
        s++;
    if (*s == '#')
        s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1]))
        n--;
    if (n != 6)
        return -1;
    uint32_t v = 0;
    for (size_t i = 0; i < 6; i++) {
        int c = (unsigned char)s[i];
        int h;
        if (c >= '0' && c <= '9')
            h = c - '0';
        else if (c >= 'a' && c <= 'f')
            h = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F')
            h = c - 'A' + 10;
        else
            return -1;
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return 0;
}

static int parse_base_key(const char *key)
{
    if (strncmp(key, "base", 4) != 0)
        return -1;
    const char *p = key + 4;
    if (strlen(p) != 2)
        return -1;
    if (p[0] < '0' || p[0] > '1')
        return -1;
    int hi = p[0] - '0';
    int lo;
    if (p[1] >= '0' && p[1] <= '9')
        lo = p[1] - '0';
    else if (p[1] >= 'A' && p[1] <= 'F')
        lo = p[1] - 'A' + 10;
    else if (p[1] >= 'a' && p[1] <= 'f')
        lo = p[1] - 'a' + 10;
    else
        return -1;
    return hi * 16 + lo;
}

static void set_err(char **err, const char *msg)
{
    if (err && !*err)
        *err = xstrdup(msg);
}

static int next_event(yaml_parser_t *parser, yaml_event_t *event)
{
    if (!yaml_parser_parse(parser, event)) {
        return -1;
    }
    return 0;
}

/* Consume a value node (scalar or nested collection) and optionally dup scalar. */
static int consume_value(yaml_parser_t *parser, yaml_event_t *ev, char **scalar_out)
{
    if (scalar_out)
        *scalar_out = NULL;
    if (ev->type == YAML_SCALAR_EVENT) {
        if (scalar_out)
            *scalar_out = xstrdup((const char *)ev->data.scalar.value);
        yaml_event_delete(ev);
        return 0;
    }
    if (ev->type == YAML_MAPPING_START_EVENT || ev->type == YAML_SEQUENCE_START_EVENT) {
        yaml_event_type_t stack[64];
        int depth = 0;
        stack[depth++] = ev->type == YAML_MAPPING_START_EVENT
                             ? YAML_MAPPING_END_EVENT
                             : YAML_SEQUENCE_END_EVENT;
        yaml_event_delete(ev);
        while (depth > 0) {
            if (next_event(parser, ev) < 0)
                return -1;
            if (ev->type == YAML_MAPPING_START_EVENT ||
                ev->type == YAML_SEQUENCE_START_EVENT) {
                if (depth >= 64) {
                    yaml_event_delete(ev);
                    return -1;
                }
                stack[depth++] = ev->type == YAML_MAPPING_START_EVENT
                                     ? YAML_MAPPING_END_EVENT
                                     : YAML_SEQUENCE_END_EVENT;
            } else if (ev->type == stack[depth - 1]) {
                depth--;
            }
            yaml_event_delete(ev);
        }
        return 0;
    }
    yaml_event_delete(ev);
    return -1;
}

int theme_load_yaml(Theme *theme, const char *path, char **err)
{
    if (err)
        *err = NULL;
    FILE *fp = fopen(path, "r");
    if (!fp) {
        set_err(err, "cannot open theme file");
        return -1;
    }

    yaml_parser_t parser;
    if (!yaml_parser_initialize(&parser)) {
        fclose(fp);
        set_err(err, "yaml parser init failed");
        return -1;
    }
    yaml_parser_set_input_file(&parser, fp);

    Theme parsed;
    memset(&parsed, 0, sizeof(parsed));
    unsigned seen = 0;
    int ok = 0;

    yaml_event_t ev;
    while (ok == 0 && next_event(&parser, &ev) == 0) {
        if (ev.type == YAML_STREAM_END_EVENT) {
            yaml_event_delete(&ev);
            break;
        }
        if (ev.type == YAML_DOCUMENT_START_EVENT || ev.type == YAML_STREAM_START_EVENT ||
            ev.type == YAML_DOCUMENT_END_EVENT || ev.type == YAML_STREAM_END_EVENT) {
            yaml_event_delete(&ev);
            continue;
        }
        if (ev.type != YAML_MAPPING_START_EVENT) {
            yaml_event_delete(&ev);
            set_err(err, "theme must be a YAML mapping");
            goto fail;
        }
        yaml_event_delete(&ev);

        for (;;) {
            if (next_event(&parser, &ev) < 0) {
                set_err(err, "YAML parse error");
                goto fail;
            }
            if (ev.type == YAML_MAPPING_END_EVENT) {
                yaml_event_delete(&ev);
                ok = 1;
                break;
            }
            if (ev.type != YAML_SCALAR_EVENT) {
                yaml_event_delete(&ev);
                set_err(err, "expected scalar key in theme mapping");
                goto fail;
            }
            char *key = xstrdup((const char *)ev.data.scalar.value);
            yaml_event_delete(&ev);

            if (next_event(&parser, &ev) < 0) {
                free(key);
                set_err(err, "YAML parse error");
                goto fail;
            }
            if (strcmp(key, "palette") == 0) {
                if (ev.type != YAML_MAPPING_START_EVENT) {
                    yaml_event_delete(&ev);
                    free(key);
                    set_err(err, "palette must be a YAML mapping");
                    goto fail;
                }
                yaml_event_delete(&ev);
                for (;;) {
                    if (next_event(&parser, &ev) < 0) {
                        free(key);
                        set_err(err, "YAML parse error");
                        goto fail;
                    }
                    if (ev.type == YAML_MAPPING_END_EVENT) {
                        yaml_event_delete(&ev);
                        break;
                    }
                    if (ev.type != YAML_SCALAR_EVENT) {
                        yaml_event_delete(&ev);
                        free(key);
                        set_err(err, "expected scalar palette key");
                        goto fail;
                    }
                    char *pkey = xstrdup((const char *)ev.data.scalar.value);
                    yaml_event_delete(&ev);
                    if (next_event(&parser, &ev) < 0) {
                        free(pkey);
                        free(key);
                        set_err(err, "YAML parse error");
                        goto fail;
                    }
                    char *val = NULL;
                    int idx = parse_base_key(pkey);
                    if (consume_value(&parser, &ev, &val) < 0) {
                        free(pkey);
                        free(key);
                        set_err(err, "bad palette value");
                        goto fail;
                    }
                    if (idx >= 0 && idx < 16) {
                        uint32_t rgb;
                        if (parse_hex_color(val, &rgb) == 0) {
                            parsed.base[idx] = rgb;
                            seen |= 1u << idx;
                        } else {
                            free(val);
                            free(pkey);
                            free(key);
                            set_err(err, "invalid base16 color (expected 6 hex digits)");
                            goto fail;
                        }
                    }
                    free(val);
                    free(pkey);
                }
            } else if (strcmp(key, "scheme") == 0 || strcmp(key, "name") == 0 ||
                       strcmp(key, "author") == 0) {
                char *val = NULL;
                if (consume_value(&parser, &ev, &val) < 0) {
                    free(key);
                    set_err(err, "bad scalar value");
                    goto fail;
                }
                if (strcmp(key, "scheme") == 0 || strcmp(key, "name") == 0) {
                    free(parsed.scheme);
                    parsed.scheme = val;
                } else {
                    free(parsed.author);
                    parsed.author = val;
                }
            } else {
                if (consume_value(&parser, &ev, NULL) < 0) {
                    free(key);
                    set_err(err, "bad YAML value");
                    goto fail;
                }
            }
            free(key);
        }
    }

    if (!ok) {
        set_err(err, "invalid theme YAML");
        goto fail;
    }
    if (seen != 0xFFFFu) {
        set_err(err, "theme palette is missing base00..base0F entries");
        goto fail;
    }

    theme_free(theme);
    *theme = parsed;
    if (!theme->scheme)
        theme->scheme = xstrdup("base16");
    yaml_parser_delete(&parser);
    fclose(fp);
    return 0;

fail:
    theme_free(&parsed);
    yaml_parser_delete(&parser);
    fclose(fp);
    return -1;
}
