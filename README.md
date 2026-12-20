<p align="center"><img src="assets/logo.png" alt="Sirinia logo" width="360"></p>

# Sirinia — a standalone noctalia-ui proof of concept

A minimal Linux desktop music player for MPD, built **only** on Noctalia's
`noctalia-ui` library (`lib/`). No GTK, Qt, QML, Electron, Flutter, or any
other UI toolkit — all rendering, layout, input, and windowing come from
Noctalia. The point of the project is to evaluate whether `noctalia-ui` is
usable as an independent application library (upstream's own consumer
pattern: copy `lib/` verbatim and run `subdir('lib')`, see
`CONTRIBUTING.md` "Standalone UI library consumers").

![Album grid](docs/screenshot-albums.jpg)

![Queue view](docs/screenshot-queue.jpg)

## Features

- Sidebar navigation: Albums, Artists, Tracks, Playlists, Queue, with
  connection status, library stats and a Reconnect button.
- Responsive album grid (`VirtualGridView`, auto columns from a minimum cell
  width) with artwork, title, artist/year, hover and selection states.
  Clicking an album opens its detail page (hero artwork, Play / Add to
  queue, numbered track list with per-track add buttons).
- Artists page (click to filter the album grid), Tracks page (all tracks,
  click to play, `+` to enqueue), Playlists page with playlist detail
  (Play / Add to queue).
- Queue page with the live queue from MPD: click a row to play it,
  up/down buttons to reorder, trash button to remove, Clear to empty it.
- Persistent playback bar: artwork, title, artist, previous / play-pause /
  next, a seek slider with elapsed/total time, queue count and a Queue
  shortcut.
- Real MPD integration through `libmpdclient` on a background worker
  thread: connect (default `localhost:6600`, optional password), library
  scan, status/current song, queue, stored playlists, album artwork,
  playback control, seek, queue add/remove/move/clear, album and playlist
  play.
- If no MPD server answers, the app still launches with a built-in mock
  library and the sidebar shows "Disconnected — mock library". Every
  control works against the mock (same worker semantics).
- Keyboard: `Space` play/pause, `N` next, `P` previous, `Ctrl+K` global
  search, `Esc` back/clear filter (bindings are configurable in
  Settings). The sidebar is an icon-only rail whose width (48–160px)
  can be dragged via its right edge and is remembered. Dragging by the
  header area moves the window.

Environment variables: `MPD_HOST`, `MPD_PORT`, `MPD_PASSWORD`,
`MPD_MUSIC_DIR` (used to find local cover files, see Limitations).
Debug aids: `MPDPLAYER_START_PAGE=Albums|Artists|Tracks|Playlists|Queue`,
`MPDPLAYER_TEST_OPEN_ALBUM=<substring>`, `MPDPLAYER_TEST_ARTIST=<name>`,
plus the library's own `MPDPLAYER_APP_ASSETS_DIR` /
`MPDPLAYER_LIBRARY_ASSETS_DIR` asset overrides.

## Versioning

Three-part scheme `MAJOR.MINOR.PATCH` (current: **0.0.2**):

- `PATCH` increments after **every merge to master** — the version
  landing on master always bumps it by one (`0.0.1` → `0.0.2` → ...).
- `MINOR` bumps for larger feature sets and resets `PATCH` to `0`
  (e.g. `0.1.0`); `MAJOR` bumps for breaking architecture changes
  (first stable release: `1.0.0`).
- Source of truth is `version` in `meson.build` (passed to the binary
  as `SIRINIA_VERSION`, shown in Settings → About and in the startup
  log). Release tags match the version: `v0.0.2`, `v0.0.3`, ...

## Building and running

Dependencies (Arch names): `meson ninja gcc wayland wayland-protocols
libglvnd freetype2 fontconfig cairo pango harfbuzz libxkbcommon glib2
nlohmann-json stb libmpdclient librsvg libwebp libjxl`. The codec pack in
`lib/` additionally uses Wuffs (vendored), librsvg, libwebp and libjxl —
the same runtime stack the Noctalia shell uses for images.

```sh
meson setup build
ninja -C build
./build/sirinia            # needs a Wayland session and (optionally) MPD on :6600

# or install:
meson setup build --prefix ~/.local
ninja -C build install
sirinia
```

Requires a Wayland compositor with `xdg-shell` (fractional scaling and
`wp_viewporter` are used when advertised). Logs go to stderr and to
`~/.cache/sirinia/sirinia.log` (the identity name derives both).

## Architecture

```
src/
  main.cpp              identity, palette, asset roots, codec install, run
  app/application.*     Wayland/GL setup, poll loop, input routing, state
  ui/main_window.cpp    scene construction (sidebar, pages, playback bar),
                        AlbumTile / TrackRow, the two list/grid adapters
  ui/adapters.hpp       AlbumGridAdapter + TrackListAdapter declarations
  mpd/mpd_worker.*      worker thread owning the one mpd_connection;
                        jobs in, WorkerUpdates out (via DeferredCall)
  mpd/mpd_client.*      synchronous libmpdclient wrapper (worker thread only)
  models/models.*       Track/Album/PlaybackSnapshot + grouping/formatting
lib/                    noctalia-ui, vendored verbatim (see below)
```

Threading rule: the UI thread never touches libmpdclient and never does
network or file IO for artwork beyond a cached-path `stat`. The worker
thread serializes connect/library/playback/queue/artwork jobs and posts
finished `WorkerUpdate`s back with `DeferredCall::callLater`, exactly like
the shell's async services. Playback state is refreshed once per second
plus after every command; the playback bar and sidebar status are updated
in place (stored widget pointers), so the 1 Hz refresh never rebuilds the
scene. Structural changes (page switch, library load, queue change while
the Queue page is visible, artwork arrival for the open album) go through
a full `buildScene` in the surface's PrepareFrame/Layout phase, following
`SettingsWindow`'s pattern.

`lib/` is a verbatim copy of `~/Projects/noctalia/lib` at upstream commit
`2ceac56ddfa5175666fd77cd983c0dcc156ab845`, per upstream's documented
consumer integration (`subdir('lib')`, outputs `noctalia_ui_dep` and
`noctalia_ui_codecs_dep`). It is not patched in any way; the MIT license is
in `LICENSE`.

## Noctalia UI components reused

Windowing/rendering (from `lib/wayland`, `lib/render`):

- `WaylandConnection` (outputs, seat pointer/keyboard events, cursor
  shape, fractional scale), `ToplevelSurface` (1200×800 xdg toplevel,
  configure/close callbacks, `beginMove`), `Surface` frame scheduling
  (`setPrepareFrameCallback`, `requestLayout`/`requestRedraw`,
  `drainPendingFrameWork`/`drainPendingRenders`).
- `GlSharedContext` + `RenderContext` (`makeCurrent`, `renderTarget()`),
  `AsyncTextureCache` as a `PollSource`, and the opt-in codec pack
  (`codecs::installImageDecoder()`, `noctalia_ui_codecs_dep`) so `Image`
  decodes JPEG/PNG/WebP/etc. artwork off-thread.
- `AnimationManager`, `DeferredCall` (worker → UI marshaling, wake fd in
  the poll loop), `PollSource` interface, `Logger`/log file,
  `UiPhaseScope` layout-phase guarding.

Controls and layout (from `lib/ui`):

- Declarative builders `ui::column`/`ui::row`/`ui::button`/`ui::label`/
  `ui::box`/`ui::glyph`/`ui::image`/`ui::separator`/`ui::slider`/
  `ui::virtualGridView`/`ui::virtualListView` on top of `Flex` — the
  whole UI is composed with these, no raw scene nodes outside the two
  tile/row node classes (which follow `WallpaperTile`'s shape).
- `VirtualGridView` + `VirtualGridAdapter` for the album grid (pooled
  tiles, cover-fit artwork, hover/selection binding, activation) and
  `VirtualListView` + `VirtualListAdapter` for tracks/queue/artists/
  playlists, both with preserved `ScrollViewState`.
- `Button` (Tab variant for sidebar nav, Primary/Ghost/Destructive in
  content and transport), `Label` (ellipsized title/artist), `Box`
  (artwork hosts, sidebar/bar fills), `Image` (cover-fit, rounded,
  async file loading), `Glyph` (Tabler icons: `album`, `microphone`,
  `music`, `playlist`, `list-numbers`, `player-play-filled`,
  `player-pause-filled`, `player-skip-back/forward-filled`, `plus`,
  `trash`, `arrow-up/down`, `chevron-left`, `refresh`, `x`),
  `Separator`, `Slider` (seek/progress), `InputDispatcher` for all
  pointer/keyboard routing.
- Theming: `Palette`/`ColorRole`/`colorSpecFromRole` with a hand-built
  dark palette installed via `setPalette()`, `Style` spacing/radius/font
  metrics, `itemStateColors`/`itemStateBorder` state helpers, and the
  vendored Tabler glyph font from `lib/assets`.

Startup (the application-policy hooks `ARCHITECTURE.md` says the library
expects): `setApplicationIdentity()` (`sirinia` / `MPDPLAYER_*` env
prefix), `setUiStrings()`, and `paths::setAssetRoots()` pointing at the
library assets (installed `<prefix>/share/sirinia/assets`, with
exe-relative fallbacks for build-tree runs).

## Limitations found / workarounds

These are the gaps encountered while treating `noctalia-ui` as a standalone
library; none required modifying `lib/`.

1. **No standalone example or app skeleton.** Initialization had to be
   assembled from the shell's `main.cpp`, `shell_library.cpp`,
   `Application` init order and `SettingsWindow`. In particular there is
   no default palette in the library (`palette` starts zeroed), so a
   consumer must call `setPalette()` before building UI — done in
   `main.cpp` with a dark palette modelled on upstream's built-in dark
   palettes.
2. **The main loop is shell-only.** `src/app/main_loop.cpp` is tied to
   `Application`/`Bar` and isn't part of `lib/`. The app therefore runs
   its own simplified poll loop (Wayland fd + `DeferredCall` wake fd +
   `AsyncTextureCache` poll source + surface frame/render draining), which
   is enough for a single-window app but duplicates ~80 lines of upstream
   loop logic. A reusable `MainLoop` in `lib/` (taking poll sources and a
   shutdown flag) would help consumers a lot.
3. **Asset roots must be explicit for consumers.** `paths::setAssetRoots()`
   is mandatory here (otherwise discovery assumes the shell's bundle
   layout). `main.cpp` tries exe-relative candidates (installed
   `../share/sirinia/assets`, build-tree `../../lib/assets`, env
   overrides) and fails with a clear message if the glyph font isn't
   found.
4. **Codec pack is opt-in and easy to miss.** The core library has no
   image codecs; without `noctalia_ui_build_codecs = true` +
   `codecs::installImageDecoder()` every `Image` stays blank. It worked
   verbatim once enabled.
5. **`VirtualGridAdapter::bindTile` gets no `Renderer`.** `Image` file
   loading needs one, so the adapter caches a `Renderer*` refreshed by
   the owner each frame (the same trick `WallpaperPanel` uses). Workable,
   but a renderer parameter (like `VirtualListAdapter::bindItem`) would
   be cleaner.
6. **`ProgressBar` is display-only** (no click/drag seek). The transport
   uses `Slider` as the seekbar instead, committing on drag end.
7. **Tooltips need a host.** `Button` tooltips are set, but rendering
   them is the shell's `TooltipManager` (`src/shell/tooltip`), which a
   standalone app doesn't have — tooltips currently don't appear. A
   library-level tooltip surface would close this gap.
8. **Decorations are the application's problem** (by design in
   `ARCHITECTURE.md`). It worked out because the compositor draws its
   own decorations; header-drag moving is implemented manually mirroring
   `SettingsWindow::onPointerEvent`. No `TextInputService` is wired, so
   IME/virtual-keyboard paths are untested (the app has no text inputs).
9. **MPD artwork quirks (server-side, worked around in the worker):**
   `albumart` failures leave a sticky libmpdclient server error, so the
   worker reconnects after a failed fetch; `albumart` only finds art
   beside the file itself, so covers in a parent album folder (`CD1/`)
   need a local-file fallback — and `listallinfo` songs carry no
   `RealUri`, so the fallback reconstructs paths under `$HOME/Music`
   (`MPD_MUSIC_DIR` overrides). Artwork bytes are cached as files under
   `~/.cache/sirinia/art/` because `Image` loads from paths (decoding
   MPD bytes via `setSourceRaw` would mean writing a JPEG decoder glue
   layer for no benefit). Note most of the test library simply has no
   artwork anywhere; those tiles correctly show the placeholder glyph.
10. **Bare `search` is rejected by MPD** ("too few arguments"), so the
    library scan uses `listallinfo ""` in one pass instead of search.
11. **Font fallback is system-provided.** Titles in scripts the desktop
    fonts lack (e.g. CJK) render as tofu boxes — this is `fontconfig`/
    Pango behaviour shared with the shell, not app-specific.

Prototype limits (not library limits): no search field, no volume or
repeat/shuffle controls, no drag-and-drop queue reordering (up/down
buttons instead), album grouping by AlbumArtist+Album splits loose
singles/compilations into many small albums, and resize behavior relies
on the same relayout-in-PrepareFrame pattern as `SettingsWindow` (grid
columns themselves are library-driven via `minCellWidth`).

## Verification performed

- Clean Meson+ninja build with `-Wall -Wextra -Wpedantic` (one warning
  found and fixed), and a separate `--prefix` install run.
- Launched against a real MPD server (522 tracks): library scan, grid,
  queue page, tracks page, album detail all rendered (screenshots above);
  playback bar time/progress advanced live.
- Worker harness against the same MPD: artwork fetch (including the
  parent-folder cover fallback) and pause/play toggling (restored to
  playing afterwards).
- Embedded artwork: `metaflac` confirms PICTURE blocks in the test files;
  MPD `readpicture` returns them as JPEG (chunked by offset) while
  `albumart` returns `No file exists`. With the embedded-first fetch, the
  running app cached 100+ album covers from file metadata within a
  minute of launch (valid JPEGs under `~/.cache/sirinia/art/`).
- Mock-mode harness (unreachable MPD port): add album, play position,
  delete, move, toggle, clear and playlist play all pass.
- When MPD is unavailable the app launches with mock data and shows
  "Disconnected — mock library" in the sidebar.
