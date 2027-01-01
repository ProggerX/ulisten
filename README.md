# ulisten

<img src="assets/ulisten.png" alt="ulisten icon" width="160" />

> [!WARNING]
> **Vibecoded slop.** This project was generated almost entirely by an AI coding
> agent with minimal human review. Expect sloppy code, missing edge cases, bugs,
> security issues, and questionable design decisions. Read, audit, and test
> everything before trusting it.

> [!NOTE]
> The project owner really loves the end result — while knowing absolutely
> nothing about the codebase.

Minimal music player for M3U playlists: C, raw Wayland with software rendering
(wl_shm + Cairo/Pango), libmpv audio, MPRIS control, base16 YAML themes, and a
vim-style playlist text editor.

Source: <https://git.ghc.su/proggerx/ulisten> — site:
<https://proggerx.page.ghc.su/ulisten/>

## Screenshots

![ulisten playing a playlist with synced lyrics, cover art and the visualizer](assets/screenshots/main.png)

| Light theme (Arroz con Dulce) | Right-click settings menu |
| --- | --- |
| ![ulisten with the light Arroz con Dulce theme](assets/screenshots/light.png) | ![ulisten right-click settings menu](assets/screenshots/menu.png) |

## Features

- Minimal, flat Wayland UI with software rendering — no toolkit in sight.
- Vim-style playlist editing with VISUAL/VLINE, shared system clipboard, ex
  commands and mouse selection.
- M3U stays the source of truth: drop or paste playlists, edit metadata and
  stream headers, and use `~` paths.
- Gapless libmpv playback with MPRIS controls and OpenSubsonic playback
  reporting.
- Synced/plain lyrics (local `.lrc` sidecars, OpenSubsonic, LRCLIB) and cover
  art (embedded or OpenSubsonic `getCoverArt`) in a resizable bottom pane.
- Optional cava bar visualizer.
- Streamer mode to hide sensitive URL arguments (tokens, query strings) from
  view.
- Base16 YAML themes (including light themes like Arroz con Dulce), a
  built-in theme switcher, and hot-reloading config files, plus a right-click
  menu for playback and settings.
- Fast startup — opens right away.

## Build

With Nix flakes (flake-parts):

```sh
nix build              # -> ./result/bin/ulisten
nix run . -- --help
nix develop            # dev shell with make, pkg-config and all deps
nix flake check        # builds the package and runs the unit tests
```

A legacy `shell.nix` is also available:

```sh
nix-shell --run 'make -j4'
nix-shell --run 'make test'
```

Elsewhere install the pkg-config deps: `wayland-client`, `xkbcommon`,
`cairo`, `pangocairo`, `mpv`, `yaml-0.1`, `dbus-1`, `libcurl`, `json-c`,
`libjpeg`, plus `wayland-scanner` and `wayland-protocols`, then run `make`.
`make install PREFIX=~/.local` installs the binary, example themes, the
`ulisten.desktop` entry (`packaging/ulisten.desktop`), and the app icon
`assets/ulisten.png` (into hicolor `256x256/apps`).

The desktop entry sets `Icon=ulisten` and `StartupWMClass=ulisten`; on Wayland
the client advertises the `ulisten` icon via `xdg-toplevel-icon-v1` (icon name
and pixel buffer) when the compositor supports it.

### Self-contained builds

The flake also builds portable, fully self-contained packages that bundle the
glibc loader, shared libraries, fonts, CA certificates and audio backend
plugins. The tarball launcher and AppImage `AppRun` are static musl binaries,
and the AppImage runtime is static-pie, so they do not depend on the host
glibc or shell:

```sh
nix build .#appimage   # -> result/ulisten-0.1.0-x86_64.AppImage
nix build .#tarball    # -> result/ulisten-0.1.0-x86_64.tar.gz
nix build .#portable   # AppDir tree
```

The tarball extracts to a standard prefix layout (`bin/`, `lib/`, `share/`,
`etc/`) and runs via `bin/ulisten`; the AppImage runs directly on systems with
FUSE or via `--appimage-extract-and-run`. Both still need a Wayland compositor
and an audio server/device at runtime. Pushing a `v*` tag (or manually running
the GitHub Actions workflow) builds x86_64 and aarch64 artifacts and attaches
them to a GitHub Release.

## Usage

```sh
./build/ulisten [--theme FILE] [PLAYLIST.m3u]
```

M3U is the source of truth: all track/stream metadata (title, artist, duration,
stream headers) comes from the playlist text. Drag and drop `.m3u` files (or
M3U text) onto the window, or paste M3U text with `Ctrl+V`. Stream entries
support `#EXTINF` (including quoted attributes), `#EXTVLCOPT` user-agent /
referrer, `#EXTHTTP` JSON headers, and `URL|Header=value&...` suffixes.

Playback is gapless: mpv owns the full playlist with `gapless-audio=yes` and
`prefetch-playlist=yes`, so both local files and HTTP audio streams (e.g.
Subsonic/Navidrome `format=raw` URLs) prefetch the next entry while the current
one is playing and transition without an app-level gap. Manual track changes
(`<`/`>`, `:next`, etc.) still depend on stream response time.

### Lyrics and cover pane

The window is split into a playlist pane on top and a resizable lyrics/cover
pane at the bottom (drag the horizontal divider to resize it). Synced lyrics
are shown on the left, with the current line highlighted and auto-scrolling;
plain lyrics can be scrolled with the mouse wheel over the bottom pane.
Embedded cover art is scaled to the pane on the right and rendered
half-transparent. Lyrics and cover scale with the pane size.

For local audio files, a sidecar `.lrc` file with the same basename (e.g.
`song.flac` + `song.lrc`) is read first. Otherwise lyrics are fetched
asynchronously from OpenSubsonic (`getLyricsBySongId`, when the track URL is a
`/rest/stream` URL) and then from LRCLIB's search API using the M3U
artist/title/duration; LRC timestamps and OpenSubsonic structured lyrics are
both supported. Plain lyrics are shown as a fallback. For local testing,
`ULISTEN_LRCLIB_URL` can override the LRCLIB base URL.

### Disabling lyrics/cover

Create `$XDG_CONFIG_HOME/ulisten/config` (or `~/.config/ulisten/config`):

```ini
lyrics = off
cover = off
visualizer = off
visualizer_fps = 60
streamer_mode = on
font_size = 14
theme = base16-arroz-con-dulce
```

Environment variables `ULISTEN_LYRICS=0`, `ULISTEN_COVER=0`,
`ULISTEN_VISUALIZER=0`, `ULISTEN_VISUALIZER_FPS=60`,
`ULISTEN_STREAMER_MODE=1` and `ULISTEN_FONT_SIZE=14` override the config file.
`font_size` sets the playlist/UI font size in points (default `11`, clamped to
`6..40`); lyrics sizing remains adaptive to the bottom pane height. Changes
hot-reload live. If both lyrics and cover are disabled, the bottom pane is hidden entirely
and the playlist uses the full window. Streamer mode (`streamer_mode = on`)
protects sensitive URL arguments (tokens, credentials, query strings) from
shoulder-surfing and screenshots: non-comment URLs are displayed up to `?`
followed by a dim `...`, while the underlying M3U text (and saved file) keeps
the full arguments. The same settings can be toggled live from the right-click
menu (`settings` -> checkboxes for `lyrics`, `cover`, `visualizer` and
`streamer mode`); toggling updates the config file in place. External edits to
the config file are also picked up automatically while running.

Embedded cover art from local files or HTTP streams is decoded by mpv
(`audio-display=embedded-first`), drawn in the pane, and also exported as a PNG
in `$XDG_RUNTIME_DIR` for MPRIS clients as `mpris:artUrl`. For OpenSubsonic
`/rest/stream` URLs without embedded art, ulisten also fetches `getCoverArt`
from the same server using the stream URL's auth parameters and `id`
(PNG/JPEG decoded asynchronously).

### Visualizer

If `cava` is available on `PATH` (or via `ULISTEN_CAVA`), a small
half-transparent bar visualizer is drawn at the bottom of the playlist pane
while playing. It is optional: without `cava` ulisten still builds and runs
normally, and the visualizer simply stays hidden. Set `visualizer = off` or
`ULISTEN_VISUALIZER=0` to disable launching it. `visualizer_fps` sets cava's
refresh rate (default `30`, clamped to `5..120`; changes restart cava live).

### OpenSubsonic playback reporting

When a played URL path contains `/rest/stream`, ulisten reports playback state
to the OpenSubsonic `playbackReport` extension at `/rest/reportPlayback` on the
same host/base path, preserving the auth/query parameters (`u`, `t`, `s`, `v`,
`c`, `f`, …), reusing the stream `id` as `mediaId`, and dropping stream-only
parameters (`format`, `maxBitRate`, `timeOffset`, …).

It sends `state=starting` on track start, then `state=playing` with the current
`positionMs`, `state=paused`/`playing` on pause/resume, `state=stopped` on
stop/track end, seeks as immediate updates, and periodic `state=playing`
updates every 5 seconds while playing (plus a paused heartbeat every 30s).
Reports use `mediaType=song`, `playbackRate=1.0`, `ignoreScrobble=false` so the
server handles now-playing and scrobble/playcount side effects from the correct
timeline (the legacy `/rest/scrobble` endpoint is intentionally not used for
live updates). Requests are queued in order and sent asynchronously with
libcurl. A server supporting the OpenSubsonic `playbackReport` extension is
required for this reporting.

### Editor modes

Ultra-flat UI, no rounded corners, gradients, or decorative spacing. The
editor uses vim modal editing and starts in NORMAL mode:

- **NORMAL**: `h j k l`, `w B e` (`W`/`E` aliases), `0 ^ $`, `gg G`, counts
  (`3j`), `i a I A o O`, `v V`, `y yy`, `d dd dw D`, `p P`, `x X`, `u`,
  `Ctrl+R`, `:` commands. Playback: `Space` play/pause, `<`/`>` prev/next
  track, `f`/`b` seek forward/backward by 1s (counts work: `5f` = +5s,
  `5b` = -5s), `s` stop playback, `r` toggle repeat-playlist, `Y` toggle
  single-track repeat, `Ctrl+Enter` play entry at cursor. Active repeat modes are shown
  as colored `REPEAT` / `SINGLE` flags in the top-right header; MPRIS
  `LoopStatus` (`None`/`Playlist`/`Track`) is kept in sync.
- **INSERT**: type text; `Esc` returns to NORMAL.
- **VISUAL**: move to extend selection; `V` is linewise visual (keeps the
  trailing newline and pastes linewise), `y` yank, `d`/`x` delete, `c` change,
  `p` replace, `Esc`/`v` exit.
- **COMMAND** (`:`): `:w`, `:w FILE`, `:q`, `:q!`, `:wq`, `:x`,
  `:e FILE`, `:e! FILE`, `:N` (goto line), `:$`. `:q` refuses when there are
  unsaved changes; `:w` with no filename writes `playlist.m3u`.
  Playback ex commands: `:play`, `:pause`, `:playpause`/`:toggle`, `:stop`,
  `:next`/`:n`, `:prev`/`:previous`, `:playline` (entry at cursor),
  `:seek +5` / `:seek -5` / `:seek 12.5` (seconds),
  `:volume 50` / `:volume +5` / `:volume -5` / `:volume` (query),
  `:repeat [on|off|toggle]` (repeat playlist),
  `:single [on|off|toggle]` (repeat current track), and
  `:theme NAME` (or `:theme` to list installed themes). Error
  messages stay in the top bar for 6 seconds; success messages for 2 seconds.

Global shortcuts: `f`/`b` seek ±1s in NORMAL (ncmpcpp binds; `5f`/`5b` =
±5s), `Ctrl+V` paste (works in every mode), `Ctrl+C`/`Ctrl+X` copy/cut
selection, `Ctrl+A` select all, `Ctrl+Enter` play entry at cursor, `Ctrl+P`
play/pause, `Ctrl+S` save, `Ctrl+Q` quit, `Alt+Left/Right` seek ±5s,
`Alt+Up/Down` volume. The vim register is `unnamedplus`-style: `y`/`d`/`x`/
`Ctrl+C`/`Ctrl+X` all update the Wayland clipboard, and `p`/`P` paste the
current clipboard (including text copied from other apps) with vim placement. Mouse: click `prev`/`play`/`next`, click/drag in text,
wheel scroll, right-click opens a flat context menu with `seek -5s`/`seek +5s`,
`repeat`/`single` checkboxes, and `settings` (checkboxes for
`lyrics`/`cover`/`visualizer`/`streamer mode` that edit the config file, plus
`theme >` with an installed-theme switcher). `Esc`, a right-click, or a click
outside closes the menu.

### Themes

Base16 YAML schemes (`palette` with `base00`..`base0F`, optional `scheme` or
`name`, and `author`). The built-in default is **Gruvbox Material Dark, Medium**
(from tinted-theming, also in `themes/gruvbox-material-dark-medium.yaml`).
Bundled examples include the light **Arroz con Dulce** theme
(`base16-arroz-con-dulce.yaml`), `base16-default-dark`, and
`base16-default-light`.

![ulisten theme switcher](assets/screenshots/themes.png)

Installed themes are discovered in `~/.config/ulisten/themes/` and the bundled
`share/ulisten/themes/` / repo `themes/` directories. Switch with the right-click
menu (`settings` -> `theme`) or `:theme NAME` (`:theme` lists installed names).
Selecting a theme installs a copy into `~/.config/ulisten/themes/`, applies it
live, and writes `theme = NAME` to the config file. You can also load a file
directly with `--theme FILE`, `ULISTEN_THEME=FILE`, or place it at
`~/.config/ulisten/theme.yaml`. The active theme file is watched and reloaded
automatically when edited; if it is missing or malformed, ulisten falls back to
the built-in default theme until the file is valid again.

Roles: base00 background, base01 top bar/playing line, base02 selection and
dividers, base03 comments/dim text/mode label, base05 editor/status text,
base08 errors, base0B playing indicator, base0D buttons and cursor.

### MPRIS

Controls are exposed on the session bus as `org.mpris.MediaPlayer2.ulisten`
(`org.mpris.MediaPlayer2` and `.Player`), e.g.
`playerctl -p ulisten play`, `playerctl -p ulisten metadata`,
`playerctl -p ulisten next`.

Environment: `ULISTEN_AO` overrides the mpv audio output (e.g. `null` for
headless/no sound), `ULISTEN_THEME` sets the theme file.
