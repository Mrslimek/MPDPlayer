#include "theme/noctalia_palette.hpp"

#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mpdplayer {

  namespace {
    constexpr Logger kLog("theme");

    std::string trim(std::string_view text) {
      const std::size_t begin = text.find_first_not_of(" \t\r\n");
      if (begin == std::string_view::npos) {
        return {};
      }
      const std::size_t end = text.find_last_not_of(" \t\r\n");
      return std::string(text.substr(begin, end - begin + 1));
    }

    std::filesystem::path homeDir() {
      const char* home = std::getenv("HOME");
      return home != nullptr && home[0] != '\0' ? std::filesystem::path(home) : std::filesystem::path{};
    }

    std::string envValue(const char* name) {
      const char* value = std::getenv(name);
      return value != nullptr && value[0] != '\0' ? value : std::string{};
    }

    std::filesystem::path configNoctaliaDir() {
      if (const std::string base = envValue("NOCTALIA_CONFIG_HOME"); !base.empty()) {
        return std::filesystem::path(base) / "noctalia";
      }
      if (const std::string base = envValue("XDG_CONFIG_HOME"); !base.empty()) {
        return std::filesystem::path(base) / "noctalia";
      }
      const auto home = homeDir();
      return home.empty() ? std::filesystem::path{} : home / ".config" / "noctalia";
    }

    std::filesystem::path stateNoctaliaDir() {
      if (const std::string base = envValue("NOCTALIA_STATE_HOME"); !base.empty()) {
        return std::filesystem::path(base) / "noctalia";
      }
      if (const std::string base = envValue("XDG_STATE_HOME"); !base.empty()) {
        return std::filesystem::path(base) / "noctalia";
      }
      const auto home = homeDir();
      return home.empty() ? std::filesystem::path{} : home / ".local" / "state" / "noctalia";
    }

    std::filesystem::file_time_type stampOf(const std::filesystem::path& path) {
      if (path.empty()) {
        return {};
      }
      std::error_code ec;
      const auto stamp = std::filesystem::last_write_time(path, ec);
      return ec ? std::filesystem::file_time_type{} : stamp;
    }

    std::optional<std::string> readFile(const std::filesystem::path& path) {
      std::ifstream in(path, std::ios::binary);
      if (!in) {
        return std::nullopt;
      }
      std::ostringstream buffer;
      buffer << in.rdbuf();
      return buffer.str();
    }

    std::string percentEncode(std::string_view name) {
      static constexpr char kHex[] = "0123456789ABCDEF";
      std::string out;
      out.reserve(name.size());
      for (const unsigned char c : name) {
        const bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
            c == '_' || c == '-' || c == '~' || c == '%';
        // '%' stays so already-encoded names (Ayu%20Red) pass through.
        if (keep) {
          out.push_back(static_cast<char>(c));
        } else {
          out.push_back('%');
          out.push_back(kHex[(c >> 4) & 0xF]);
          out.push_back(kHex[c & 0xF]);
        }
      }
      return out;
    }

    std::string withJsonSuffix(const std::string& name) {
      return name.ends_with(".json") ? name : name + ".json";
    }

    struct ThemeSettings {
      std::string source;
      std::string mode;
      std::string communityPalette;
      std::string customPalette;
    };

    ThemeSettings parseThemeSettings(const std::string& toml) {
      ThemeSettings settings;
      bool inTheme = false;
      std::istringstream lines(toml);
      std::string line;
      while (std::getline(lines, line)) {
        const std::string trimmed = trim(line);
        if (trimmed.starts_with('[')) {
          const std::size_t close = trimmed.find(']');
          inTheme = close != std::string::npos && trim(std::string_view(trimmed).substr(1, close - 1)) == "theme";
          continue;
        }
        if (!inTheme) {
          continue;
        }
        const std::size_t eq = trimmed.find('=');
        if (eq == std::string::npos) {
          continue;
        }
        const std::string key = trim(std::string_view(trimmed).substr(0, eq));
        std::string value = trim(std::string_view(trimmed).substr(eq + 1));
        if (value.starts_with('"')) {
          const std::size_t endQuote = value.find('"', 1);
          value = endQuote == std::string::npos ? value.substr(1) : value.substr(1, endQuote - 1);
        }
        if (key == "source") {
          settings.source = value;
        } else if (key == "mode") {
          settings.mode = value;
        } else if (key == "community_palette") {
          settings.communityPalette = value;
        } else if (key == "custom_palette") {
          settings.customPalette = value;
        }
      }
      return settings;
    }

    // Extracts the {...} object following "name": in a JSON document.
    std::optional<std::string> extractObjectField(std::string_view json, const std::string& name) {
      const std::string needle = "\"" + name + "\"";
      const std::size_t keyPos = json.find(needle);
      if (keyPos == std::string_view::npos) {
        return std::nullopt;
      }
      const std::size_t open = json.find('{', keyPos + needle.size());
      if (open == std::string_view::npos) {
        return std::nullopt;
      }
      int depth = 0;
      bool inString = false;
      bool escaped = false;
      for (std::size_t i = open; i < json.size(); ++i) {
        const char c = json[i];
        if (inString) {
          if (escaped) {
            escaped = false;
          } else if (c == '\\') {
            escaped = true;
          } else if (c == '"') {
            inString = false;
          }
          continue;
        }
        if (c == '"') {
          inString = true;
        } else if (c == '{') {
          ++depth;
        } else if (c == '}' && --depth == 0) {
          return std::string(json.substr(open, i - open + 1));
        }
      }
      return std::nullopt;
    }

    // Collects flat "key": "value" string pairs from a JSON object.
    std::vector<std::pair<std::string, std::string>> jsonStringPairs(std::string_view obj) {
      std::vector<std::pair<std::string, std::string>> pairs;
      std::size_t i = 0;
      const auto readString = [&obj](std::size_t pos, std::string& out, std::size_t& after) {
        if (pos >= obj.size() || obj[pos] != '"') {
          return false;
        }
        out.clear();
        ++pos;
        while (pos < obj.size()) {
          const char c = obj[pos];
          if (c == '\\' && pos + 1 < obj.size()) {
            out.push_back(obj[pos + 1]);
            pos += 2;
            continue;
          }
          if (c == '"') {
            after = pos + 1;
            return true;
          }
          out.push_back(c);
          ++pos;
        }
        return false;
      };
      std::string key;
      std::string value;
      std::size_t after = 0;
      while (i < obj.size()) {
        const std::size_t quote = obj.find('"', i);
        if (quote == std::string_view::npos || !readString(quote, key, after)) {
          break;
        }
        std::size_t colon = obj.find(':', after);
        if (colon == std::string_view::npos) {
          break;
        }
        ++colon;
        while (colon < obj.size() && std::isspace(static_cast<unsigned char>(obj[colon])) != 0) {
          ++colon;
        }
        if (colon < obj.size() && obj[colon] == '"' && readString(colon, value, after)) {
          pairs.emplace_back(key, value);
          i = after;
        } else {
          i = after;
        }
      }
      return pairs;
    }

    std::optional<int> jsonVersion(std::string_view json) {
      const std::string needle = "\"version\"";
      const std::size_t keyPos = json.find(needle);
      if (keyPos == std::string_view::npos) {
        return 1;
      }
      const std::size_t colon = json.find(':', keyPos + needle.size());
      if (colon == std::string_view::npos) {
        return std::nullopt;
      }
      std::size_t pos = colon + 1;
      while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos])) != 0) {
        ++pos;
      }
      int value = 0;
      const auto* begin = json.data() + pos;
      const auto* end = json.data() + json.size();
      const auto [ptr, ec] = std::from_chars(begin, end, value);
      return ec == std::errc{} && ptr != begin ? std::optional<int>(value) : std::nullopt;
    }

    float contrastRatio(const Color& a, const Color& b) {
      const float la = relativeLuminance(a);
      const float lb = relativeLuminance(b);
      return (std::max(la, lb) + 0.05F) / (std::min(la, lb) + 0.05F);
    }

    // Mirrors the shell's ensureContrast: nudge lightness away from the
    // background until the pair reaches minRatio.
    Color ensureContrast(Color fg, const Color& bg, float minRatio) {
      if (contrastRatio(fg, bg) >= minRatio) {
        return fg;
      }
      float h = 0.0F;
      float s = 0.0F;
      float l = 0.0F;
      rgbToHsl(fg, h, s, l);
      const float step = relativeLuminance(bg) > 0.35F ? -0.01F : 0.01F;
      for (int i = 0; i < 100; ++i) {
        l = std::clamp(l + step, 0.0F, 1.0F);
        const Color candidate = hsl(h, s, l, fg.a);
        if (contrastRatio(candidate, bg) >= minRatio) {
          return candidate;
        }
        if (l <= 0.0F || l >= 1.0F) {
          break;
        }
      }
      const Color black{0.0F, 0.0F, 0.0F, fg.a};
      const Color white{1.0F, 1.0F, 1.0F, fg.a};
      return contrastRatio(black, bg) >= contrastRatio(white, bg) ? black : white;
    }

    Color shiftedLightness(const Color& color, float delta, float lightFloor, float darkCeil, bool light) {
      float h = 0.0F;
      float s = 0.0F;
      float l = 0.0F;
      rgbToHsl(color, h, s, l);
      const float shifted = light ? std::max(l - delta, lightFloor) : std::min(l + delta, darkCeil);
      return hsl(h, s, shifted, color.a);
    }

    // Format v1 keys (m-prefixed camelCase) mapped to v2 role tokens.
    const std::pair<const char*, const char*> kV1Keys[] = {
        {"mPrimary", "primary"},           {"mOnPrimary", "on_primary"},
        {"mSecondary", "secondary"},       {"mOnSecondary", "on_secondary"},
        {"mTertiary", "tertiary"},         {"mOnTertiary", "on_tertiary"},
        {"mError", "error"},               {"mOnError", "on_error"},
        {"mSurface", "surface"},           {"mOnSurface", "on_surface"},
        {"mSurfaceVariant", "surface_container"},
        {"mOnSurfaceVariant", "on_surface_variant"},
        {"mOutline", "outline_variant"},   {"mShadow", "shadow"},
        {"mHover", "hover"},               {"mOnHover", "on_hover"},
    };

  } // namespace

  std::optional<Palette> parseNoctaliaPalette(std::string_view json, bool light) {
    const auto version = jsonVersion(json);
    if (!version.has_value() || *version < 1 || *version > 2) {
      return std::nullopt;
    }
    const auto darkObj = extractObjectField(json, "dark");
    const auto lightObj = extractObjectField(json, "light");
    const bool hasModes = darkObj.has_value() || lightObj.has_value();
    std::string modeText;
    if (light) {
      if (lightObj.has_value()) {
        modeText = *lightObj;
      } else if (hasModes) {
        return std::nullopt;
      } else {
        modeText = std::string(json);
      }
    } else {
      if (darkObj.has_value()) {
        modeText = *darkObj;
      } else if (hasModes) {
        return std::nullopt;
      } else {
        modeText = std::string(json);
      }
    }

    std::unordered_map<ColorRole, Color> colors;
    for (const auto& [key, value] : jsonStringPairs(modeText)) {
      std::optional<ColorRole> role;
      if (*version == 1) {
        for (const auto& [v1Key, token] : kV1Keys) {
          if (key == v1Key) {
            role = colorRoleFromToken(token);
            break;
          }
        }
      } else {
        role = colorRoleFromToken(key);
      }
      if (!role.has_value()) {
        continue;
      }
      Color color;
      if (tryParseHexColor(value, color)) {
        colors[*role] = color;
      }
    }
    if (!colors.contains(ColorRole::Primary) || !colors.contains(ColorRole::Surface)) {
      return std::nullopt;
    }

    Palette palette{};
    const auto direct = [&colors](ColorRole role) {
      const auto it = colors.find(role);
      return it == colors.end() ? clearColor() : it->second;
    };
    palette.primary = direct(ColorRole::Primary);
    palette.onPrimary = direct(ColorRole::OnPrimary);
    palette.secondary = direct(ColorRole::Secondary);
    palette.onSecondary = direct(ColorRole::OnSecondary);
    palette.tertiary = direct(ColorRole::Tertiary);
    palette.onTertiary = direct(ColorRole::OnTertiary);
    palette.error = direct(ColorRole::Error);
    palette.onError = direct(ColorRole::OnError);
    palette.surface = direct(ColorRole::Surface);
    palette.onSurface = direct(ColorRole::OnSurface);
    palette.onSurfaceVariant = direct(ColorRole::OnSurfaceVariant);
    palette.surfaceContainer = direct(ColorRole::SurfaceContainer);
    palette.outlineVariant = direct(ColorRole::OutlineVariant);
    palette.shadow = direct(ColorRole::Shadow);
    palette.hover = direct(ColorRole::Hover);
    palette.onHover = direct(ColorRole::OnHover);

    // Derivation mirrors the shell's expandFixedPaletteMode: containers
    // are the accent mixed into the surface, surface ramp steps by
    // lightness. Roles present in the file always win.
    const auto derivedOr = [&colors](ColorRole role, const Color& derived) {
      const auto it = colors.find(role);
      return it == colors.end() ? derived : it->second;
    };
    const auto makeContainer = [&palette](const Color& accent) {
      return lerpColor(palette.surface, accent, 0.30F);
    };
    palette.primaryContainer = derivedOr(ColorRole::PrimaryContainer, makeContainer(palette.primary));
    palette.secondaryContainer = derivedOr(ColorRole::SecondaryContainer, makeContainer(palette.secondary));
    palette.tertiaryContainer = derivedOr(ColorRole::TertiaryContainer, makeContainer(palette.tertiary));
    palette.errorContainer = derivedOr(ColorRole::ErrorContainer, makeContainer(palette.error));
    palette.onPrimaryContainer =
        derivedOr(ColorRole::OnPrimaryContainer, ensureContrast(palette.primary, palette.primaryContainer, 4.5F));
    palette.onSecondaryContainer = derivedOr(ColorRole::OnSecondaryContainer,
                                             ensureContrast(palette.secondary, palette.secondaryContainer, 4.5F));
    palette.onTertiaryContainer =
        derivedOr(ColorRole::OnTertiaryContainer, ensureContrast(palette.tertiary, palette.tertiaryContainer, 4.5F));
    palette.onErrorContainer =
        derivedOr(ColorRole::OnErrorContainer, ensureContrast(palette.error, palette.errorContainer, 4.5F));
    palette.surfaceContainerLow = derivedOr(ColorRole::SurfaceContainerLow,
                                            lerpColor(palette.surface, palette.surfaceContainer, 0.5F));
    palette.surfaceContainerHigh = derivedOr(
        ColorRole::SurfaceContainerHigh, shiftedLightness(palette.surfaceContainer, 0.04F, 0.60F, 0.40F, light));
    palette.surfaceContainerHighest = derivedOr(
        ColorRole::SurfaceContainerHighest,
        shiftedLightness(palette.surfaceContainer, 0.08F, 0.55F, 0.45F, light));
    palette.scrim = derivedOr(ColorRole::Scrim, Color{0.0F, 0.0F, 0.0F, 1.0F});
    return palette;
  }

  void NoctaliaPaletteWatcher::resolve() {
    m_palettePath.clear();
    const auto text = readFile(m_settingsPath);
    if (!text.has_value()) {
      m_light = false;
      return;
    }
    const ThemeSettings settings = parseThemeSettings(*text);
    m_light = settings.mode == "light";
    if (settings.source == "custom" && !settings.customPalette.empty()) {
      m_palettePath = configNoctaliaDir() / "palettes" / withJsonSuffix(settings.customPalette);
    } else if (settings.source == "community" && !settings.communityPalette.empty()) {
      const auto dir = stateNoctaliaDir() / "community-palettes";
      const auto encoded = dir / withJsonSuffix(percentEncode(settings.communityPalette));
      std::error_code ec;
      m_palettePath = std::filesystem::is_regular_file(encoded, ec) ? encoded
                                                                    : dir / withJsonSuffix(settings.communityPalette);
    }
    // builtin / wallpaper sources have no palette file: keep the fallback.
  }

  bool NoctaliaPaletteWatcher::loadAndApply() {
    if (m_palettePath.empty()) {
      return false;
    }
    const auto text = readFile(m_palettePath);
    if (!text.has_value()) {
      return false;
    }
    const auto parsed = parseNoctaliaPalette(*text, m_light);
    if (!parsed.has_value()) {
      kLog.warn("ignoring unusable Noctalia palette {}", m_palettePath.string());
      return false;
    }
    setResolvedThemeLight(m_light);
    if (*parsed == palette) {
      return false;
    }
    setPalette(*parsed);
    kLog.info("applied Noctalia palette {} ({})", m_palettePath.string(), m_light ? "light" : "dark");
    return true;
  }

  bool NoctaliaPaletteWatcher::poll() {
    if (m_settingsPath.empty()) {
      m_settingsPath = stateNoctaliaDir() / "settings.toml";
    }
    bool changed = false;
    const auto settingsStamp = stampOf(m_settingsPath);
    if (!m_polled || settingsStamp != m_settingsStamp) {
      m_settingsStamp = settingsStamp;
      resolve();
      changed = loadAndApply();
      m_paletteStamp = stampOf(m_palettePath);
    } else if (!m_palettePath.empty()) {
      const auto paletteStamp = stampOf(m_palettePath);
      if (paletteStamp != m_paletteStamp) {
        m_paletteStamp = paletteStamp;
        changed = loadAndApply();
      }
    }
    m_polled = true;
    return changed;
  }

} // namespace mpdplayer
