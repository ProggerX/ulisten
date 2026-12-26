#include "textbuf.h"
#include "test.h"

int main(void)
{
    TextBuffer tb;
    tb_init(&tb);

    tb_set(&tb, "ab\ncd", 5);
    CHECK(tb.len == 5);
    tb_move_right(&tb, 0);
    tb_insert(&tb, "X", 1);
    CHECK_STR(tb.data, "aXb\ncd");
    CHECK(tb.cursor == 2);
    tb_backspace(&tb);
    CHECK_STR(tb.data, "ab\ncd");
    CHECK(tb.cursor == 1);
    tb_delete(&tb);
    CHECK_STR(tb.data, "a\ncd");
    CHECK(tb.cursor == 1);

    /* UTF-8 movement and deletion. */
    tb_set(&tb, "\xC3\xA9" "a", 3); /* "éa" */
    tb_move_right(&tb, 0);
    CHECK(tb.cursor == 2);
    tb_insert(&tb, "x", 1);
    CHECK_STR(tb.data, "\xC3\xA9" "xa");
    tb_backspace(&tb);
    CHECK_STR(tb.data, "\xC3\xA9" "a");
    tb_backspace(&tb);
    CHECK_STR(tb.data, "a");
    CHECK(tb.cursor == 0);

    /* Selection replace and copy. */
    tb_set(&tb, "hello", 3);
    tb_select_all(&tb);
    CHECK(tb_has_selection(&tb));
    char *sel = tb_get_selection(&tb, NULL);
    CHECK_STR(sel, "hel");
    free(sel);
    tb_insert(&tb, "hi", 2);
    CHECK_STR(tb.data, "hi");
    CHECK(tb.cursor == 2);
    CHECK(!tb_has_selection(&tb));

    /* Shift selection. */
    tb_set(&tb, "hello", 5);
    tb_move_right(&tb, 0);
    tb_move_right(&tb, 1);
    tb_move_right(&tb, 1);
    CHECK(tb_has_selection(&tb));
    size_t s, e;
    tb_selection_range(&tb, &s, &e);
    CHECK(s == 1 && e == 3);
    tb_move_left(&tb, 0);
    CHECK(tb.cursor == 1);
    CHECK(!tb_has_selection(&tb));

    /* Vertical movement keeps goal column across short lines. */
    tb_set(&tb, "abc\ndefgh\nij", 12);
    tb_move_right(&tb, 0);
    tb_move_right(&tb, 0);
    CHECK(tb.cursor == 2);
    tb_move_down(&tb, 0);
    CHECK(tb.cursor == 6); /* "abc\n" + "de|fgh" */
    tb_move_down(&tb, 0);
    CHECK(tb.cursor == 12); /* end of "ij" */
    tb_move_up(&tb, 0);
    CHECK(tb.cursor == 6);
    tb_move_up(&tb, 0);
    CHECK(tb.cursor == 2);

    tb_move_home(&tb, 0);
    CHECK(tb.cursor == 0);
    tb_move_end(&tb, 0);
    CHECK(tb.cursor == 3);
    tb_move_down(&tb, 0);
    CHECK(tb.cursor == 7);
    tb_move_end(&tb, 1);
    CHECK(tb.cursor == 9);
    CHECK(tb_has_selection(&tb));

    CHECK(tb_line_count(&tb) == 3);
    CHECK(tb_line_of_offset(&tb, 0) == 0);
    CHECK(tb_line_of_offset(&tb, 4) == 1);
    CHECK(tb_line_of_offset(&tb, 12) == 2);
    CHECK(tb_line_start_at(&tb, 0) == 0);
    CHECK(tb_line_start_at(&tb, 1) == 4);
    CHECK(tb_line_start_at(&tb, 2) == 10);

    tb_set(&tb, "", 0);
    CHECK(tb_line_count(&tb) == 1);
    CHECK(tb_line_start_at(&tb, 0) == 0);
    tb_backspace(&tb);
    tb_delete(&tb);
    CHECK(tb.len == 0);

    /* Undo/redo and grouping. */
    tb_set(&tb, "abc", 3);
    tb_insert(&tb, "X", 1);
    CHECK_STR(tb.data, "Xabc");
    CHECK(tb_undo(&tb) == 1);
    CHECK_STR(tb.data, "abc");
    CHECK(tb.cursor == 0);
    CHECK(tb_redo(&tb) == 1);
    CHECK_STR(tb.data, "Xabc");
    CHECK(tb.cursor == 1);

    tb_undo_group_begin(&tb);
    tb_insert(&tb, "d", 1);
    tb_insert(&tb, "e", 1);
    tb_backspace(&tb);
    tb_undo_group_end(&tb);
    CHECK_STR(tb.data, "Xdabc");
    CHECK(tb_undo(&tb) == 1);
    CHECK_STR(tb.data, "Xabc");
    CHECK(tb_redo(&tb) == 1);
    CHECK_STR(tb.data, "Xdabc");
    CHECK(tb_undo(&tb) == 1);
    CHECK(tb_undo(&tb) == 1);
    CHECK_STR(tb.data, "abc");
    CHECK(tb_undo(&tb) == 0);
    CHECK(tb_redo(&tb) == 1);
    CHECK(tb_redo(&tb) == 1);
    CHECK_STR(tb.data, "Xdabc");
    CHECK(tb_redo(&tb) == 0);

    tb_free(&tb);
    return test_summary("test_textbuf");
}
