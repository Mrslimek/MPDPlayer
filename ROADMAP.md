# MPDPlayer — Development Roadmap

## Phase 1. Core Music Library

### 1.1. Folders Browser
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
**Goal:** Make the global tracks list a fully functional music browsing interface.

Tasks:
- Allow playing a track immediately, not just adding it to the queue.
- Preserve existing queue functionality.
- Add appropriate track artwork thumbnails.
- Ensure consistent track interactions across Artists, Albums, Folders and Tracks.

---

## Phase 2. Artwork and Visual Experience

### 2.1. Unified Artwork Support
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
**Goal:** Make MPDPlayer visually integrate with the Noctalia desktop ecosystem.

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
**Goal:** Improve the queue as a complete playback management interface.

Tasks:
- Display track artwork thumbnails.
- Ensure artwork is consistent with the Tracks and Albums sections.
- Preserve queue reordering and removal.
- Improve the currently playing track indicator.
- Consider adding context actions for tracks.

### 3.2. Playback Controls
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

# MPDPlayer — Additional Feature Roadmap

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
- Consume mode.
- Crossfade.
- ReplayGain.
- MixRamp.

## Phase 8. Now Playing Experience

### 8.1. Expanded Now Playing Screen
- Large album artwork.
- Track title, artist and album information.
- Year and genre.
- Playback progress and seeking.
- Previous / Play / Pause / Next.
- Shuffle and Repeat controls.
- Audio format information.
- Favorite action.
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

### 8.3. When clicking on the track wherever in library opening of the details of the track (metadata, etc.) triggers

## Phase 9. Personal Music Library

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

- MPRIS support.
- Keyboard media keys.
- Desktop notifications on track change.
- System media controls.
- Window-level keyboard shortcuts.
- Optional tray integration.
- Noctalia integration where appropriate.

## Phase 12. Audio and Quality of Life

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
