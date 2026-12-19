# Sirinia — Development Roadmap

**Status legend:** Done = implemented on `master` · Partial = implemented in part · Delayed = deliberately postponed · Planned = not yet implemented.

| Phase | Status |
|---|---|
| 1. Core music library | Done |
| 2. Artwork and visuals | Done |
| 3. Playback and queue | Done |
| 4. Playlists | Partial — browsing/playing done, management delayed |
| 5. Settings | Partial — connection editing not yet in the GUI |
| 6. Search | Done |
| 7. Advanced playback | Done, except 7.3 (see below) |
| 8. Now Playing / track details | Done as track-details view; lyrics delayed |
| 9. Personal library | Planned |
| 10. Queue improvements | Partial |
| 11. Desktop integration | Planned (in-app shortcuts done) |
| 12. Audio and quality of life | Partial |

## Phase 1. Core Music Library

### 1.1. Folders Browser
**Status:** Done.

**Goal:** Add a dedicated `Folders` section for browsing the music directory registered in MPD.

Tasks:
- Add `Folders` to the sidebar navigation.
- Retrieve the directory structure from MPD.
- Navigate through folders and subfolders.
- Display tracks contained in the selected folder.
- Support playing individual tracks.
- Support adding individual tracks to the queue.
- Support adding entire folders to the queue.
- Support playing entire folders.
- Provide basic navigation (back / parent directory).

Notes:
- Use MPD's database and directory commands rather than scanning the local filesystem.
- Account for the fact that MPD may run on a remote machine.

### 1.2. Artists Section
**Status:** Done.

**Goal:** Make artist browsing fully functional.

Tasks:
- Display all artists from the MPD library.
- Make artist entries clickable.
- Add an artist details page.
- Display all albums associated with the selected artist.
- Display all tracks associated with the selected artist.
- Support playing tracks and albums.
- Support adding tracks and albums to the queue.

### 1.3. Tracks Section Improvements
**Status:** Done — including explicit per-track Play buttons (row clicks do not start playback).

**Goal:** Make the global tracks list a fully functional music browsing interface.

Tasks:
- Allow playing a track immediately, not just adding it to the queue.
- Preserve existing queue functionality.
- Add appropriate track artwork thumbnails.
- Ensure consistent track interactions across Artists, Albums, Folders and Tracks.

---

## Phase 2. Artwork and Visual Experience

### 2.1. Unified Artwork Support
**Status:** Done.

**Goal:** Ensure that album and track artwork is displayed consistently throughout the application.

Tasks:
- Display artwork in the Tracks section.
- Display artwork in the Queue section.
- Reuse existing album artwork loading and caching logic.
- Handle missing artwork gracefully.
- Avoid redundant image requests and decoding.
- Ensure artwork loading does not block UI rendering.

### 2.2. Artist Images via Deezer
**Goal:** Automatically retrieve artist photographs from Deezer.

**Status:** Done — implemented after Phase 5.1, including the Settings network toggle that gates Deezer requests.

Tasks:
- Implement an artist artwork provider using Deezer.
- Search for artists and retrieve their image URLs.
- Download and cache artist images locally.
- Implement negative caching for failed lookups.
- Load images asynchronously.
- Handle missing or ambiguous artist matches.
- Provide fallback artwork when no image is available.

Notes:
- Keep the artwork provider independent of the UI.
- Do not make Deezer requests every time an artist page is opened.
- Consider adding other metadata providers in the future.

### 2.3. Noctalia Theme Integration
**Status:** Done — follows the live Noctalia palette with a fallback.

**Goal:** Make Sirinia visually integrate with the Noctalia desktop ecosystem.

Tasks:
- Read the active Noctalia color palette.
- Apply the palette dynamically to application components.
- Support changes when the user switches Noctalia themes.
- Map semantic colors to application elements:
  - Background
  - Surface / Cards
  - Primary / Accent
  - Text
  - Secondary Text
  - Borders
  - Hover and Selection states
- Provide a sensible fallback palette when Noctalia integration is unavailable.

Notes:
- Follow the same theming conventions used by other Noctalia applications.
- Avoid hardcoded colors in individual components.

---

## Phase 3. Playback and Queue

### 3.1. Queue Artwork and Interaction
**Status:** Done — the Queue is a full-page toggle view opened from the playback bar (not a sidebar section).

**Goal:** Improve the queue as a complete playback management interface.

Tasks:
- Display track artwork thumbnails.
- Ensure artwork is consistent with the Tracks and Albums sections.
- Preserve queue reordering and removal.
- Improve the currently playing track indicator.
- Consider adding context actions for tracks.

### 3.2. Playback Controls
**Status:** Done.

**Goal:** Complete the basic playback controls.

Tasks:
- Add volume control.
- Add shuffle toggle.
- Add repeat modes.
- Ensure playback state is synchronized with MPD.
- Handle state changes initiated by other MPD clients.

---

## Phase 4. Playlists (delayed)

### 4.1. Playlist Management
**Status:** Partial — listing, opening, playing, adding to queue and shuffling playlists are implemented; creating/editing/deleting playlists is delayed.

**Goal:** Implement complete playlist support.

Tasks:
- Display all MPD playlists.
- Open and browse playlist contents.
- Create playlists.
- Rename playlists.
- Delete playlists.
- Add tracks to playlists.
- Remove tracks from playlists.
- Save the current queue as a playlist.
- Load a playlist into the queue.
- Support importing/exporting playlists where practical.

Notes:
- Investigate cross-platform playlist portability.
- Consider M3U format and path compatibility between MPD servers and other music players.

---

## Phase 5. Application Settings (partially done)

### 5.1. Settings Interface
**Goal:** Provide a GUI for managing MPD configuration and library operations.

**Status:** Partially done — the Settings page, connection status display, library rescan and audio output management are implemented. MPD connection settings themselves (host, port, password) still come from the environment/defaults; see the note below.

Tasks:
- Add a Settings section.
- Display the current MPD connection status.
- Provide a manual music library update / rescan action.
- Show update progress and completion status.
- Display available MPD audio outputs.
- Allow enabling and disabling audio outputs.
- Provide basic MPD server information.
- Handle connection errors and unavailable operations gracefully.

Notes:
- Start with functionality supported by the MPD protocol.
- Do not expose arbitrary MPD configuration editing initially.
- TODO: write a complete technical task for organising MPD connection settings — where host/port/password live, how persisted settings relate to environment variables and defaults, and when changes take effect — before implementing connection editing in the GUI.

---

# Sirinia — Additional Feature Roadmap

## Phase 6. Search

### 6.1. Contextual Search
- Search in Albums.
- Search in Artists.
- Search in Tracks.
- Search in Folders.
- Search in Playlists.
- Debounced search.
- Search result highlighting.
- Search by multiple metadata fields.
- Play / Add to Queue from results.

### 6.2. Global Search
- Global search accessible from every section.
- Keyboard shortcut (Ctrl+K).
- Group results by Artists, Albums, Tracks and Playlists.
- Keyboard navigation.
- Search history.
- Direct playback and queue actions.

## Phase 7. Advanced Playback

### 7.1. Repeat Modes
- No Repeat.
- Repeat Queue.
- Repeat Track.
- Stop After Track.
- Synchronize modes with MPD status.

### 7.2. Shuffle
- Toggle Random mode.
- Shuffle current queue.
- Shuffle selected album.
- Shuffle selected playlist.
- Preserve currently playing track when appropriate.

### 7.3. Additional Playback Options (delayed since mpd have problems with these features)

**Status:** Consume mode is implemented (toggle in the playback bar; oneshot state shown when reported by the server). Crossfade, ReplayGain and MixRamp were implemented once, then cut: MPD does not reliably report them back in `status`, so they cannot be shown truthfully. Remain delayed.

- Consume mode. *(done)*
- Crossfade. *(delayed)*
- ReplayGain. *(delayed)*
- MixRamp. *(delayed)*

## Phase 8. Now Playing Experience

### 8.1. Expanded Now Playing Screen

**Status:** Done — as a *track details view*, not a second playback interface. Opened from the playback-bar artwork (Queue-style full-page toggle over the current section); it shows large artwork, track information and file details, with clickable artist/album links, and deliberately has **no** transport controls of its own (the persistent playback bar provides playback, progress/seeking, shuffle and repeat). The favorite action depends on Phase 9 (stickers) and is not yet included.

- Large album artwork.
- Track title, artist and album information.
- Year and genre.
- Playback progress and seeking. *(in the playback bar)*
- Previous / Play / Pause / Next. *(in the playback bar)*
- Shuffle and Repeat controls. *(in the playback bar)*
- Audio format information.
- Favorite action. *(pending Phase 9)*
- Navigation to artist and album pages.
- Responsive layout for different window sizes.

### 8.2. Lyrics (delayed since mpd doesnt have native lyrics support)
- Implement independent LyricsProvider.
- Support embedded lyrics (ID3 and Vorbis Comments).
- Support local LRC and TXT files.
- Integrate an online lyrics provider such as LRCLIB.
- Support synchronized lyrics.
- Highlight the currently active line.
- Automatically follow playback position.
- Cache downloaded lyrics.
- Provide a manual fallback when lyrics cannot be found.

### 8.3. Open track details from anywhere in the library (planned)

Today the track-details view opens only from the playback-bar artwork. Clicking a track row in the library does not (deliberately) start playback, and does not yet open details either.

## Phase 9. Personal Music Library

**Status:** Planned. A prototype (MPD-sticker favorites/ratings, local listening history) was developed on the unmerged `feature/personal-library` branch and is intentionally not on `master` yet.

### 9.1. Favorites
- Mark and unmark tracks as favorites.
- Dedicated Favorites section.
- Filter and sort favorites.
- Persist favorite state.

### 9.2. Ratings
- Rate tracks from 1 to 5 stars.
- Filter by rating.
- Sort by rating.
- Persist ratings using MPD stickers or application storage.

### 9.3. Listening History
- Recently played tracks.
- Playback timestamps.
- Play counts.
- Reopen tracks from history.
- Persistent local history database.

## Phase 10. Queue Improvements

**Status:** Partial — up/down reordering, remove, clear, shuffle-queue and now-playing indication are done; the items below remain planned.

- Drag & drop reordering.
- Play Next action.
- Add to Queue action.
- Add album / artist to queue.
- Remove individual tracks.
- Clear queue.
- Clear queue except current track.
- Save queue as playlist.
- Restore previous queue.
- Display upcoming track.
- Context menus.

## Phase 11. Linux Desktop Integration

**Status:** Planned — except in-app configurable keyboard shortcuts, which are done (Phase 5/6). MPRIS, media keys, notifications and tray integration are not implemented.

- MPRIS support.
- Keyboard media keys.
- Desktop notifications on track change.
- System media controls.
- Window-level keyboard shortcuts.
- Optional tray integration.
- Noctalia integration where appropriate.

## Phase 12. Audio and Quality of Life

**Status:** Partial — volume control and audio-output management are done; the rest is planned.

- Volume control.
- MPD audio output selection.
- Audio format and quality information.
- Sleep timer.
- Improved album sorting and filtering.
- Smart playlists.
- Listening statistics.

---

## Development Principles

- Use MPD as the source of truth for library and playback state.
- Keep UI components independent of MPD implementation details.
- Keep external metadata providers independent of the UI.
- Reuse artwork loading and caching infrastructure.
- Avoid blocking the UI thread.
- Preserve compatibility with remote MPD servers.
- Prefer extending `noctalia-ui` over implementing duplicate infrastructure.
- Test functionality against both mock data and a real MPD server.
