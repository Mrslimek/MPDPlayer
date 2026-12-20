// Unit tests for Noctalia palette parsing (src/theme/noctalia_palette):
// v1/v2 documents, dark/light selection, container derivation, and the
// rejection cases that keep a bad palette file from being applied.

#include "render/core/color.h"
#include "test_harness.hpp"
#include "theme/noctalia_palette.hpp"

#include <cmath>

using namespace mpdplayer;

namespace {

  bool nearColor(const Color& a, const Color& b) {
    return std::abs(a.r - b.r) < 0.001F && std::abs(a.g - b.g) < 0.001F && std::abs(a.b - b.b) < 0.001F &&
           std::abs(a.a - b.a) < 0.001F;
  }

  Color hexColor(const char* text) {
    Color color{};
    tryParseHexColor(text, color);
    return color;
  }

  void testV2ModeSelection() {
    const std::string json = R"({
      "version": 2,
      "dark": {"primary": "#111111", "surface": "#222222"},
      "light": {"primary": "#EEEEEE", "surface": "#FFFFFF"}
    })";
    const auto dark = parseNoctaliaPalette(json, false);
    CHECK(dark.has_value());
    if (dark) {
      CHECK(nearColor(dark->primary, hexColor("#111111")));
      CHECK(nearColor(dark->surface, hexColor("#222222")));
    }
    const auto light = parseNoctaliaPalette(json, true);
    CHECK(light.has_value());
    if (light) {
      CHECK(nearColor(light->primary, hexColor("#EEEEEE")));
      CHECK(nearColor(light->surface, hexColor("#FFFFFF")));
    }
  }

  void testV2SingleMode() {
    const std::string json = R"({"version": 2, "primary": "#334455", "surface": "#FFFFFF"})";
    const auto dark = parseNoctaliaPalette(json, false);
    const auto light = parseNoctaliaPalette(json, true);
    CHECK(dark.has_value() && light.has_value());
    if (dark && light) {
      CHECK(nearColor(dark->primary, hexColor("#334455")));
      CHECK(nearColor(light->primary, hexColor("#334455")));
    }
  }

  void testMissingModeObject() {
    const std::string json = R"({"version": 2, "dark": {"primary": "#111111", "surface": "#222222"}})";
    CHECK(parseNoctaliaPalette(json, false).has_value());
    // Requesting a mode the file does not provide is unusable, not a
    // silent reuse of the other mode.
    CHECK(!parseNoctaliaPalette(json, true).has_value());
  }

  void testV1Keys() {
    const std::string json = R"({
      "version": 1,
      "dark": {"mPrimary": "#101010", "mSurface": "#202020", "mOnSurface": "#E0E0E0"}
    })";
    const auto dark = parseNoctaliaPalette(json, false);
    CHECK(dark.has_value());
    if (dark) {
      CHECK(nearColor(dark->primary, hexColor("#101010")));
      CHECK(nearColor(dark->onSurface, hexColor("#E0E0E0")));
    }
    // No version field defaults to v1.
    const auto noVersion = parseNoctaliaPalette(R"({"mPrimary": "#101010", "mSurface": "#202020"})", false);
    CHECK(noVersion.has_value());
  }

  void testDerivationAndOverrides() {
    const std::string json = R"({
      "version": 2,
      "primary": "#6750A4",
      "surface": "#FEF7FF",
      "surface_container": "#F3EDF7",
      "primary_container": "#123456"
    })";
    const auto parsed = parseNoctaliaPalette(json, true);
    CHECK(parsed.has_value());
    if (!parsed) {
      return;
    }
    // Explicit container wins; missing ones are derived (not clear).
    CHECK(nearColor(parsed->primaryContainer, hexColor("#123456")));
    CHECK(parsed->secondaryContainer.a > 0.0F);
    CHECK(!(parsed->secondaryContainer == parsed->secondary));
    CHECK(parsed->surfaceContainerLow.a == 1.0F);
    CHECK(parsed->onPrimaryContainer.a == 1.0F);
    CHECK(parsed->surfaceContainerHigh.a == 1.0F);
  }

  void testRejections() {
    CHECK(!parseNoctaliaPalette(R"({"version": 3, "primary": "#111111", "surface": "#222222"})", false));
    CHECK(!parseNoctaliaPalette(R"({"version": 2, "surface": "#222222"})", false)); // no primary
    CHECK(!parseNoctaliaPalette(R"({"version": 2, "primary": "#111111"})", false)); // no surface
    CHECK(!parseNoctaliaPalette("not json at all", false));
    CHECK(!parseNoctaliaPalette("", false));
  }

} // namespace

int main() {
  testV2ModeSelection();
  testV2SingleMode();
  testMissingModeObject();
  testV1Keys();
  testDerivationAndOverrides();
  testRejections();
  return testharness::report("theme");
}
