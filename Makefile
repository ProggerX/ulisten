CC ?= cc
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner

PKGS = wayland-client xkbcommon cairo pangocairo mpv yaml-0.1 dbus-1 libcurl json-c libjpeg

CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic -D_GNU_SOURCE -pthread -MMD -MP -Isrc -Ibuild/gen
CFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS))
LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm -pthread

BUILD := build
OBJ := $(BUILD)/obj
GEN := $(BUILD)/gen

WAYLAND_PROTOCOLS_DIR := $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
XDG_SHELL_XML := $(WAYLAND_PROTOCOLS_DIR)/stable/xdg-shell/xdg-shell.xml
XDG_SHELL_H := $(GEN)/xdg-shell-client-protocol.h
XDG_SHELL_C := $(GEN)/xdg-shell-protocol.c
TOPLEVEL_ICON_XML := $(WAYLAND_PROTOCOLS_DIR)/staging/xdg-toplevel-icon/xdg-toplevel-icon-v1.xml
TOPLEVEL_ICON_H := $(GEN)/xdg-toplevel-icon-v1-client-protocol.h
TOPLEVEL_ICON_C := $(GEN)/xdg-toplevel-icon-v1-protocol.c

APP_SRCS := src/main.c src/app.c src/m3u.c src/theme.c src/textbuf.c \
            src/player.c src/mpris.c src/scrobble.c src/lyrics.c src/visualizer.c \
            src/cover.c src/wayland.c src/ui.c
APP_OBJS := $(patsubst src/%.c,$(OBJ)/%.o,$(APP_SRCS))
OBJS := $(APP_OBJS) $(OBJ)/xdg-shell-protocol.o $(OBJ)/xdg-toplevel-icon-v1-protocol.o

BIN := $(BUILD)/ulisten
ICON ?= assets/ulisten.png

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
DATADIR ?= $(PREFIX)/share

.PHONY: all test install clean

all: $(BIN)

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(BINDIR)/ulisten
	install -d $(DESTDIR)$(DATADIR)/ulisten/themes
	install -m644 themes/*.yaml $(DESTDIR)$(DATADIR)/ulisten/themes/
	install -Dm644 packaging/ulisten.desktop $(DESTDIR)$(DATADIR)/applications/ulisten.desktop
	@if [ -f "$(ICON)" ]; then \
		install -Dm644 "$(ICON)" "$(DESTDIR)$(DATADIR)/icons/hicolor/256x256/apps/ulisten.png"; \
	fi

$(BIN): $(OBJS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(OBJ)/%.o: src/%.c $(XDG_SHELL_H) $(TOPLEVEL_ICON_H) | $(OBJ)
	$(CC) $(CFLAGS) -c -o $@ $<

$(GEN)/xdg-shell-client-protocol.h: $(XDG_SHELL_XML) | $(GEN)
	$(WAYLAND_SCANNER) client-header $< $@

$(XDG_SHELL_C): $(XDG_SHELL_XML) | $(GEN)
	$(WAYLAND_SCANNER) private-code $< $@

$(TOPLEVEL_ICON_H): $(TOPLEVEL_ICON_XML) | $(GEN)
	$(WAYLAND_SCANNER) client-header $< $@

$(TOPLEVEL_ICON_C): $(TOPLEVEL_ICON_XML) | $(GEN)
	$(WAYLAND_SCANNER) private-code $< $@

$(OBJ)/xdg-shell-protocol.o: $(XDG_SHELL_C)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJ)/xdg-toplevel-icon-v1-protocol.o: $(TOPLEVEL_ICON_C)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJ) $(GEN):
	@mkdir -p $@

-include $(APP_OBJS:.o=.d)

TESTS := $(BUILD)/test_m3u $(BUILD)/test_textbuf $(BUILD)/test_theme \
         $(BUILD)/test_scrobble $(BUILD)/test_lyrics

$(BUILD)/test_m3u: tests/test_m3u.c src/m3u.c src/m3u.h | $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_m3u.c src/m3u.c $(LDLIBS)

$(BUILD)/test_textbuf: tests/test_textbuf.c src/textbuf.c src/textbuf.h | $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_textbuf.c src/textbuf.c $(LDLIBS)

$(BUILD)/test_theme: tests/test_theme.c src/theme.c src/theme.h | $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_theme.c src/theme.c $(LDLIBS)

$(BUILD)/test_scrobble: tests/test_scrobble.c src/scrobble.c src/scrobble.h | $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_scrobble.c src/scrobble.c $(LDLIBS)

$(BUILD)/test_lyrics: tests/test_lyrics.c src/lyrics.c src/lyrics.h src/scrobble.c src/scrobble.h | $(BUILD)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ tests/test_lyrics.c src/lyrics.c src/scrobble.c $(LDLIBS)

test: $(TESTS)
	@for t in $(TESTS); do echo "== $$t"; ./$$t || exit 1; done
	@echo "all tests passed"

$(BUILD):
	@mkdir -p $@

clean:
	rm -rf $(BUILD)
