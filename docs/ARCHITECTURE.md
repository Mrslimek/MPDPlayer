# Architecture

Sirinia is a single-window Wayland application written in C++23. All UI
rendering/layout/input comes from the vendored `noctalia-ui` library in
`lib/`; all music state comes from MPD via `libmpdclient`.

```mermaid
flowchart LR
    subgraph UI["UI thread"]
        APP[Application<br/>state + poll loop]
        UIW[Scene: sidebar, pages,<br/>playback bar]
        DISP[InputDispatcher]
        APP --> UIW
        APP --> DISP
    end
    COMP[Wayland compositor] -->|pointer/keyboard| DISP
    UIW -->|frames| COMP
    subgraph WORKER["MPD worker thread"]
        W[MpdWorker<br/>job queue]
        C[MpdClient<br/>libmpdclient]
        W --> C
    end
    MPD[(MPD server)]
    C <-->|TCP 6600| MPD
    APP -->|jobs| W
    W -->|WorkerUpdate<br/>via DeferredCall| APP
    subgraph ART["Artist artwork thread"]
        P[ArtistArtworkProvider<br/>libcurl]
    end
    APP -->|artist names| P
    P -->|api.deezer.com| NET[(Deezer API)]
    P -->|cached files| CACHE[(~/.cache/sirinia)]
    W -->|artwork bytes→files| CACHE
```

## Entry point

`src/main.cpp` performs the library's expected application-policy setup:
`setApplicationIdentity()` (name `sirinia`, historical `MPDPLAYER_` env
prefix), a fallback dark palette, asset-root resolution (installed
`share/sirinia/assets`, build-tree fallbacks, or the
`MPDPLAYER_*_ASSETS_DIR` overrides — failing with a clear message if the
glyph font is not found), codec installation, then constructs and runs
`Application`.

## UI layer

- `src/app/application.*` — owns all application state, the Wayland/GL
  setup, and the main loop: a `poll()` over the Wayland fd, the
  `DeferredCall` wake fd, and the async texture cache, with a 250 ms
  timeout. A 1 s tick refreshes playback state and polls the Noctalia
  palette watcher. Structural changes go through a full `buildScene`
  rebuild in the surface's frame/layout phase.
- `src/ui/main_window.cpp` — builds the entire scene graph each rebuild
  (sidebar, pages, overlays, playback bar) from declarative `ui::`
  builders, plus the pooled `AlbumTile`/`TrackRow` nodes and the two
  adapters (`src/ui/adapters.hpp`): `AlbumGridAdapter` for the album
  grid and `TrackListAdapter` for tracks/queue/artists/playlists.
  The playback bar is built once and detached/reattached across
  rebuilds so its layout never shifts; its contents (title, buttons,
  sliders) are updated in place by `syncPlaybackBar()`, so the 1 Hz
  refresh never rebuilds the scene. Widget contents are synced before
  layout so measured sizes include real texts.
- Queue and Now Playing (track details) are toggle full-page views over
  the current section, opened from the playback bar; the sidebar keeps
  the underlying section selected while either is open.
- Hover tooltips: the library stores tooltip text on the hovered widget
  and reports hover changes; rendering the popup is the host app's job,
  implemented in `Application` (500 ms delay, themed popup, placement
  honoured and clamped to the window).

## MPD communication and threading

- `src/mpd/mpd_client.*` is a synchronous `libmpdclient` wrapper used
  **only** on the worker thread.
- `src/mpd/mpd_worker.*` owns the single connection and serializes jobs
  (connect/library scan, playback status, queue/artwork loads, commands)
  through a queue. Results return as `WorkerUpdate`s marshalled to the
  UI thread with `DeferredCall::callLater`.
- The UI thread never calls libmpdclient and does no network or artwork
  file IO beyond cached-path lookups.
- If no server answers, the worker serves a built-in mock library with
  the same semantics (the UI shows "Disconnected — mock library").
- Protocol quirks handled in the worker: the library scan uses a single
  `listallinfo ""` (bare `search` is rejected by MPD); a failed
  `albumart` leaves a sticky server error, so the worker reconnects
  after a failed fetch; artwork lookup falls back to cover files next
  to (or above) the audio file, reconstructing paths under
  `$HOME/Music` (`MPD_MUSIC_DIR` overrides) since `listallinfo` songs
  carry no real URI. Artwork bytes are cached as files under
  `~/.cache/sirinia/art/` because `Image` loads from paths.

## Other background work

- `src/metadata/artist_artwork.*` runs on its own thread: exact-match
  Deezer lookups via libcurl, persisted negative cache
  (`missing-artists.txt`), 30 s per-artist cooldown, gated by the
  Settings network toggle.
- `src/theme/noctalia_palette.*` parses the Noctalia shell's palette
  state and derives the semantic `ColorRole`s the UI uses; a watcher
  polls it on the 1 s UI tick so theme changes apply live. When no
  shell state exists the fallback palette from `main.cpp` is used.

## State management

Plain structs in `src/models/models.*`: `LibrarySnapshot` (tracks,
albums grouped by album+album-artist, artists, playlists),
`PlaybackSnapshot` (status, queue, current track), folder listings.
The worker produces immutable snapshots; the UI thread owns and mutates
them in update handlers. Search matching (ASCII + Cyrillic folding,
match highlighting) also lives in `models.cpp`.

## Event handling

All pointer/keyboard routing goes through the library's
`InputDispatcher`. Keyboard shortcuts are configurable in Settings
(persisted; defaults: Space play/pause, N next, P previous, Ctrl+K
global search, Esc back/close). Hardcoded behaviour: typing in a page
focuses its local search, arrow keys/Enter navigate global-search
results, and dragging the header area moves the window (the compositor
draws decorations).

## noctalia-ui integration

`lib/` is a vendored copy of the upstream `noctalia-ui` library,
integrated the documented consumer way (`subdir('lib')`, codec pack
enabled so `Image` decodes JPEG/PNG/WebP/etc. off-thread). It is
*mostly* verbatim, with small local patches on top — currently
`Slider::setTooltip` and the matching `SliderProps.tooltip` builder
field (`lib/ui/controls/slider.*`, `lib/ui/builders.*`), added so
sliders can carry hover hints like buttons do. Keep patches minimal
and call them out in commits when touching `lib/`.

Known as-a-library gaps encountered (upstream `noctalia-ui`, worked
around in Sirinia): no standalone app skeleton or default palette
(consumer must `setPalette()`), the shell main loop is not part of the
library (Sirinia runs its own simplified poll loop), asset roots must
be set explicitly, `VirtualGridAdapter::bindTile` receives no
`Renderer*` (adapter caches one), and `ProgressBar` is display-only
(the seek bar is a `Slider` committing on drag end).

## Build structure

One Meson project (`meson.build`): the `sirinia` executable from
`src/main.cpp` + `src/app`, `src/ui/main_window.cpp`,
`src/models`, `src/mpd`, `src/theme`, `src/metadata`, linking
`noctalia_ui_dep` and `noctalia_ui_codecs_dep` plus `libmpdclient`,
libcurl and nlohmann-json. Installation lays out the binary, desktop
entry, hicolor icons, and `lib/assets` under `<prefix>/share/sirinia/`.
