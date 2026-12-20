# Sirinia — Development Roadmap

Guiding principles (see also [20.12.2026.md](20.12.2026.md)):

- **Play is the primary action** and always replaces the queue with the
  selected context (album / track-in-context / recursive folder / artist /
  library / playlist), starting at the selected track. No append/merge.
- **No primary "Add to queue" buttons** in browsing views; manual queue
  management lives in the Queue view (and, later, per-entity menus).
- The Queue and track-details views are full-page toggles opened from
  the playback bar, over the current sidebar section. Track details is
  a metadata view, not a second playback interface.
- Minimal chrome: icon-rail sidebar, magnifier search fields, volume
  behind a hover popup. Preferences persist in `settings.txt`; colors
  come from semantic theme roles only.

**Status legend:** Done = implemented · Partial = implemented in part ·
Delayed = deliberately postponed · Planned = not yet implemented.

| Phase | Status |
|---|---|
| 1. Core music library | Done |
| 2. Artwork and visuals | Done |
| 3. Playback and queue | Done |
| 4. Playlists | Partial — browse/play done, management delayed |
| 5. Settings | Partial — connection editing not in the GUI yet |
| 6. Search | Done |
| 7. Advanced playback | Done, except 7.3 items below |
| 8. Track details | Done (lyrics delayed, open-from-library planned) |
| 9. Personal library | Planned (prototype on unmerged branch) |
| 10. Interface flexibility | Planned — see 20.12.2026.md agenda |
| 11. Desktop integration | Partial — MPRIS done; notifications/tray planned |
| 12. Audio and quality of life | Partial |

---

## Phase 1. Core Music Library — Done

- **1.1 Folders browser:** sidebar Folders section over MPD's database
  (`lsinfo`/`listallinfo`), recursive folder Play with deterministic
  entry ordering, per-track Play, parent navigation.
- **1.2 Artists:** artist list + detail page with per-album sections
  (header with cover/title/year/count and its own Play, indented
  tracks, collapse per album), Play-all and per-track Play. Artists are
  indexed by track credits as well as album artist (guest spots count).
- **1.3 Tracks:** global track list with artwork; a single click only
  selects a row, playback starts via the explicit Play button or a
  double-click on the row (in the current context).

## Phase 2. Artwork and Visual Experience — Done

- **2.1 Unified artwork:** album/track artwork throughout (grid, lists,
  queue, bar, track details), per-track cached files (compilations keep
  each track's own embedded cover), graceful placeholders, async fetch
  on the worker (embedded art first, then `albumart`, then local cover
  files).
- **2.2 Artist images (Deezer):** independent provider thread, exact
  match, persisted negative cache, 30 s cooldown, gated by the Settings
  network toggle (default on).
- **2.3 Noctalia theming:** follows the live Noctalia palette
  (watcher-polled) with a built-in fallback; semantic color roles only.

## Phase 3. Playback and Queue — Done

- Play always replaces the queue with the resolved context and plays
  immediately (see principles above); queue rows jump-play on their
  Play button.
- **Queue view:** full-page toggle from the playback bar — inspect,
  reorder (up/down), remove, clear, shuffle queue, now-playing
  indicator; underlying sidebar section stays selected.
- **Playback bar:** three zones (track info with clickable artwork →
  track details and artist/album links; transport + seek; repeat /
  shuffle / consume / volume-hover-popup / Queue toggle), state synced
  from MPD including changes by other clients.

## Phase 4. Playlists — Partial (management delayed)

Done: list playlists, open/browse, Play (replace queue), per-track Play
inside a playlist.

Delayed: create/rename/delete playlists, add/remove tracks, save queue
as playlist. Playlist *management* is out of scope for the minimal
Play-centric workflow for now.

## Phase 5. Settings — Partial

Done: Settings page with connection status/server/MPD version, library
rescan with progress state, audio-output enable/disable, configurable
persisted keybindings, Deezer network toggle.

Planned: GUI editing of MPD connection settings (host/port/password).
Those currently come from `MPD_HOST`/`MPD_PORT`/`MPD_PASSWORD` env or
defaults. A technical task (where settings live, precedence over env,
when changes apply) is needed before implementing.

## Phase 6. Search — Done

- Contextual search per page (Albums/Artists/Tracks/Folders/Playlists),
  debounced, with result highlighting; fields collapsed to a magnifier
  icon until clicked or typed into (type-to-focus), collapsing again
  on Esc / blur-with-empty-query.
- Global search (Ctrl+K by default, remappable): grouped artists/
  albums/tracks/playlists, keyboard navigation, persisted history.

## Phase 7. Advanced Playback

- **7.1 Repeat modes — Done:** off / repeat queue / repeat one / stop
  after track, synced with MPD (`repeat` + `single` states).
- **7.2 Shuffle — Done:** MPD random toggle (playback bar), synced.
  One-shot shuffled-play header buttons existed historically and are
  being removed (see 20.12.2026.md) — bar shuffle is the one shuffle.
- **7.3 Delayed:** consume mode is **done** (bar toggle incl. oneshot
  display). Crossfade, MixRamp and ReplayGain were implemented once, then
  **cut**: MPD (null output) accepts but does not reliably report them
  in `status`, so they cannot be shown truthfully. Remain delayed.

## Phase 8. Track Details (Now Playing)

- **8.1 Done as a track-details view:** opened from the playback-bar
  artwork; large artwork, TRACK INFORMATION + FILE DETAILS, clickable
  artist/album links, responsive layout. No transport controls of its
  own — the playback bar provides play/seek/shuffle/repeat. Favorite
  action pending Phase 9.
- **8.2 Lyrics — Delayed:** MPD has no native lyrics support; would need
  an independent provider (embedded/LRC/LRCLIB), sync and caching.
- **8.3 Planned:** open track details from anywhere in the library
  (today only via the playback-bar artwork).

## Phase 9. Personal Music Library — Planned

Favorites (MPD stickers), 1–5 ratings with filtering, and a local
listening history (recent/most-played, counts). A prototype exists on
the unmerged `feature/personal-library` branch and is intentionally not
in the current line yet.

## Phase 10. Interface Flexibility — Planned

From the 2026-12-20 agenda ([20.12.2026.md](20.12.2026.md)):

- Play button coverage audit (Tracks header, tiles, playlist rows…).
- Per-page view modes (grid ↔ list on Albums, Artists, Playlists and
  Folders, plus a Luciole-style Miller columns mode on Folders),
  persisted per page and switched via a segmented header control
  (Ctrl+1/2/3). The Tracks page deliberately has no plain grid view
  — track cards would only duplicate the Albums grid. Planned
  instead: a grouped "album view" for Tracks, showing all tracks
  grouped into per-album sections (like the artist page's album
  cards) instead of one flat list.
- Activation follows the Luciole file-view model, with no setting:
  a single click only selects/highlights the entity, a double click
  (within 400 ms) activates it — opens albums/artists/playlists/
  folders and plays tracks in the current context. Explicit Play
  buttons remain single-click. Grid activation is release-based
  (drag cancels); right-click selects and opens the entity menu.
- Luciole view extras: header sort menus per page (persisted
  `sort.<page>`), Tracks details columns with click-to-sort,
  drag-resize and drag-reorder (`columns.tracks`), stepped grid
  zoom (Ctrl+=/-/0 and Ctrl+scroll, persisted `view.gridZoom`),
  arrow-key focus cursor with a distinct focus ring + Enter
  activation, and centered glyph empty/loading notices. Deliberately
  not adopted (music-player semantics): multi-selection, Luciole's
  per-folder view memory, details-column visibility menus, Miller
  column resize dividers/shared scrollbar, and type-ahead typing
  modes (typing drives the search fields here).
- Three-dot entity menus (secondary actions incl. Add to queue as a
  menu item, Play Next, track info, show in file manager…).
- Clear contextual search on sidebar-tab switch (Queue/track-details
  overlays excepted).
- Hideable sidebar destinations (persisted toggles).
- Single-shuffle cleanup: remove Shuffle buttons outside the bar.

## Phase 11. Desktop Integration — Partial

Done: MPRIS (`org.mpris.MediaPlayer2.sirinia`): Play/Pause/PlayPause/
Stop/Next/Previous/Seek/SetPosition, Metadata (incl. artUrl), Loop/
Shuffle/Volume, Quit; Raise is a no-op (CanRaise=false), OpenUri plays
a single file path, TrackList interface not implemented. This makes
Noctalia/playerctl/media-key control work. In-app configurable
shortcuts are done.

Planned: hardware media keys handling beyond what clients send via
MPRIS/playerctld, desktop notifications on track change, system media
controls beyond MPRIS, optional tray.

## Phase 12. Audio and Quality of Life — Partial

Done: volume (hover popup), audio-output management, format/duration
info in track details.

Planned: filtering options beyond search (header sort menus on the
browsing pages are done). Removed as out of
scope: sleep timer, smart playlists, listening statistics (see below).

---

## Removed as out of scope (by design)

These were considered and deliberately dropped under the principles
above; do not re-add without revisiting the principles:

- Primary "Add to queue" buttons, "Play Next", multi-select queue
  building, drag-and-drop queue construction, save-queue-as-playlist,
  restore-previous-queue — queue construction is secondary/future
  (entity menus), not part of ordinary playback.
- Crossfade / MixRamp / ReplayGain — unreliable MPD reporting
  (see 7.3).
- Playlist import/export (M3U path portability) — management is
  delayed wholesale (Phase 4).
- Sleep timer, smart playlists, listening statistics — unrelated to
  the minimal Play-centric workflow.

## Development Principles

- Use MPD as the source of truth for library and playback state.
- Keep UI components independent of MPD implementation details.
- Keep external metadata providers independent of the UI.
- Reuse artwork loading/caching infrastructure.
- Avoid blocking the UI thread (worker/thread-owned MPD connection).
- Preserve remote-MPD compatibility (no local-filesystem assumptions
  except guarded artwork/show-in-file fallbacks).
- Prefer extending `noctalia-ui` over duplicating infrastructure;
  keep vendored-lib patches minimal and called out.
- Test against both mock mode and a real MPD server (prefer an
  isolated sandbox instance for destructive queue tests).
