#include "system/icon_resolver.hpp"

#include "core/log.h"

#include <gio/gio.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace mpdplayer {

  namespace {

    constexpr Logger kLog("icon-theme");
    namespace fs = std::filesystem;

    std::string trim(std::string_view text) {
      std::size_t begin = 0;
      while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
      }
      std::size_t end = text.size();
      while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
      }
      return std::string(text.substr(begin, end - begin));
    }

    std::string trimAndUnquote(std::string_view text) {
      std::string value = trim(text);
      if (value.size() >= 2 &&
          ((value.front() == '"' && value.back() == '"') || (value.front() == '\'' && value.back() == '\''))) {
        value = value.substr(1, value.size() - 2);
      }
      return trim(value);
    }

    void pushUnique(std::vector<std::string>& list, std::string value) {
      if (std::ranges::find(list, value) == list.end()) {
        list.push_back(std::move(value));
      }
    }

    std::vector<std::string> splitList(std::string_view text, char separator) {
      std::vector<std::string> parts;
      std::size_t start = 0;
      while (start <= text.size()) {
        const std::size_t next = text.find(separator, start);
        std::string part = trim(text.substr(start, next == std::string_view::npos ? std::string_view::npos
                                                                                  : next - start));
        if (!part.empty()) {
          parts.push_back(std::move(part));
        }
        if (next == std::string_view::npos) {
          break;
        }
        start = next + 1;
      }
      return parts;
    }

    // Minimal INI reader for index.theme / GTK settings files.
    struct IniFile {
      std::map<std::string, std::map<std::string, std::string>> sections;

      [[nodiscard]] std::optional<std::string> value(const std::string& section, const std::string& key) const {
        const auto sec = sections.find(section);
        if (sec == sections.end()) {
          return std::nullopt;
        }
        const auto entry = sec->second.find(key);
        if (entry == sec->second.end()) {
          return std::nullopt;
        }
        return entry->second;
      }
    };

    std::optional<IniFile> parseIni(const fs::path& path) {
      std::ifstream in(path);
      if (!in) {
        return std::nullopt;
      }
      IniFile file;
      std::string section;
      std::string line;
      while (std::getline(in, line)) {
        std::string text = trim(line);
        if (text.empty() || text.starts_with('#') || text.starts_with(';')) {
          continue;
        }
        if (text.starts_with('[') && text.ends_with(']')) {
          section = trim(std::string_view(text).substr(1, text.size() - 2));
          continue;
        }
        const std::size_t equal = text.find('=');
        if (equal == std::string::npos) {
          continue;
        }
        file.sections[section][trim(std::string_view(text).substr(0, equal))] =
            trim(std::string_view(text).substr(equal + 1));
      }
      return file;
    }

    bool pathIsDirectory(const std::string& path) {
      std::error_code ec;
      return fs::is_directory(fs::path(path), ec);
    }

    bool pathExists(const std::string& path) {
      std::error_code ec;
      return fs::is_regular_file(fs::path(path), ec);
    }

    int sizeFromDirName(std::string_view dirName) {
      int value = 0;
      for (const char c : dirName) {
        if (c < '0' || c > '9') {
          break;
        }
        value = value * 10 + (c - '0');
      }
      return value;
    }

    std::vector<std::string> xdgDataDirs() {
      std::vector<std::string> dirs;
      if (const char* dataHome = std::getenv("XDG_DATA_HOME"); dataHome != nullptr && dataHome[0] != '\0') {
        pushUnique(dirs, dataHome);
      } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        pushUnique(dirs, std::string(home) + "/.local/share");
      }
      if (const char* dataDirs = std::getenv("XDG_DATA_DIRS"); dataDirs != nullptr && dataDirs[0] != '\0') {
        for (auto& dir : splitList(dataDirs, ':')) {
          pushUnique(dirs, std::move(dir));
        }
      } else {
        pushUnique(dirs, "/usr/local/share");
        pushUnique(dirs, "/usr/share");
      }
      return dirs;
    }

    std::vector<std::string> iconBaseDirs(const std::vector<std::string>& dataDirs) {
      std::vector<std::string> roots;
      if (!dataDirs.empty()) {
        pushUnique(roots, dataDirs.front() + "/icons");
      }
      if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        pushUnique(roots, std::string(home) + "/.icons");
      }
      for (std::size_t i = dataDirs.empty() ? 0 : 1; i < dataDirs.size(); ++i) {
        pushUnique(roots, dataDirs[i] + "/icons");
      }
      return roots;
    }

    std::vector<std::string> pixmapDirs(const std::vector<std::string>& dataDirs) {
      std::vector<std::string> roots;
      for (const auto& dataDir : dataDirs) {
        pushUnique(roots, dataDir + "/pixmaps");
      }
      return roots;
    }

    fs::path gtkConfigRoot() {
      if (const char* config = std::getenv("XDG_CONFIG_HOME"); config != nullptr && *config != '\0') {
        return fs::path(config);
      }
      if (const char* home = std::getenv("HOME"); home != nullptr) {
        return fs::path(home) / ".config";
      }
      return {};
    }

    struct GSettingsDeleter {
      void operator()(GSettings* settings) const {
        if (settings != nullptr) {
          g_object_unref(settings);
        }
      }
    };

    std::optional<std::string> readGSettingsIconTheme() {
      GSettingsSchemaSource* source = g_settings_schema_source_get_default();
      GSettingsSchema* schema =
          source != nullptr ? g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", TRUE) : nullptr;
      if (schema == nullptr) {
        return std::nullopt;
      }
      std::unique_ptr<GSettings, GSettingsDeleter> settings(
          g_settings_schema_has_key(schema, "icon-theme") != FALSE ? g_settings_new_full(schema, nullptr, nullptr)
                                                                   : nullptr);
      g_settings_schema_unref(schema);
      if (!settings) {
        return std::nullopt;
      }
      gchar* raw = g_settings_get_string(settings.get(), "icon-theme");
      if (raw == nullptr) {
        return std::nullopt;
      }
      std::string value = trimAndUnquote(raw);
      g_free(raw);
      if (value.empty()) {
        return std::nullopt;
      }
      return value;
    }

    // Theme name candidates in priority order: GSettings, GTK3 ini, GTK4 ini.
    std::vector<std::string> themeCandidates() {
      std::vector<std::string> candidates;
      if (auto value = readGSettingsIconTheme(); value.has_value()) {
        candidates.emplace_back(std::move(*value));
      }
      const fs::path configRoot = gtkConfigRoot();
      if (!configRoot.empty()) {
        for (const char* cfg : {"gtk-3.0/settings.ini", "gtk-4.0/settings.ini"}) {
          const auto parsed = parseIni(configRoot / cfg);
          if (!parsed) {
            continue;
          }
          if (const auto value = parsed->value("Settings", "gtk-icon-theme-name"); value.has_value()) {
            if (std::string theme = trimAndUnquote(*value); !theme.empty()) {
              candidates.emplace_back(std::move(theme));
            }
          }
        }
      }
      return candidates;
    }

    struct DirEntry {
      std::string path;
      int size = 0;
      int maxSize = 0;
      int minSize = 0;
      int threshold = 2;
      std::string type = "Threshold";
      bool scalable = false;
    };

    // Parse one theme root's index.theme into dir entries + Inherits list.
    std::pair<std::vector<DirEntry>, std::vector<std::string>> parseIndexTheme(const std::string& themeRoot) {
      const auto parsed = parseIni(fs::path(themeRoot) / "index.theme");
      if (!parsed) {
        return {};
      }
      std::vector<std::string> dirNames;
      std::vector<std::string> inherits;
      std::map<std::string, DirEntry> dirMap;
      if (const auto directories = parsed->value("Icon Theme", "Directories")) {
        for (auto& name : splitList(*directories, ',')) {
          dirNames.push_back(name);
          dirMap[name].path = name;
        }
      }
      if (const auto inherited = parsed->value("Icon Theme", "Inherits")) {
        inherits = splitList(*inherited, ',');
      }
      const auto readInt = [&parsed](const std::string& section, const char* key, int fallback) {
        if (const auto value = parsed->value(section, key)) {
          try {
            return std::stoi(*value);
          } catch (const std::exception&) {
          }
        }
        return fallback;
      };
      for (const auto& name : dirNames) {
        auto& entry = dirMap[name];
        entry.size = readInt(name, "Size", 0);
        if (const auto type = parsed->value(name, "Type")) {
          entry.type = *type;
          entry.scalable = entry.type == "Scalable" || entry.type == "Threshold";
        }
        entry.maxSize = readInt(name, "MaxSize", 0);
        entry.minSize = readInt(name, "MinSize", entry.size);
        entry.threshold = std::max(0, readInt(name, "Threshold", 2));
      }
      std::stable_sort(dirNames.begin(), dirNames.end(), [&dirMap](const std::string& a, const std::string& b) {
        const auto& da = dirMap[a];
        const auto& db = dirMap[b];
        if (da.scalable != db.scalable) {
          return da.scalable > db.scalable;
        }
        if (da.maxSize != db.maxSize) {
          return da.maxSize > db.maxSize;
        }
        return da.size > db.size;
      });
      std::vector<DirEntry> sorted;
      sorted.reserve(dirNames.size());
      for (const auto& name : dirNames) {
        sorted.push_back(dirMap[name]);
      }
      return {std::move(sorted), std::move(inherits)};
    }

  } // namespace

  void IconResolver::buildThemeSearchPaths(const std::string& themeName, const std::vector<std::string>& baseDirs,
                                           std::set<std::string>& visited, std::vector<Dir>& searchDirs,
                                           std::unordered_set<std::string>& seenPaths) {
    if (visited.contains(themeName)) {
      return;
    }
    visited.insert(themeName);

    std::vector<std::string> roots;
    std::vector<DirEntry> dirs;
    std::vector<std::string> parents;
    for (const auto& base : baseDirs) {
      const std::string themeRoot = base + "/" + themeName;
      if (!pathIsDirectory(themeRoot)) {
        continue;
      }
      roots.push_back(themeRoot);
      if (dirs.empty()) {
        auto [parsedDirs, inherits] = parseIndexTheme(themeRoot);
        if (!parsedDirs.empty()) {
          dirs = std::move(parsedDirs);
          parents = std::move(inherits);
        }
      } else {
        if (auto [parsedDirs, inherits] = parseIndexTheme(themeRoot); !parsedDirs.empty()) {
          for (const auto& parent : inherits) {
            pushUnique(parents, parent);
          }
        }
      }
    }

    const auto pushDir = [&searchDirs, &seenPaths](Dir dir) {
      if (seenPaths.emplace(dir.path).second) {
        dir.exists = pathIsDirectory(dir.path);
        searchDirs.push_back(std::move(dir));
      }
    };

    // The first index.theme describes every root of this logical theme.
    for (const auto& themeRoot : roots) {
      if (dirs.empty()) {
        // No index.theme: fall back to common paths so the theme isn't skipped.
        for (const char* path :
             {"/scalable/apps/", "/512x512/apps/", "/256x256/apps/", "/128x128/apps/", "/64x64/apps/", "/48x48/apps/",
              "/32x32/apps/", "/"}) {
          const std::string_view name(path);
          Dir dir;
          dir.path = themeRoot + path;
          dir.size = sizeFromDirName(name);
          dir.minSize = dir.size;
          dir.maxSize = dir.size;
          dir.theme = themeName;
          pushDir(std::move(dir));
        }
      } else {
        for (const auto& entry : dirs) {
          int minSize = entry.size;
          int maxSize = entry.size;
          if (entry.type == "Threshold") {
            minSize = std::max(1, entry.size - entry.threshold);
            maxSize = entry.size + entry.threshold;
          } else if (entry.type == "Scalable") {
            minSize = entry.minSize;
            maxSize = entry.maxSize > 0 ? entry.maxSize : entry.size;
          }
          Dir dir;
          dir.path = themeRoot + "/" + entry.path + "/";
          dir.size = entry.size;
          dir.minSize = minSize;
          dir.maxSize = std::max(minSize, maxSize);
          dir.theme = themeName;
          pushDir(std::move(dir));
        }
      }
    }
    for (const auto& parent : parents) {
      buildThemeSearchPaths(parent, baseDirs, visited, searchDirs, seenPaths);
    }
  }

  IconResolver::IconResolver() { rebuild(); }

  std::string IconResolver::activeThemeName() {
    for (const auto& candidate : themeCandidates()) {
      return candidate;
    }
    return "hicolor";
  }

  void IconResolver::rebuild() {
    const std::vector<std::string> dataDirs = xdgDataDirs();
    m_baseDirs = iconBaseDirs(dataDirs);
    m_pixmapDirs = pixmapDirs(dataDirs);
    m_searchDirs.clear();

    std::set<std::string> visited;
    std::unordered_set<std::string> seenPaths;
    for (const auto& candidate : themeCandidates()) {
      bool exists = false;
      for (const auto& base : m_baseDirs) {
        if (pathIsDirectory(base + "/" + candidate)) {
          exists = true;
          break;
        }
      }
      if (exists) {
        buildThemeSearchPaths(candidate, m_baseDirs, visited, m_searchDirs, seenPaths);
        break;
      }
    }
    // hicolor is the mandatory base theme; Adwaita follows (Luciole order).
    buildThemeSearchPaths("hicolor", m_baseDirs, visited, m_searchDirs, seenPaths);
    buildThemeSearchPaths("Adwaita", m_baseDirs, visited, m_searchDirs, seenPaths);
    kLog.debug("icon theme plan: {} dirs, active '{}'", m_searchDirs.size(), activeThemeName());
  }

  const std::string& IconResolver::resolve(const std::string& iconName, int targetSize) {
    const std::string key = iconName + "@" + std::to_string(targetSize);
    if (const auto it = m_cache.find(key); it != m_cache.end()) {
      return it->second;
    }
    if (m_missing.contains(key)) {
      return m_empty;
    }
    std::string found = findIcon(iconName, targetSize);
    if (found.empty()) {
      m_missing.insert(key);
      return m_empty;
    }
    const auto [it, inserted] = m_cache.emplace(key, std::move(found));
    return it->second;
  }

  std::string IconResolver::findIcon(const std::string& name, int targetSize) const {
    if (!name.empty() && name.front() == '/') {
      return pathExists(name) ? name : std::string{};
    }
    if (targetSize <= 0) {
      for (const auto& dir : m_searchDirs) {
        if (!dir.exists) {
          continue;
        }
        for (const char* ext : {".svg", ".png"}) {
          std::string path = dir.path + name + ext;
          if (pathExists(path)) {
            return path;
          }
        }
      }
    } else {
      // Inheritance order wins: score within the first theme that has the
      // icon, then stop. Range match first, then prefer downscaling over
      // enlargement, then closest nominal size, then SVG over PNG.
      std::string best;
      std::string_view theme;
      using Score = std::tuple<bool, bool, std::int64_t, std::int64_t, bool>;
      std::optional<Score> bestScore;
      for (const auto& dir : m_searchDirs) {
        if (dir.theme != theme) {
          if (!best.empty()) {
            return best;
          }
          theme = dir.theme;
        }
        if (!dir.exists) {
          continue;
        }
        const std::int64_t minimum = dir.minSize > 0 ? dir.minSize : dir.size;
        const std::int64_t maximum = dir.maxSize > 0 ? dir.maxSize : dir.size;
        const bool matches = minimum > 0 && targetSize >= minimum && targetSize <= maximum;
        const auto distance = dir.size <= 0 ? std::numeric_limits<std::int64_t>::max()
            : targetSize < minimum          ? minimum - targetSize
            : targetSize > maximum          ? targetSize - maximum
                                            : 0;
        const auto nominalDistance = std::abs(static_cast<std::int64_t>(dir.size) - targetSize);
        for (const char* extension : {".svg", ".png"}) {
          const Score score{!matches, maximum < targetSize, distance, nominalDistance,
                            std::string_view(extension) == ".png"};
          if (bestScore && score >= *bestScore) {
            continue;
          }
          std::string path = dir.path + name + extension;
          if (pathExists(path)) {
            best = std::move(path);
            bestScore = score;
          }
        }
      }
      if (!best.empty()) {
        return best;
      }
    }
    for (const auto& dir : m_baseDirs) {
      for (const char* ext : {".svg", ".png"}) {
        std::string path = dir + "/" + name + ext;
        if (pathExists(path)) {
          return path;
        }
      }
    }
    for (const auto& dir : m_pixmapDirs) {
      for (const char* ext : {".svg", ".png"}) {
        std::string path = dir + "/" + name + ext;
        if (pathExists(path)) {
          return path;
        }
      }
    }
    return {};
  }

} // namespace mpdplayer
