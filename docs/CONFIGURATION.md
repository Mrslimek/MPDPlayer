# Configuration

## MPD connection

Sirinia connects to MPD over TCP. There is **no GUI for connection
settings yet** (host/port/password editing is planned — see
[ROADMAP](../ROADMAP.md)); configuration is via environment variables:

| Variable | Default | Meaning |
|---|---|---|
| `MPD_HOST` | `localhost` | MPD server hostname or IP. |
| `MPD_PORT` | `6600` | MPD server port. Invalid/`0` values fall back to 6600. |
| `MPD_PASSWORD` | *(unset)* | Password sent after connect, if set. |
| `MPD_MUSIC_DIR` | `$HOME/Music` | Local music directory used only to find cover-art files on disk when the server returns none. Irrelevant for remote libraries. |

Example (remote server):

```sh
MPD_HOST=192.168.1.10 MPD_PORT=6600 MPD_PASSWORD=secret sirinia
```

## Settings stored by the app

The Settings page covers: connection status / server / MPD version,
music-library rescan, configurable keybindings, the Deezer artist-images
network toggle, and audio-output enable/disable. Keybindings and the
network toggle persist in:

```
$XDG_STATE_HOME/sirinia/settings.txt      (fallback: ~/.local/state/sirinia/settings.txt)
```

`key=value` lines understood there:

- `artistImages=1|0` — allow fetching artist photos from Deezer
  (default on). Turning it off stops all network requests; already
  cached images remain visible.
- `bind.togglePause`, `bind.next`, `bind.previous`, `bind.globalSearch`,
  `bind.back` — keybindings edited in Settings (keysym + modifier mask,
  managed by the UI; hand-editing is not recommended).

Search history is kept next to it in `search-history.txt` (most recent
global-search queries).

> First run after the rename from "MPDPlayer" automatically renames any
> existing `mpdplayer/` state directory to `sirinia/`, so settings and
> history carry over.

## Cache and logs

Under `$XDG_CACHE_HOME/sirinia/` (fallback `~/.cache/sirinia/`):

| Path | Contents |
|---|---|
| `art/` | Album artwork fetched from MPD, cached as image files. |
| `artist-art/` | Deezer artist images, plus `missing-artists.txt` (negative cache of artists with no match, so they are not re-queried every visit). |
| `sirinia.log` | Application log (also written to stderr). |

Deleting the cache directory is safe; artwork is re-fetched on demand.

## Environment variables

Connection-related variables are listed above. Additional variables the
app reads:

| Variable | Meaning |
|---|---|
| `XDG_STATE_HOME`, `XDG_CACHE_HOME` | Standard XDG base dirs for state/cache above. |
| `HOME` | Fallback for state/cache/music dirs and for locating the Noctalia shell state (theme palette). |
| `MPDPLAYER_LIBRARY_ASSETS_DIR` | Override where the noctalia-ui library assets (glyph font) are loaded from. |
| `MPDPLAYER_APP_ASSETS_DIR` | Override the application asset root. |

Developer/debug aids (also read): `MPDPLAYER_START_PAGE`
(`Albums|Artists|Tracks|Folders|Playlists|Queue|Settings|NowPlaying`),
`MPDPLAYER_TEST_OPEN_ALBUM`, `MPDPLAYER_TEST_ARTIST`,
`MPDPLAYER_TEST_FOLDER`. The `MPDPLAYER_` prefix is kept historical;
`SIRINIA_`-prefixed equivalents do not exist.

## Theming

If a Noctalia shell state directory is present, Sirinia follows the
active Noctalia palette (including live changes); otherwise it uses a
built-in dark fallback palette. See
[Architecture](ARCHITECTURE.md#noctalia-ui-integration).

## Mock mode (no MPD server)

If no MPD server answers on connect, Sirinia still launches with a
built-in mock library and the sidebar shows "Disconnected — mock
library". All controls work against the mock with the same semantics,
which is useful for UI testing. When a server becomes reachable, press
**Reconnect** in the sidebar (or restart the app).

## Troubleshooting connection issues

1. Confirm MPD is up and listening where you expect
   (e.g. `ss -ltnp | grep 6600` on the server host).
2. Check the Settings page: it shows connection status, server name and
   MPD version when connected.
3. Wrong host/port/password → fix the `MPD_*` environment and press
   **Reconnect** (or restart; env is read once at startup).
4. Remote server: check firewalls between you and the server; MPD is a
   plain TCP protocol with no TLS of its own.
5. Read `~/.cache/sirinia/sirinia.log` for the worker's connection
   errors.
