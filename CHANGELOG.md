# Changelog

All notable changes to Sirinia are documented here, following
[Keep a Changelog](https://keepachangelog.com/). Sirinia has **not had an
official release yet** — everything below is the current unreleased
development state (the Meson project version is set to `0.0.1` to identify
it).

## [Unreleased]

### Added

- Native Wayland MPD player built on the vendored `noctalia-ui` library
  (C++23, Meson/Ninja, OpenGL): no GTK/Qt toolkit dependencies.
- Library browsing: Albums grid with artwork, Artists with detail pages,
  Tracks, server Folders, and browsing/playing stored Playlists.
- Playback: persistent three-zone playback bar (track info, transport +
  seek, secondary controls), volume, repeat (off/all/one/stop-after-track),
  shuffle and consume modes synced with MPD state.
- Queue as a full-page toggle view (reorder, remove, clear, shuffle);
  track-details view with artwork, metadata and file details, opened from
  the playback bar.
- Search: per-page contextual search with highlighting, plus global search
  (Ctrl+K) with keyboard navigation and history.
- Artwork from MPD (embedded art, `albumart`, local cover files) with local
  caching; optional Deezer artist photos gated by a Settings network toggle.
- Live Noctalia theme following with a built-in fallback palette.
- Settings page: connection status/server/version, library rescan, audio
  output management, and configurable persisted keybindings.
- Mock-library mode when no MPD server is reachable.
- Explanatory hover tooltips on all icon controls.
- Desktop integration: `.desktop` entry, hicolor app icon, Meson install
  rules; Sirinia branding (logo and icon assets under `assets/`).

### Known limitations of the unreleased build

- Alpha quality; see [documented bugs](documented_bugs.md) for the current
  known issue (track-details Artist/Album vertical misalignment).
- MPD connection settings are environment-variable only (no GUI editor yet).
- Playlist management (create/edit/delete) is not implemented.
- No lyrics, MPRIS/media-key, or tray integration yet.
