#include "textbuf.h"

#include <stdlib.h>
#include <string.h>

static void tb_reserve(TextBuffer *tb, size_t need)
{
    if (need <= tb->cap)
        return;
    size_t cap = tb->cap ? tb->cap : 64;
    while (cap < need)
        cap *= 2;
    char *p = realloc(tb->data, cap);
    if (!p)
        abort();
    tb->data = p;
    tb->cap = cap;
}

static void snap_free(TbSnap *s)
{
    free(s->data);
    s->data = NULL;
    s->len = 0;
}

static void snaps_clear(TbSnap **snaps, size_t *count, size_t *cap)
{
    for (size_t i = 0; i < *count; i++)
        snap_free(&(*snaps)[i]);
    free(*snaps);
    *snaps = NULL;
    *count = 0;
    *cap = 0;
}

static void snap_push(TbSnap **snaps, size_t *count, size_t *cap, const TextBuffer *tb)
{
    if (*count >= 200) {
        snap_free(&(*snaps)[0]);
        memmove(*snaps, *snaps + 1, (*count - 1) * sizeof(**snaps));
        (*count)--;
    }
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 16;
        TbSnap *p = realloc(*snaps, ncap * sizeof(*p));
        if (!p)
            abort();
        *snaps = p;
        *cap = ncap;
    }
    TbSnap *s = &(*snaps)[(*count)++];
    s->len = tb->len;
    s->data = malloc(tb->len + 1);
    if (!s->data)
        abort();
    if (tb->len && tb->data)
        memcpy(s->data, tb->data, tb->len);
    s->data[tb->len] = '\0';
    s->cursor = tb->cursor;
    s->anchor = tb->anchor;
}

static void snap_restore(TextBuffer *tb, const TbSnap *s)
{
    tb_reserve(tb, s->len + 1);
    if (s->len)
        memcpy(tb->data, s->data, s->len);
    tb->len = s->len;
    tb->data[tb->len] = '\0';
    tb->cursor = s->cursor;
    tb->anchor = s->anchor;
    tb->goal_set = 0;
}

static void tb_before_change(TextBuffer *tb)
{
    if (tb->group_depth > 0) {
        if (tb->group_pushed)
            return;
        tb->group_pushed = 1;
    }
    snap_push(&tb->undo, &tb->nundo, &tb->cundo, tb);
    snaps_clear(&tb->redo, &tb->nredo, &tb->credo);
}

void tb_init(TextBuffer *tb)
{
    memset(tb, 0, sizeof(*tb));
}

void tb_free(TextBuffer *tb)
{
    snaps_clear(&tb->undo, &tb->nundo, &tb->cundo);
    snaps_clear(&tb->redo, &tb->nredo, &tb->credo);
    free(tb->data);
    memset(tb, 0, sizeof(*tb));
}

void tb_set(TextBuffer *tb, const char *data, size_t len)
{
    if (!data) {
        data = "";
        len = 0;
    }
    snaps_clear(&tb->undo, &tb->nundo, &tb->cundo);
    snaps_clear(&tb->redo, &tb->nredo, &tb->credo);
    tb->group_depth = 0;
    tb->group_pushed = 0;
    tb_reserve(tb, len + 1);
    if (len)
        memcpy(tb->data, data, len);
    tb->len = len;
    tb->data[len] = '\0';
    tb->cursor = 0;
    tb->anchor = 0;
    tb->goal_set = 0;
}

void tb_undo_group_begin(TextBuffer *tb)
{
    if (tb->group_depth == 0)
        tb->group_pushed = 0;
    tb->group_depth++;
}

void tb_undo_group_end(TextBuffer *tb)
{
    if (tb->group_depth > 0)
        tb->group_depth--;
    if (tb->group_depth == 0)
        tb->group_pushed = 0;
}

int tb_undo(TextBuffer *tb)
{
    if (tb->nundo == 0)
        return 0;
    snap_push(&tb->redo, &tb->nredo, &tb->credo, tb);
    TbSnap *s = &tb->undo[tb->nundo - 1];
    snap_restore(tb, s);
    snap_free(s);
    tb->nundo--;
    return 1;
}

int tb_redo(TextBuffer *tb)
{
    if (tb->nredo == 0)
        return 0;
    snap_push(&tb->undo, &tb->nundo, &tb->cundo, tb);
    TbSnap *s = &tb->redo[tb->nredo - 1];
    snap_restore(tb, s);
    snap_free(s);
    tb->nredo--;
    return 1;
}

int tb_has_selection(const TextBuffer *tb)
{
    return tb->anchor != tb->cursor;
}

void tb_selection_range(const TextBuffer *tb, size_t *start, size_t *end)
{
    if (tb->anchor < tb->cursor) {
        *start = tb->anchor;
        *end = tb->cursor;
    } else {
        *start = tb->cursor;
        *end = tb->anchor;
    }
}

void tb_select_all(TextBuffer *tb)
{
    tb->anchor = 0;
    tb->cursor = tb->len;
    tb->goal_set = 0;
}

void tb_clear_selection(TextBuffer *tb)
{
    tb->anchor = tb->cursor;
}

size_t tb_prev_char(const char *s, size_t pos)
{
    if (pos == 0)
        return 0;
    pos--;
    while (pos > 0 && ((unsigned char)s[pos] & 0xC0) == 0x80)
        pos--;
    return pos;
}

size_t tb_next_char(const char *s, size_t len, size_t pos)
{
    if (pos >= len)
        return len;
    pos++;
    while (pos < len && ((unsigned char)s[pos] & 0xC0) == 0x80)
        pos++;
    return pos;
}

static void tb_remove_range(TextBuffer *tb, size_t start, size_t end)
{
    if (end <= start)
        return;
    memmove(tb->data + start, tb->data + end, tb->len - end + 1);
    tb->len -= end - start;
    tb->cursor = start;
    tb->anchor = start;
    tb->goal_set = 0;
}

void tb_insert(TextBuffer *tb, const char *text, size_t len)
{
    if (tb_has_selection(tb) || len > 0)
        tb_before_change(tb);
    if (tb_has_selection(tb)) {
        size_t s, e;
        tb_selection_range(tb, &s, &e);
        tb_remove_range(tb, s, e);
    }
    if (len == 0) {
        tb->anchor = tb->cursor;
        return;
    }
    tb_reserve(tb, tb->len + len + 1);
    memmove(tb->data + tb->cursor + len, tb->data + tb->cursor,
            tb->len - tb->cursor + 1);
    memcpy(tb->data + tb->cursor, text, len);
    tb->len += len;
    tb->cursor += len;
    tb->anchor = tb->cursor;
    tb->goal_set = 0;
}

void tb_backspace(TextBuffer *tb)
{
    if (tb_has_selection(tb)) {
        tb_before_change(tb);
        size_t s, e;
        tb_selection_range(tb, &s, &e);
        tb_remove_range(tb, s, e);
        return;
    }
    if (tb->cursor == 0)
        return;
    tb_before_change(tb);
    size_t prev = tb_prev_char(tb->data, tb->cursor);
    tb_remove_range(tb, prev, tb->cursor);
}

void tb_delete(TextBuffer *tb)
{
    if (tb_has_selection(tb)) {
        tb_before_change(tb);
        size_t s, e;
        tb_selection_range(tb, &s, &e);
        tb_remove_range(tb, s, e);
        return;
    }
    if (tb->cursor >= tb->len)
        return;
    tb_before_change(tb);
    size_t next = tb_next_char(tb->data, tb->len, tb->cursor);
    tb_remove_range(tb, tb->cursor, next);
}

char *tb_get_selection(const TextBuffer *tb, size_t *out_len)
{
    size_t s, e;
    tb_selection_range(tb, &s, &e);
    size_t n = e - s;
    char *out = malloc(n + 1);
    if (!out)
        abort();
    if (n)
        memcpy(out, tb->data + s, n);
    out[n] = '\0';
    if (out_len)
        *out_len = n;
    return out;
}

static void tb_move_to(TextBuffer *tb, size_t pos, int shift)
{
    tb->cursor = pos;
    if (!shift)
        tb->anchor = pos;
    tb->goal_set = 0;
}

void tb_move_left(TextBuffer *tb, int shift)
{
    if (!shift && tb_has_selection(tb)) {
        size_t s, e;
        tb_selection_range(tb, &s, &e);
        tb_move_to(tb, s, 0);
        return;
    }
    tb_move_to(tb, tb_prev_char(tb->data, tb->cursor), shift);
}

void tb_move_right(TextBuffer *tb, int shift)
{
    if (!shift && tb_has_selection(tb)) {
        size_t s, e;
        tb_selection_range(tb, &s, &e);
        tb_move_to(tb, e, 0);
        return;
    }
    tb_move_to(tb, tb_next_char(tb->data, tb->len, tb->cursor), shift);
}

void tb_move_home(TextBuffer *tb, int shift)
{
    size_t pos = tb_line_start(tb, tb->cursor);
    tb_move_to(tb, pos, shift);
}

void tb_move_end(TextBuffer *tb, int shift)
{
    size_t pos = tb_line_end(tb, tb->cursor);
    tb_move_to(tb, pos, shift);
}

size_t tb_line_start(const TextBuffer *tb, size_t pos)
{
    if (pos > tb->len)
        pos = tb->len;
    while (pos > 0 && tb->data[pos - 1] != '\n')
        pos--;
    return pos;
}

size_t tb_line_end(const TextBuffer *tb, size_t pos)
{
    if (pos > tb->len)
        pos = tb->len;
    while (pos < tb->len && tb->data[pos] != '\n')
        pos++;
    return pos;
}

size_t tb_line_of_offset(const TextBuffer *tb, size_t pos)
{
    if (pos > tb->len)
        pos = tb->len;
    size_t line = 0;
    for (size_t i = 0; i < pos; i++) {
        if (tb->data[i] == '\n')
            line++;
    }
    return line;
}

size_t tb_line_start_at(const TextBuffer *tb, size_t line)
{
    size_t pos = 0;
    while (line > 0 && pos < tb->len) {
        if (tb->data[pos] == '\n') {
            line--;
            if (line == 0)
                return pos + 1;
        }
        pos++;
    }
    return line == 0 ? 0 : tb->len;
}

size_t tb_line_count(const TextBuffer *tb)
{
    size_t n = 1;
    for (size_t i = 0; i < tb->len; i++) {
        if (tb->data[i] == '\n')
            n++;
    }
    return n;
}

static size_t line_col_cp(const TextBuffer *tb, size_t pos)
{
    size_t start = tb_line_start(tb, pos);
    size_t col = 0;
    for (size_t i = start; i < pos; i++) {
        if (((unsigned char)tb->data[i] & 0xC0) != 0x80)
            col++;
    }
    return col;
}

static void tb_move_vertical(TextBuffer *tb, int dir, int shift)
{
    size_t line = tb_line_of_offset(tb, tb->cursor);
    size_t col;
    if (tb->goal_set) {
        col = tb->goal_col;
    } else {
        col = line_col_cp(tb, tb->cursor);
        tb->goal_col = col;
        tb->goal_set = 1;
    }

    size_t target_line;
    if (dir < 0) {
        if (line == 0) {
            tb_move_to(tb, 0, shift);
            tb->goal_set = 1;
            tb->goal_col = col;
            return;
        }
        target_line = line - 1;
    } else {
        size_t last = tb_line_count(tb) - 1;
        if (line >= last) {
            tb_move_to(tb, tb->len, shift);
            tb->goal_set = 1;
            tb->goal_col = col;
            return;
        }
        target_line = line + 1;
    }

    size_t pos = tb_line_start_at(tb, target_line);
    size_t end = tb_line_end(tb, pos);
    size_t cp = 0;
    while (pos < end && cp < col) {
        pos = tb_next_char(tb->data, tb->len, pos);
        cp++;
    }
    if (pos > end)
        pos = end;
    tb->cursor = pos;
    if (!shift)
        tb->anchor = pos;
    tb->goal_set = 1;
    tb->goal_col = col;
}

void tb_move_up(TextBuffer *tb, int shift)
{
    tb_move_vertical(tb, -1, shift);
}

void tb_move_down(TextBuffer *tb, int shift)
{
    tb_move_vertical(tb, 1, shift);
}

void tb_move_page(TextBuffer *tb, int dir, int shift, int lines)
{
    if (lines < 1)
        lines = 1;
    for (int i = 0; i < lines; i++)
        tb_move_vertical(tb, dir, shift);
}
