# Assets

Branding and icon files for Sirinia.

| Path | Contents |
|---|---|
| `branding/logo.png` | Full wordmark logo (bird + "Sirinia"), used in the README. Raster only — no SVG source exists. |
| `icon/sirinia.png` | Square app-icon master artwork (1254×1254). |
| `icon/hicolor/<size>x<size>/apps/sirinia.png` | Pre-generated Linux icon-theme sizes: 64, 128, 256 and 512 px, transparent corners. Installed by Meson into `<datadir>/icons/hicolor/<size>x<size>/apps/`. |
| `screenshots/` | Application screenshots used by the README. |
| `sirinia.desktop` | Desktop entry, installed to `<datadir>/applications/`. |

## Icon format notes

- The icon ships as PNG at fixed sizes in the hicolor theme layout
  (`<size>x<size>/apps/`), which is the layout Linux desktops (including
  wlroots-based shells) look up by the desktop entry's `Icon=sirinia`.
- If the artwork changes, regenerate the hicolor sizes from the master
  with transparent corners kept transparent, e.g.:

  ```sh
  for s in 64 128 256 512; do
    mkdir -p "assets/icon/hicolor/${s}x${s}/apps"
    # resize assets/icon/sirinia.png to ${s}x${s} (keeping alpha)
    # and save as assets/icon/hicolor/${s}x${s}/apps/sirinia.png
  done
  ```

- A vector (SVG) master would be preferable for future artwork revisions,
  but none exists yet; do not fabricate one by wrapping a raster image in
  an SVG file.
