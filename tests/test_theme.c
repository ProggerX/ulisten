#include "theme.h"
#include "test.h"

#include <unistd.h>

static void write_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    if (!fp)
        return;
    fputs(content, fp);
    fclose(fp);
}

int main(void)
{
    Theme t;
    theme_default(&t);
    CHECK_STR(t.scheme, "Gruvbox Material Dark, Medium");
    CHECK(t.base[0] == 0x292828);
    CHECK(t.base[5] == 0xddc7a1);
    CHECK(t.base[13] == 0x7daea3);
    CHECK(t.base[15] == 0xbd6f3e);
    theme_free(&t);

    char path[] = "/tmp/ulisten-theme-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0)
        close(fd);

    write_file(path,
        "scheme: \"Test Scheme\"\n"
        "author: \"Tester\"\n"
        "palette:\n"
        "  base00: \"000000\"\n"
        "  base01: \"111111\"\n"
        "  base02: \"222222\"\n"
        "  base03: \"333333\"\n"
        "  base04: \"444444\"\n"
        "  base05: \"555555\"\n"
        "  base06: \"666666\"\n"
        "  base07: \"777777\"\n"
        "  base08: \"888888\"\n"
        "  base09: \"999999\"\n"
        "  base0A: \"aaaaaa\"\n"
        "  base0B: \"bbbbbb\"\n"
        "  base0C: \"cccccc\"\n"
        "  base0D: \"dddddd\"\n"
        "  base0E: \"eeeeee\"\n"
        "  base0F: \"ffffff\"\n");

    theme_default(&t);
    char *err = NULL;
    int rc = theme_load_yaml(&t, path, &err);
    CHECK(rc == 0);
    CHECK(err == NULL);
    CHECK_STR(t.scheme, "Test Scheme");
    CHECK_STR(t.author, "Tester");
    CHECK(t.base[0] == 0x000000);
    CHECK(t.base[5] == 0x555555);
    CHECK(t.base[10] == 0xaaaaaa);
    CHECK(t.base[15] == 0xffffff);
    free(err);
    err = NULL;
    theme_free(&t);

    /* Missing palette entry must fail. */
    write_file(path,
        "scheme: \"Broken\"\n"
        "palette:\n"
        "  base00: \"000000\"\n"
        "  base01: \"111111\"\n");
    theme_default(&t);
    rc = theme_load_yaml(&t, path, &err);
    CHECK(rc != 0);
    CHECK(err != NULL);
    free(err);
    err = NULL;
    theme_free(&t);

    /* Bad color must fail. */
    write_file(path,
        "palette:\n"
        "  base00: \"zzzzzz\"\n"
        "  base01: \"111111\"\n"
        "  base02: \"222222\"\n"
        "  base03: \"333333\"\n"
        "  base04: \"444444\"\n"
        "  base05: \"555555\"\n"
        "  base06: \"666666\"\n"
        "  base07: \"777777\"\n"
        "  base08: \"888888\"\n"
        "  base09: \"999999\"\n"
        "  base0A: \"aaaaaa\"\n"
        "  base0B: \"bbbbbb\"\n"
        "  base0C: \"cccccc\"\n"
        "  base0D: \"dddddd\"\n"
        "  base0E: \"eeeeee\"\n"
        "  base0F: \"ffffff\"\n");
    theme_default(&t);
    rc = theme_load_yaml(&t, path, &err);
    CHECK(rc != 0);
    CHECK(err != NULL);
    free(err);
    err = NULL;
    theme_free(&t);

    /* Repo example themes load (including tinted-theming "name" key and #hex). */
    theme_default(&t);
    rc = theme_load_yaml(&t, "themes/base16-default-dark.yaml", &err);
    CHECK(rc == 0);
    CHECK(err == NULL);
    CHECK(t.base[0] == 0x181818);
    CHECK(t.base[13] == 0x7cafc2);
    free(err);
    err = NULL;
    theme_free(&t);

    theme_default(&t);
    rc = theme_load_yaml(&t, "themes/gruvbox-material-dark-medium.yaml", &err);
    CHECK(rc == 0);
    CHECK(err == NULL);
    CHECK_STR(t.scheme, "Gruvbox Material Dark, Medium");
    CHECK(t.base[0] == 0x292828);
    CHECK(t.base[5] == 0xddc7a1);
    CHECK(t.base[13] == 0x7daea3);
    CHECK(t.base[15] == 0xbd6f3e);
    free(err);
    theme_free(&t);

    unlink(path);
    return test_summary("test_theme");
}
