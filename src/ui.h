#ifndef ULISTEN_UI_H
#define ULISTEN_UI_H

#include <stddef.h>
#include <stdint.h>

#define UI_FONT_SIZE_DEFAULT 11
#define UI_FONT_SIZE_MIN 6
#define UI_FONT_SIZE_MAX 40

typedef struct App App;
typedef struct Ui Ui;

Ui *ui_new(App *app);
void ui_set_font_size(App *app, int pt);
void ui_free(Ui *ui);
void ui_draw(App *app);
void ui_handle_key(App *app, uint32_t keysym, const char *text, uint32_t mods, int pressed);
void ui_handle_pointer_motion(App *app, double x, double y);
void ui_handle_pointer_button(App *app, uint32_t button, int pressed, double x, double y);
void ui_handle_pointer_axis(App *app, double dx, double dy);
void ui_handle_pointer_leave(App *app);
void ui_handle_selection_changed(App *app);
int ui_handle_paste_data(App *app, const char *mime, const char *data, size_t len);
void ui_ensure_cursor(App *app);
void ui_reset_view(App *app);
void ui_reset_lyrics_scroll(App *app);
void ui_tick(App *app);

#endif
