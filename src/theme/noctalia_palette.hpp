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
  // whenever either changes. Community/custom sources load their
  // palette file; builtin sources resolve through the ported builtin
  // token tables (upstream src/theme/builtin_palettes.cpp). Wallpaper
  // sources and unreadable/unusable palette files fall back to a
  // built-in palette for the resolved light/dark mode, so the app
  // follows mode switches instead of freezing on a stale palette
  // (or starting from the lib's all-black default).
  class NoctaliaPaletteWatcher {
  public:
    // UI thread only. Returns true when a different palette was applied.
    bool poll();

  private:
    void resolve();
    bool loadAndApply();
    bool applyFallback();

    std::filesystem::path m_settingsPath;
    std::filesystem::path m_palettePath;
    std::string m_builtinName;
    std::filesystem::file_time_type m_settingsStamp{};
    std::filesystem::file_time_type m_paletteStamp{};
    bool m_light = false;
    bool m_polled = false;
  };

} // namespace mpdplayer
