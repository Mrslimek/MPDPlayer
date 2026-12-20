#include "theme/noctalia_palette.hpp"

#include "core/log.h"

#include <array>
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
      std::string builtin;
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
        } else if (key == "builtin") {
          settings.builtin = value;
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

    // Built-in palette tokens ported from noctalia-dev/noctalia
    // (src/theme/builtin_palettes.cpp, MIT): the 15 FixedPalette
    // tokens per mode, in kBuiltinTokenRoles order. Terminal colors
    // from upstream are omitted (Sirinia has no terminal palette).
    struct BuiltinPaletteTokens {
      const char* name;
      std::array<const char*, 15> dark;
      std::array<const char*, 15> light;
    };
    constexpr std::array<ColorRole, 15> kBuiltinTokenRoles = {
        ColorRole::Primary, ColorRole::OnPrimary, ColorRole::Secondary, ColorRole::OnSecondary, ColorRole::Tertiary, ColorRole::OnTertiary, ColorRole::Error, ColorRole::OnError, ColorRole::Surface, ColorRole::OnSurface, ColorRole::SurfaceContainer, ColorRole::OnSurfaceVariant, ColorRole::OutlineVariant, ColorRole::Hover, ColorRole::OnHover};
    constexpr std::array<BuiltinPaletteTokens, 10> kBuiltinPalettes = {{
        {"Ayu", {"#E6B450", "#0B0E14", "#AAD94C", "#0B0E14", "#39BAE6", "#0B0E14", "#D95757", "#0B0E14", "#0B0E14", "#D1D1C7", "#1e222a", "#8E959E", "#565B66", "#39BAE6", "#0B0E14"}, {"#FF8F40", "#F8F9FA", "#86B300", "#F8F9FA", "#55B4D4", "#F8F9FA", "#E65050", "#F8F9FA", "#F8F9FA", "#42474C", "#E4E6E9", "#6E757C", "#8A9199", "#55B4D4", "#F8F9FA"}},
        {"Catppuccin", {"#cba6f7", "#11111b", "#fab387", "#11111b", "#94e2d5", "#11111b", "#f38ba8", "#11111b", "#1e1e2e", "#cdd6f4", "#313244", "#a3b4eb", "#4c4f69", "#94e2d5", "#11111b"}, {"#8839ef", "#eff1f5", "#fe640b", "#eff1f5", "#40a02b", "#eff1f5", "#d20f39", "#dce0e8", "#eff1f5", "#4c4f69", "#ccd0da", "#6c6f85", "#a5adcb", "#40a02b", "#eff1f5"}},
        {"Dracula", {"#bd93f9", "#282A36", "#ff79c6", "#4e1d32", "#8be9fd", "#003543", "#FF5555", "#282A36", "#282A36", "#F8F8F2", "#44475A", "#d6d8e0", "#5a5e77", "#8be9fd", "#003543"}, {"#8332f4", "#ffffff", "#ff1399", "#ffffff", "#0398b9", "#ffffff", "#FF5555", "#282A36", "#f8f8f2", "#282a36", "#e6e6ea", "#44475a", "#cacad3", "#0398b9", "#ffffff"}},
        {"Eldritch", {"#37f499", "#171928", "#04d1f9", "#171928", "#a48cf2", "#171928", "#f16c75", "#171928", "#212337", "#ebfafa", "#292e42", "#ABB4DA", "#3b4261", "#a48cf2", "#171928"}, {"#fb5bb6", "#1e2029", "#0ad6ff", "#1e2029", "#8a69f7", "#1e2029", "#fb5b66", "#1e2029", "#f0f3f4", "#1e2029", "#d5d9db", "#1e2029", "#c9cbcd", "#8a69f7", "#1e2029"}},
        {"Gruvbox", {"#b8bb26", "#282828", "#fabd2F", "#282828", "#83a598", "#282828", "#fb4934", "#282828", "#282828", "#fbf1c7", "#3c3836", "#ebdbb2", "#57514e", "#83a598", "#282828"}, {"#98971a", "#fbf1c7", "#d79921", "#fbf1c7", "#458588", "#fbf1c7", "#cc241d", "#fbf1c7", "#fbf1c7", "#3c3836", "#ebdbb2", "#7c6f64", "#bdae93", "#458588", "#fbf1c7"}},
        {"Kanagawa", {"#76946a", "#1f1f28", "#c0a36e", "#1f1f28", "#7e9cd8", "#1f1f28", "#c34043", "#1f1f28", "#1f1f28", "#c8c093", "#2a2a37", "#717c7c", "#363646", "#7e9cd8", "#1f1f28"}, {"#6f894e", "#f2ecbc", "#77713F", "#f2ecbc", "#4d699b", "#f2ecbc", "#c84053", "#f2ecbc", "#f2ecbc", "#545464", "#e5ddb0", "#8a8980", "#cfc49c", "#4d699b", "#f2ecbc"}},
        {"Noctalia", {"#f7e9a8", "#302c1e", "#b3b8ed", "#252740", "#a0ddc0", "#1d3029", "#ed8296", "#3b2029", "#15162e", "#ece9f4", "#20213d", "#a5a7c6", "#3e4166", "#a0ddc0", "#1d3029"}, {"#5058b1", "#f0eff7", "#555e88", "#f0eff7", "#3b4168", "#fff0bd", "#a53c59", "#f0eff7", "#dcddea", "#292b45", "#cfd2e4", "#414765", "#a4aac9", "#3b4168", "#fff0bd"}},
        {"Nord", {"#8fbcbb", "#2e3440", "#88c0d0", "#2e3440", "#5e81ac", "#2e3440", "#bf616a", "#2e3440", "#2e3440", "#eceff4", "#3b4252", "#d8dee9", "#505a70", "#5e81ac", "#2e3440"}, {"#5e81ac", "#eceff4", "#64adc2", "#eceff4", "#6fa9a8", "#eceff4", "#bf616a", "#eceff4", "#eceff4", "#2e3440", "#e5e9f0", "#4c566a", "#c5cedd", "#6fa9a8", "#eceff4"}},
        {"Rosé Pine", {"#ebbcba", "#191724", "#9ccfd8", "#191724", "#31748F", "#e0def4", "#eb6f92", "#191724", "#191724", "#e0def4", "#26233a", "#908caa", "#403d52", "#524f67", "#e0def4"}, {"#d7827e", "#faf4ed", "#56949F", "#faf4ed", "#286983", "#faf4ed", "#b4637a", "#faf4ed", "#fffaf3", "#575279", "#f2e9e1", "#797593", "#dfdad9", "#cecacd", "#575279"}},
        {"Tokyo-Night", {"#7aa2f7", "#16161e", "#bb9af7", "#16161e", "#9ece6a", "#16161e", "#f7768e", "#16161e", "#1a1b26", "#c0caf5", "#24283b", "#9aa5ce", "#353D57", "#9ece6a", "#16161e"}, {"#2e7de9", "#e1e2e7", "#9854f1", "#e1e2e7", "#587539", "#e1e2e7", "#f52a65", "#e1e2e7", "#e1e2e7", "#3760bf", "#d0d5e3", "#6172b0", "#b4b5b9", "#587539", "#e1e2e7"}},
    }};

    Palette expandPaletteColors(const std::unordered_map<ColorRole, Color>& colors, bool light) {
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

    std::optional<Palette> builtinPalette(const std::string& name, bool light) {
      const auto folded = [](std::string text) {
        for (char& c : text) {
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        return text;
      };
      for (const auto& entry : kBuiltinPalettes) {
        if (folded(name) != folded(entry.name)) {
          continue;
        }
        const auto& tokens = light ? entry.light : entry.dark;
        std::unordered_map<ColorRole, Color> colors;
        for (std::size_t i = 0; i < tokens.size(); ++i) {
          Color color{};
          if (tryParseHexColor(tokens[i], color)) {
            colors[kBuiltinTokenRoles[i]] = color;
          }
        }
        if (!colors.contains(ColorRole::Primary) || !colors.contains(ColorRole::Surface)) {
          return std::nullopt;
        }
        return expandPaletteColors(colors, light);
      }
      return std::nullopt;
    }

    // Built-in fallback used when the shell theme has no palette file
    // (builtin/wallpaper sources, missing or unusable file, or no
    // Noctalia settings at all): Material baseline tokens, so the app
    // still follows the resolved light/dark mode instead of freezing on
    // a stale palette or starting from the lib's all-black default.
    Palette fallbackPalette(bool light) {
      const auto hex = [](const char* text) {
        Color color{};
        tryParseHexColor(text, color);
        return color;
      };
      Palette palette{};
      if (light) {
        palette.primary = hex("#6750A4");
        palette.onPrimary = hex("#FFFFFF");
        palette.primaryContainer = hex("#EADDFF");
        palette.onPrimaryContainer = hex("#21005D");
        palette.secondary = hex("#625B71");
        palette.onSecondary = hex("#FFFFFF");
        palette.secondaryContainer = hex("#E8DEF8");
        palette.onSecondaryContainer = hex("#1D192B");
        palette.tertiary = hex("#7D5260");
        palette.onTertiary = hex("#FFFFFF");
        palette.tertiaryContainer = hex("#FFD8E4");
        palette.onTertiaryContainer = hex("#31111D");
        palette.error = hex("#B3261E");
        palette.onError = hex("#FFFFFF");
        palette.errorContainer = hex("#F9DEDC");
        palette.onErrorContainer = hex("#93000A");
        palette.surface = hex("#FEF7FF");
        palette.onSurface = hex("#1D1B20");
        palette.onSurfaceVariant = hex("#49454F");
        palette.surfaceContainerLow = hex("#F7F2FA");
        palette.surfaceContainer = hex("#F3EDF7");
        palette.surfaceContainerHigh = hex("#ECE6F0");
        palette.surfaceContainerHighest = hex("#E6E0E9");
        palette.outlineVariant = hex("#CAC4D0");
        palette.shadow = hex("#000000");
        palette.scrim = hex("#000000");
        palette.hover = palette.surfaceContainerHigh;
        palette.onHover = palette.onSurface;
      } else {
        palette.primary = hex("#D0BCFF");
        palette.onPrimary = hex("#381E72");
        palette.primaryContainer = hex("#4F378B");
        palette.onPrimaryContainer = hex("#EADDFF");
        palette.secondary = hex("#CCC2DC");
        palette.onSecondary = hex("#332D41");
        palette.secondaryContainer = hex("#4A4458");
        palette.onSecondaryContainer = hex("#E8DEF8");
        palette.tertiary = hex("#EFB8C8");
        palette.onTertiary = hex("#633B48");
        palette.tertiaryContainer = hex("#633B48");
        palette.onTertiaryContainer = hex("#FFD8E4");
        palette.error = hex("#F2B8B5");
        palette.onError = hex("#601410");
        palette.errorContainer = hex("#8C1D18");
        palette.onErrorContainer = hex("#F9DEDC");
        palette.surface = hex("#141218");
        palette.onSurface = hex("#E6E1E5");
        palette.onSurfaceVariant = hex("#CAC4D0");
        palette.surfaceContainerLow = hex("#1D1B20");
        palette.surfaceContainer = hex("#211F26");
        palette.surfaceContainerHigh = hex("#2B2930");
        palette.surfaceContainerHighest = hex("#36343B");
        palette.outlineVariant = hex("#49454F");
        palette.shadow = hex("#000000");
        palette.scrim = hex("#000000");
        palette.hover = palette.surfaceContainerHigh;
        palette.onHover = palette.onSurface;
      }
      return palette;
    }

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

    return expandPaletteColors(colors, light);
  }

  void NoctaliaPaletteWatcher::resolve() {
    m_palettePath.clear();
    m_builtinName.clear();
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
    } else if (settings.source == "builtin" && !settings.builtin.empty()) {
      m_builtinName = settings.builtin;
    }
    // wallpaper sources have no palette file: keep the fallback.
  }

  bool NoctaliaPaletteWatcher::applyFallback() {
    const Palette fallback = fallbackPalette(m_light);
    setResolvedThemeLight(m_light);
    if (fallback == palette) {
      return false;
    }
    setPalette(fallback);
    kLog.info("applied fallback palette ({})", m_light ? "light" : "dark");
    return true;
  }

  bool NoctaliaPaletteWatcher::loadAndApply() {
    if (m_palettePath.empty()) {
      if (const auto builtin = builtinPalette(m_builtinName, m_light)) {
        setResolvedThemeLight(m_light);
        if (*builtin == palette) {
          return false;
        }
        setPalette(*builtin);
        kLog.info("applied builtin palette {} ({})", m_builtinName, m_light ? "light" : "dark");
        return true;
      }
      return applyFallback();
    }
    const auto text = readFile(m_palettePath);
    if (!text.has_value()) {
      return applyFallback();
    }
    const auto parsed = parseNoctaliaPalette(*text, m_light);
    if (!parsed.has_value()) {
      kLog.warn("ignoring unusable Noctalia palette {}", m_palettePath.string());
      return applyFallback();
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
