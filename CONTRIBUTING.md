# Contributing to Sirinia

Thanks for your interest! Sirinia is alpha software written with heavy AI
assistance (see the note in the [README](README.md)) — contributions are
welcome, with the understanding that the codebase is still settling.

## Development setup

You need a Wayland session and an MPD server (or none — Sirinia falls
back to a mock library). Build dependencies are listed in
[Installation](docs/INSTALLATION.md#arch-linux) (Arch package names are
the verified ones).

```sh
meson setup build
ninja -C build
./build/sirinia
```

For a proper desktop install during development:

```sh
meson setup build --prefix ~/.local
ninja -C build install
```

## Project structure

```
src/main.cpp            entry point: identity, palette, asset roots, run
src/app/                Application: state, main poll loop, input routing
src/ui/main_window.cpp  all scene construction; adapters in adapters.hpp
src/mpd/                MpdWorker (thread + job queue) and MpdClient
src/models/             library/playback snapshots, grouping, search matching
src/theme/              Noctalia palette parsing/watcher
src/metadata/           Deezer artist-artwork provider (own thread)
lib/                    vendored noctalia-ui (see below)
docs/                   user/dev documentation
assets/                 branding, icons, desktop entry, screenshots
```

See [Architecture](docs/ARCHITECTURE.md) for the threading model and
workflow details. There is currently **no automated test suite**;
changes are verified by building and manual testing against a real (and
the mock) MPD server.

## The vendored noctalia-ui library

`lib/` is a vendored copy of
[noctalia-dev/noctalia-ui](https://github.com/noctalia-dev/noctalia-ui),
integrated via `subdir('lib')`. It is *mostly* verbatim upstream, with
small local patches (currently `Slider::setTooltip` and the matching
`SliderProps.tooltip` builder field).

Implications for contributions:

- Prefer fixing things in Sirinia's own code (`src/`) over patching `lib/`.
- If a change in `lib/` is genuinely needed, keep it minimal, self-contained,
  and call it out explicitly in your commit message / PR description.
- Don't reformat or wholesale-update `lib/` in unrelated PRs.

## Code conventions

- C++23, Meson build (no CMake), no new toolkit dependencies (no GTK/Qt).
- Follow the surrounding style in the file you're touching; the build
  uses `-Wall -Wextra -Wpedantic`.
- The UI thread must never call libmpdclient or do network/file IO for
  artwork — go through the worker/provider threads (see Architecture).
- UI colours come from semantic `ColorRole`s, never hardcoded.

## Pull request expectations

- Branch from `master`; keep PRs focused on one change.
- Build must succeed cleanly (`meson setup build && ninja -C build`).
- Describe what you tested manually; include before/after screenshots
  for UI changes (the PR template asks for these).
- Reference the related issue if there is one.

## Reporting bugs

Use the bug-report issue template (include system info, MPD version and
`~/.cache/sirinia/sirinia.log` excerpts). Known issues and past
investigations live in [documented_bugs.md](documented_bugs.md) — check
there before filing, and please keep the notes technical and factual.
