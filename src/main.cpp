#include "app/application.hpp"
#include "core/application_identity.h"
#include "core/files/resource_paths.h"
#include "core/log.h"
#include "core/ui_strings.h"
#include "render/codecs/codecs.h"
#include "render/core/color.h"
#include "ui/palette.h"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <system_error>

namespace {

  Palette darkPalette() {
    Palette palette;
    palette.primary = rgbHex(0xE6B450);
    palette.onPrimary = rgbHex(0x0B0E14);
    palette.primaryContainer = rgbHex(0x4A3A1F);
    palette.onPrimaryContainer = rgbHex(0xF5D9A0);
    palette.secondary = rgbHex(0xAAD94C);
    palette.onSecondary = rgbHex(0x0B0E14);
    palette.secondaryContainer = rgbHex(0x2E3B22);
    palette.onSecondaryContainer = rgbHex(0xD3F0A0);
    palette.tertiary = rgbHex(0x39BAE6);
    palette.onTertiary = rgbHex(0x0B0E14);
    palette.tertiaryContainer = rgbHex(0x1E3742);
    palette.onTertiaryContainer = rgbHex(0xBDE9FF);
    palette.error = rgbHex(0xE06565);
    palette.onError = rgbHex(0x140B0B);
    palette.errorContainer = rgbHex(0x3D2027);
    palette.onErrorContainer = rgbHex(0xFFD9D9);
    palette.surface = rgbHex(0x0B0E14);
    palette.onSurface = rgbHex(0xD8D8CF);
    palette.onSurfaceVariant = rgbHex(0x8E959E);
    palette.surfaceContainerLow = rgbHex(0x11151D);
    palette.surfaceContainer = rgbHex(0x171C26);
    palette.surfaceContainerHigh = rgbHex(0x1F2633);
    palette.surfaceContainerHighest = rgbHex(0x2A3342);
    palette.outlineVariant = rgbHex(0x3A414D);
    palette.shadow = rgbHex(0x000000);
    palette.scrim = rgbHex(0x000000);
    palette.hover = rgbHex(0x232C3B);
    palette.onHover = rgbHex(0xE8E8E0);
    return palette;
  }

  bool hasLibraryFont(const std::filesystem::path& dir) {
    std::error_code ec;
    return std::filesystem::is_regular_file(dir / "fonts" / "noctalia-tabler.ttf", ec) &&
        std::filesystem::is_regular_file(dir / "fonts" / "tabler.json", ec);
  }

  std::filesystem::path executableDir() {
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::current_path() : exe.parent_path();
  }

  bool configureAssetRoots() {
    const auto exeDir = executableDir();
    const std::filesystem::path candidates[] = {
        std::filesystem::path(std::getenv("MPDPLAYER_LIBRARY_ASSETS_DIR") != nullptr
                                  ? std::getenv("MPDPLAYER_LIBRARY_ASSETS_DIR")
                                  : ""),
        exeDir / ".." / "share" / "sirinia" / "assets",
        exeDir / "assets",
        exeDir / ".." / ".." / "lib" / "assets",
        exeDir / ".." / "lib" / "assets",
        std::filesystem::current_path() / "lib" / "assets",
    };
    std::filesystem::path libraryRoot;
    for (const auto& candidate : candidates) {
      if (!candidate.empty() && hasLibraryFont(candidate)) {
        libraryRoot = candidate;
        break;
      }
    }
    if (libraryRoot.empty()) {
      std::fprintf(stderr,
                   "error: noctalia-ui library assets not found (fonts/noctalia-tabler.ttf).\n"
                   "Run from the build tree, install with `meson install`, or set "
                   "MPDPLAYER_LIBRARY_ASSETS_DIR to the directory containing fonts/.\n");
      return false;
    }
    std::filesystem::path applicationRoot = libraryRoot;
    if (const char* env = std::getenv("MPDPLAYER_APP_ASSETS_DIR"); env != nullptr && env[0] != '\0') {
      applicationRoot = env;
    }
    try {
      paths::setAssetRoots({.application = applicationRoot, .library = libraryRoot});
    } catch (const std::exception& e) {
      std::fprintf(stderr, "error: invalid asset roots: %s\n", e.what());
      return false;
    }
    return true;
  }

} // namespace

int main() {
  // The env prefix deliberately keeps its historical spelling so
  // existing MPDPLAYER_* overrides (assets dirs, start page) keep working.
  setApplicationIdentity({.name = "sirinia", .envPrefix = "MPDPLAYER"});
  setUiStrings({
      .keyName = [](std::string_view) { return std::string{}; },
      .selectPlaceholder = [] { return std::string("Select"); },
  });
  codecs::installImageDecoder();
  setPalette(darkPalette());
  if (!configureAssetRoots()) {
    return 1;
  }

  try {
    mpdplayer::Application app;
    return app.run();
  } catch (const std::exception& e) {
    logError("fatal: {}", e.what());
    return 1;
  }
}
