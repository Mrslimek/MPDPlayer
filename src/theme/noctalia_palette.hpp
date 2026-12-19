#pragma once

#include "ui/palette.h"

#include <filesystem>
#include <optional>
#include <string_view>

namespace mpdplayer {

  // Parses one Noctalia palette JSON document (format v1 or v2, with
  // dark/light mode objects or a single root-level palette) and expands
  // it to a full Palette using the shell's derivation rules for the
  // container roles. Returns nullopt for unsupported versions or when
  // the palette has no primary/surface to derive from.
  [[nodiscard]] std::optional<Palette> parseNoctaliaPalette(std::string_view json, bool light);

  // Watches the shell's settings.toml [theme] section and the palette
  // file it points at, applying the resolved palette with setPalette()
  // whenever either changes. Sources without a palette file (builtin,
  // wallpaper-generated) leave the caller's palette untouched.
  class NoctaliaPaletteWatcher {
  public:
    // UI thread only. Returns true when a different palette was applied.
    bool poll();

  private:
    void resolve();
    bool loadAndApply();

    std::filesystem::path m_settingsPath;
    std::filesystem::path m_palettePath;
    std::filesystem::file_time_type m_settingsStamp{};
    std::filesystem::file_time_type m_paletteStamp{};
    bool m_light = false;
    bool m_polled = false;
  };

} // namespace mpdplayer
