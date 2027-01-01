# AGENTS.md

> **Vibecoded slop warning:** this repository is AI-generated/vibecoded with
> minimal human review. Expect sloppy code and verify assumptions instead of
> blindly trusting it.

`ulisten` is a minimal C M3U music player: raw Wayland + software rendering
(wl_shm + Cairo/Pango), libmpv audio, MPRIS over libdbus, base16 YAML themes,
and a vim-modal playlist text editor. See `README.md` for user-facing controls.

## Build / test

NixOS has no global `pkg-config` or dev headers. The flake-parts flake
(`flake.nix`, locked in `flake.lock`) is the primary interface:

- `nix build` builds `./result/bin/ulisten`; `nix run . -- [args]` runs it.
- `nix develop` gives a shell with `make`, `pkg-config`, and all deps.
- `nix flake check` builds the package and runs the unit tests.
- Flake source filtering excludes `build/`/`result`; keep the derivation's
  RPATH `LDFLAGS` and the `make install` target working when editing packaging.
- Legacy fallback: `nix-shell --run 'make -j4'` / `make test` (uses
  `shell.nix`); `make clean && make -j4` after struct/header changes.
- `make test` runs assertion tests for `m3u`, `textbuf`, and `theme` (no test
  framework).
- The Makefile generates xdg-shell and xdg-toplevel-icon protocol code into
  `build/gen` via `wayland-scanner` and `wayland-protocols`; never hand-edit
  generated files. It uses `-MMD -MP` dependency files — keep them working
  (without them, changing a header can leave stale objects and cause stack
  corruption).
- `packaging/ulisten.desktop` is installed to `share/applications`; the app
  icon is `assets/ulisten.png` (320x320 PNG, installed to hicolor
  `256x256/apps/ulisten.png`) and referenced as `Icon=ulisten`. Wayland sets
  both the icon name and a pixel buffer via `xdg-toplevel-icon-v1`.

Headless runtime checks need a Wayland compositor and session bus. Set
`ULISTEN_AO=null` to avoid audio output. MPRIS bus name is
`org.mpris.MediaPlayer2.ulisten` (`playerctl -p ulisten`, `busctl --user`).

## Architecture

- `src/app.c`: owns playlist + text buffer (text is the source of truth),
  current playback index, save/modified state, MPRIS callbacks, and the poll
  loop (Wayland fd, mpv wakeup pipe, dbus fd, async clipboard paste fd). Text
  edits reparse and debounce-sync the mpv playlist (150ms; flushed before
  playback actions); playback continues as long as the current URL exists.
  Current-track updates from automatic mpv transitions arrive via
  `player`'s `on_track` callback.
- `src/ui.c`: flat UI rendering with Cairo/Pango, vim modal editor
  (NORMAL/INSERT/VISUAL/COMMAND, starts in NORMAL; ex commands; insert-mode
  undo grouping via `textbuf`), all key/pointer handling. Layout: playlist
  editor on top, resizable bottom pane (drag the divider) with synced lyrics
  on the left and scaled half-transparent cover art on the right; lyrics font
  and cover scale with pane height. Synced lyrics auto-scroll; plain lyrics
  scroll with the wheel over the bottom pane. Config/env flags in `app.c`
  (`lyrics`/`cover`, `ULISTEN_LYRICS`/`ULISTEN_COVER`) can disable either, and
  hide the pane entirely when both are off. UI constraint: no rounded corners,
  gradients, shadows, or decorative spacing — flat rectangles and text only.
- `src/wayland.c`: raw Wayland client (xdg-shell, xdg-toplevel-icon-v1 icon
  name `ulisten`, reuse/release-synced wl_shm buffers, xkbcommon input + key
  repeat, wl_data_device selection/DnD). Keep
  clipboard/DnD accepting `text/uri-list`, `text/plain*`, and
  `audio/x-mpegurl` / `application/vnd.apple.mpegurl` (`wl-copy` infers
  `audio/x-mpegurl` for `#EXTM3U` content). Paste reads its pipe fd
  asynchronously from the main loop (also avoids self-paste deadlock with our
  own `wl_data_source`).
- `src/m3u.c`: parser for `#EXTINF` (duration, quoted attrs, title;
  `Artist - Title` split), `#EXTVLCOPT` UA/referrer, flat `#EXTHTTP` JSON, and
  `URL|Header=value&...` suffixes. Entries keep 0-based source line numbers
  for current-line highlighting. Metadata is M3U-first; duration falls back to
  mpv only when `#EXTINF` duration is unknown.
- `src/lyrics.c`: async lyrics fetch (detached worker + result queue, request
  ids to discard stale tracks) and parsers for LRC, OpenSubsonic
  `getLyricsBySongId` JSON, and LRCLIB search JSON. OpenSubsonic is tried first
  for `/rest/stream` URLs; LRCLIB uses M3U artist/title/duration and supports
  `ULISTEN_LRCLIB_URL` override for tests. Prefers synced lyrics, plain
  fallback. UI stores `lyrics_scroll`/`lyrics_scroll_max` for plain lyrics
  scrolling and resets it via `ui_reset_lyrics_scroll` on track/lyrics change.
  Covered by `tests/test_lyrics.c`.
- Cover art: player enables mpv `audio-display=embedded-first` (`vo=null`, no
  `vid=no`); `player_fetch_cover()` runs `screenshot-raw` and converts the
  frame to BGRX. `app_cover_tick()` retries briefly after track start, writes
  a PNG to `$XDG_RUNTIME_DIR` for MPRIS `mpris:artUrl`, and UI draws it flat
  at alpha 0.5 in the right side of the bottom lyrics/cover pane. Embedded
  covers keep `gapless-audio=yes` gapless.
- `src/player.c`: libmpv owns the full playlist (`loadfile` entries with
  per-file node-map options for `user-agent`/`referrer`/`http-header-fields`;
  `playlist-play-index` for explicit selection). `gapless-audio=yes` and
  `prefetch-playlist=yes` make local files and HTTP streams transition
  gaplessly; mpv advances tracks itself, and the app mirrors the playlist
  across edits by keeping the current mpv entry untouched and rebuilding the
  rest around it. Do not reintroduce manual EOF reloading. `ULISTEN_AO`
  overrides mpv `ao` (e.g. `null` for headless/no sound).
- `src/scrobble.c`: OpenSubsonic `playbackReport` support. Detects
  `/rest/stream` URLs, builds `/rest/reportPlayback` preserving auth/query
  params and reusing `id` as `mediaId` (dropping stream-only params like
  `format`/`maxBitRate`). `src/app.c` drives the state loop: `starting` on track
  start, `playing`/`paused` on state changes and seek, periodic `playing` every
  5s (paused heartbeat 30s), and `stopped` on stop/track change/end, with
  `ignoreScrobble=false` so the server handles scrobbles. Requests go through
  one ordered queue drained by a detached libcurl worker thread (so state
  ordering is preserved). This is OpenSubsonic `playbackReport`, not the legacy
  `/rest/scrobble` live-update path. Never log URLs/tokens. URL construction is
  covered by `tests/test_scrobble.c`.
- `src/mpris.c`: libdbus MPRIS root + Player interfaces, Properties
  Get/GetAll/Set, Introspect, PropertiesChanged/Seeked; state comes from the
  app callback. Missing session bus or taken bus name disables MPRIS without
  failing startup.
- `src/textbuf.c`: UTF-8 text buffer, selection, line helpers, snapshot
  undo/redo with change grouping. `src/theme.c`: base16 YAML via libyaml,
  requires all `base00`..`base0F`. Theme lookup order: `--theme`,
  `ULISTEN_THEME`, `$XDG_CONFIG_HOME/ulisten/theme.yaml`,
  `~/.config/ulisten/theme.yaml`, built-in Gruvbox Material Dark, Medium
  (`themes/gruvbox-material-dark-medium.yaml`; accepts tinted-theming `name`
  key and `#rrggbb` values). Roles: base00 bg,
  base01 top bar/playing line, base02 selection/dividers, base03 comments/
  mode, base05 text, base08 errors, base0B playing bar, base0D buttons/cursor.
- `libcurl`, `json-c` and `libjpeg` are required for OpenSubsonic reporting,
  lyrics fetching and OpenSubsonic cover art decoding (see
  `shell.nix`/`flake.nix`).

## Repository constraints

- Hard requirements: raw Wayland (no UI toolkit), software rendering with
  Cairo/Pango, libmpv backend, M3U as the source of all track/stream metadata
  (including streams), drag-drop and text paste of M3Us, in-app M3U text
  editing with vim mode incl. `:` commands, MPRIS, base16 YAML themes, minimal
  flat UI.
- Starts in vim NORMAL mode, so plain letters are commands until `i`/`a`/etc.
  `Ctrl+V` paste stays global across modes so pasting M3Us is one step.
  `Space` toggles play/pause, `s` stops playback and `<` / `>` go
  previous/next track in NORMAL; `r` toggles repeat-playlist and `Y` toggles
  single-track repeat (shown as colored `REPEAT`/`SINGLE` flags in the
  top-right header; `:repeat`/`:single [on|off|toggle]` too).
  Playback repeat uses mpv `loop-playlist=inf` / `loop-file=inf` for gapless
  looping; single-loop reportPlayback restarts are detected by a time-pos
  wrap in `app_report_tick`. MPRIS `LoopStatus` is synced.
  ncmpcpp-style `f` / `b` seek ±1s (count prefix `5f` = +5s); word motions use
  `w`/`B`/`e` (`W`/`E` aliases) because `b` is seek. `Ctrl+Enter` plays the
  entry at the cursor; `:` also has playback commands (`:play`, `:pause`,
  `:toggle`, `:stop`, `:next`, `:prev`, `:playline`, `:seek +SEC`,
  `:volume [N]`).
- Top-bar messages are timed (errors 6s, success 2s) and are not cleared by
  ordinary keypresses; entering `:`/running a command replaces them.
- `:w` without a path writes `playlist.m3u` in the cwd; `:q` refuses if
  modified unless `!`. CLI with a nonexistent path starts an empty new playlist
  with that save path.
- Unit tests do not cover `wayland.c`, `ui.c`, `mpris.c`, or `app.c`; when
  touching them, verify with a headless sway + `dbus-run-session` run.
