<p align="center"><img src="assets/branding/logo.png" alt="Sirinia logo" width="360"></p>

# Sirinia

![status](https://img.shields.io/badge/status-alpha-orange)

A native Linux music player for MPD, built with Noctalia UI. No GTK, no Qt — just Wayland and OpenGL.

## Screenshots

<p align="center">
  <img src="assets/screenshots/albums.jpg" alt="Album grid" width="860">
</p>
<p align="center">
  <img src="assets/screenshots/queue.jpg" alt="Queue view" width="860">
</p>

## Features

- **Library browsing** — Albums grid with artwork, Artists (with detail page),
  Tracks, Folders on the server, and Playlists. Play, add to queue, or shuffle
  whole albums, artists, playlists and folders; per-track play/add buttons.
- **Search** — contextual search on every library page with result
  highlighting, plus a global search (Ctrl+K) grouped by artist/album/track/
  playlist, with keyboard navigation and history.
- **Playback** — persistent playback bar with previous / play-pause / next,
  seek, volume, repeat (off / all / one / stop-after-track), shuffle and
  consume modes, all synced with MPD state (including changes from other
  clients). The Queue is a full-page toggle view (reorder, remove, clear,
  shuffle); clicking the artwork opens a track-details view with metadata
  and file details — playback controls always live in the bar.
- **Artwork** — from MPD (embedded art, `albumart`, local cover files),
  cached locally; optional artist photos from Deezer (Settings toggle,
  off = no network requests).
- **Theming** — follows the active Noctalia palette live, with a built-in
  fallback palette.
- **Settings** — connection status/server version, library rescan with
  progress, audio-output management, and configurable keybindings.
- Works (in mock mode) even when no MPD server is reachable.

## Tech stack

C++23, Meson/Ninja, OpenGL over Wayland. UI/rendering/input come from the
vendored [noctalia-ui](https://github.com/noctalia-dev/noctalia-ui) library
(`lib/`); MPD communication uses `libmpdclient` on a background worker
thread; artist photos use libcurl. No GTK, Qt, QML, Electron or Flutter.

## Quick start

```sh
git clone https://github.com/Mrslimek/SiriniaPlayer.git
cd Sirinia
meson setup build
ninja -C build
./build/sirinia
```

For dependencies, installation (including a proper desktop install with
icon and launcher entry), and MPD setup, see
[Installation](docs/INSTALLATION.md).

Sirinia connects to MPD at `localhost:6600` by default; use `MPD_HOST`,
`MPD_PORT` and `MPD_PASSWORD` environment variables for remote or
password-protected servers — see [Configuration](docs/CONFIGURATION.md).

## Keyboard shortcuts

Defaults (all remappable in Settings):

| Key | Action |
|---|---|
| `Space` | Play / pause |
| `N` / `P` | Next / previous track |
| `Ctrl+K` | Global search |
| `Esc` | Back / close search |
| ↑ / ↓ + `Enter` | Navigate and open global-search results |
| *(typing)* | Focuses the current page's search field |

## Limitations

- Alpha software; expect rough edges (see [documented bugs](documented_bugs.md)).
- MPD connection settings are environment-only for now (no GUI editor yet).
- Playlists can be browsed and played, but not yet created/edited from Sirinia.
- No lyrics, MPRIS/media keys, or system tray integration yet.
- Albums are grouped by album + album artist, so loose singles and
  compilations may appear as many small albums.
- Text in scripts the desktop fonts lack (e.g. CJK) may render as tofu boxes.

## Documentation

- [Installation](docs/INSTALLATION.md) — dependencies, build, install, MPD setup
- [Configuration](docs/CONFIGURATION.md) — connection env vars, settings/cache/log locations
- [Architecture](docs/ARCHITECTURE.md) — threading model, worker flow, noctalia-ui integration
- [Roadmap](ROADMAP.md) — planned and in-progress work
- [Contributing](CONTRIBUTING.md) — development setup and PR expectations

## License

MIT — see [LICENSE](LICENSE). The vendored `noctalia-ui` library in `lib/`
is likewise MIT-licensed (upstream:
[noctalia-dev/noctalia-ui](https://github.com/noctalia-dev/noctalia-ui)).

---

> [!WARNING]
> **This project is currently fully vibe-coded — use it with caution.**
> It was written with heavy AI assistance and is alpha-quality software:
> expect bugs, rough edges, and APIs/behaviour changing without notice.
> Back up anything you care about (your MPD library is only ever read, but
> Sirinia's own settings/cache live under `~/.local/state/sirinia` and
> `~/.cache/sirinia`).
