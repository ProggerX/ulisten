#ifndef ULISTEN_TEXTBUF_H
#define ULISTEN_TEXTBUF_H

#include <stddef.h>

typedef struct {
    char *data;
    size_t len;
    size_t cursor; /* byte offset */
    size_t anchor; /* selection anchor; == cursor when no selection */
} TbSnap;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
    size_t cursor; /* byte offset */
    size_t anchor; /* selection anchor; == cursor when no selection */
    size_t goal_col; /* codepoint column for vertical movement */
    int goal_set;
    TbSnap *undo;
    size_t nundo, cundo;
    TbSnap *redo;
    size_t nredo, credo;
    int group_depth;
    int group_pushed;
} TextBuffer;

void tb_init(TextBuffer *tb);
void tb_free(TextBuffer *tb);
void tb_set(TextBuffer *tb, const char *data, size_t len);

int tb_has_selection(const TextBuffer *tb);
void tb_selection_range(const TextBuffer *tb, size_t *start, size_t *end);
void tb_select_all(TextBuffer *tb);
void tb_clear_selection(TextBuffer *tb);

void tb_insert(TextBuffer *tb, const char *text, size_t len);
void tb_backspace(TextBuffer *tb);
void tb_delete(TextBuffer *tb);
char *tb_get_selection(const TextBuffer *tb, size_t *out_len);

size_t tb_prev_char(const char *s, size_t pos);
size_t tb_next_char(const char *s, size_t len, size_t pos);

void tb_move_left(TextBuffer *tb, int shift);
void tb_move_right(TextBuffer *tb, int shift);
void tb_move_up(TextBuffer *tb, int shift);
void tb_move_down(TextBuffer *tb, int shift);
void tb_move_home(TextBuffer *tb, int shift);
void tb_move_end(TextBuffer *tb, int shift);
void tb_move_page(TextBuffer *tb, int dir, int shift, int lines);

size_t tb_line_start(const TextBuffer *tb, size_t pos);
size_t tb_line_end(const TextBuffer *tb, size_t pos); /* offset of '\n' or len */
size_t tb_line_of_offset(const TextBuffer *tb, size_t pos);
size_t tb_line_start_at(const TextBuffer *tb, size_t line);
size_t tb_line_count(const TextBuffer *tb);

void tb_undo_group_begin(TextBuffer *tb);
void tb_undo_group_end(TextBuffer *tb);
int tb_undo(TextBuffer *tb);
int tb_redo(TextBuffer *tb);

#endif
