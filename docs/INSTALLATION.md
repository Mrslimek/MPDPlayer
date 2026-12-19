# Installation

Sirinia is a native Wayland application. It needs a running [MPD](https://www.musicpd.org/)
server to play music from (without one it starts in a mock-library mode — see
[Configuration](CONFIGURATION.md#mock-mode-no-mpd-server)).

## Build requirements

- C++23 compiler (GCC or Clang)
- Meson ≥ 1.1, Ninja, pkg-config
- A Wayland compositor with `xdg-shell` at runtime (fractional scaling and
  `wp_viewporter` are used when advertised)

### Arch Linux

Verified package names (current system packages):

```sh
sudo pacman -S --needed base-devel meson ninja pkgconf \
  wayland wayland-protocols libglvnd libepoxy \
  freetype2 fontconfig cairo pango harfbuzz libxkbcommon glib2 \
  nlohmann-json stb libmpdclient curl \
  librsvg libwebp libjxl
```

For the server itself (optional at build time, required for real playback):

```sh
sudo pacman -S mpd
```

### Debian / Ubuntu

Not yet verified or tested on Debian/Ubuntu. The build needs the system
packages providing these pkg-config modules (Meson will name the first
missing one):

`wayland-client`, `wayland-egl`, `egl` or `epoxy`, `glesv2` or `epoxy`,
`freetype2`, `fontconfig`, `cairo`, `cairo-ft`, `pango` (≥ 1.50),
`pangocairo`, `pangoft2`, `harfbuzz`, `xkbcommon`, `glib-2.0`, `gio-2.0`,
`nlohmann_json`, `libmpdclient`, `libcurl`, `librsvg-2.0`, `libwebp`,
`libwebpdemux`, `libjxl`, `libjxl_threads` — plus the `stb` headers
(`stb/stb_image_resize2.h`, `stb/stb_image_write.h`) and `wayland-scanner`
(from the Wayland development package).

## Building from source

```sh
git clone https://github.com/Mrslimek/SiriniaPlayer.git
cd Sirinia
meson setup build
ninja -C build
./build/sirinia
```

## Installing

User-local installation (recommended without root):

```sh
meson setup build --prefix ~/.local
ninja -C build install
```

This installs the binary, the desktop entry
(`share/applications/sirinia.desktop`), the hicolor icons
(`share/icons/hicolor/*/apps/sirinia.png`) and the library assets
(`share/sirinia/assets/`). Make sure `~/.local/bin` is in your `PATH`;
some launchers run with a bare systemd `PATH` that lacks it — in that
case either install system-wide (below) or point the installed desktop
entry's `Exec=` at the absolute binary path.

System-wide installation:

```sh
meson setup build --prefix /usr/local   # or /usr
ninja -C build install                   # may need sudo
```

Updating an existing installation is just `ninja -C build install` again.

## MPD setup

Sirinia talks to MPD over its standard TCP protocol (default
`localhost:6600`). A minimal local setup:

1. Install and configure MPD with your music directory, e.g.
   `music_directory "~/Music"` in `/etc/mpd.conf` or `~/.config/mpd/mpd.conf`.
2. Start it (`systemctl --user start mpd` for a user instance, or however
   your distro packages it).
3. Run `sirinia`. The sidebar shows the connection status; use
   **Reconnect** after changing server state. A library rescan is available
   in Settings.

Remote or password-protected servers are reached with environment
variables — see [Configuration](CONFIGURATION.md).

## Troubleshooting

| Symptom | Likely cause / fix |
|---|---|
| `stb/stb_image_resize2.h not found` at configure time | Install the `stb` package (Arch) or equivalent headers. |
| `wayland-scanner` not found | Install the Wayland development package (`wayland` on Arch). |
| `error: noctalia-ui library assets not found` | You are running an uninstalled binary away from the build tree. Run `./build/sirinia` from the repo, install properly, or set `MPDPLAYER_LIBRARY_ASSETS_DIR`. |
| App launches but shows "Disconnected — mock library" | No MPD answered at the configured address. Check that MPD is running and reachable, then press **Reconnect**. See [Configuration](CONFIGURATION.md#troubleshooting-connection-issues). |
| Artwork tiles are blank placeholders | The codec pack is compiled in by default; check the server actually serves art for those files and that `~/.cache/sirinia/art/` is writable. |
| Launcher entry does nothing | The launcher's `PATH` may lack `~/.local/bin` (bare systemd `PATH`). Use a system-wide install or an absolute `Exec=` path in the installed `.desktop` file. |
| Logs | Written to stderr and to `~/.cache/sirinia/sirinia.log`. |
