// Smoke tests for the icon-theme resolver. Content assertions are
// environment-independent: a missing icon must stay missing, absolute
// paths pass through, and anything resolved must exist on disk. (On a
// machine with a desktop theme installed, "folder" resolves for real.)

#include "system/icon_resolver.hpp"
#include "test_harness.hpp"

#include <filesystem>
#include <fstream>

int main() {
  mpdplayer::IconResolver resolver;

  CHECK(!mpdplayer::IconResolver::activeThemeName().empty());

  const auto& missing = resolver.resolve("sirinia-no-such-icon-xyz", 48);
  CHECK(missing.empty());

  const auto& folder = resolver.resolve("folder", 48);
  if (!folder.empty()) {
    CHECK(std::filesystem::is_regular_file(folder));
  }

  const auto& folderLarge = resolver.resolve("folder", 256);
  if (!folderLarge.empty()) {
    CHECK(std::filesystem::is_regular_file(folderLarge));
  }

  // Absolute paths pass through when the file exists.
  const auto tmp = std::filesystem::temp_directory_path() / "sirinia-icon-test.txt";
  {
    std::ofstream out(tmp);
    out << "x";
  }
  const auto& absolute = resolver.resolve(tmp.string(), 0);
  CHECK_EQ_STR(absolute, tmp.string());
  std::error_code ec;
  std::filesystem::remove(tmp, ec);

  return testharness::report("icon-resolver");
}
