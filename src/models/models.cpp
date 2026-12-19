#include "models/models.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <unordered_map>
#include <unordered_set>

namespace mpdplayer {

  std::string albumKeyForTrack(const Track& track) {
    std::string album = track.album.empty() ? "Unknown Album" : track.album;
    std::string artist = track.displayArtist();
    if (artist.empty()) {
      artist = "Unknown Artist";
    }
    return artist + "|" + album;
  }

  int parseLeadingInt(const std::string& text) {
    std::size_t i = 0;
    while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i])) != 0) {
      ++i;
    }
    int value = 0;
    const auto* begin = text.data() + i;
    const auto* end = text.data() + text.size();
    auto [ptr, ec] = std::from_chars(begin, end, value);
    return ec == std::errc{} ? value : 0;
  }

  int parseYear(const std::string& text) {
    int year = parseLeadingInt(text);
    return (year >= 1000 && year <= 2999) ? year : 0;
  }

  std::string formatTime(double seconds) {
    if (seconds < 0.0 || seconds != seconds) {
      seconds = 0.0;
    }
    const auto total = static_cast<long long>(seconds);
    const long long minutes = total / 60;
    const long long secs = total % 60;
    return std::format("{}:{:02}", minutes, secs);
  }

  std::string artCacheFileName(const std::string& key) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (unsigned char c : key) {
      hash ^= c;
      hash *= 1099511628211ULL;
    }
    return std::format("{:016x}v2.art", hash);
  }

  std::vector<Album> groupTracksIntoAlbums(const std::vector<Track>& tracks) {
    std::unordered_map<std::string, Album> byKey;
    std::vector<std::string> order;
    for (const auto& track : tracks) {
      const std::string key = albumKeyForTrack(track);
      auto it = byKey.find(key);
      if (it == byKey.end()) {
        Album album;
        album.key = key;
        album.title = track.album.empty() ? "Unknown Album" : track.album;
        album.artist = track.displayArtist().empty() ? "Unknown Artist" : track.displayArtist();
        album.year = parseYear(track.date);
        album.firstUri = track.uri;
        it = byKey.emplace(key, std::move(album)).first;
        order.push_back(key);
      }
      if (it->second.year == 0) {
        it->second.year = parseYear(track.date);
      }
      it->second.tracks.push_back(track);
    }
    std::vector<Album> albums;
    albums.reserve(order.size());
    for (auto& key : order) {
      auto album = std::move(byKey[key]);
      std::ranges::sort(album.tracks, [](const Track& a, const Track& b) {
        if (a.discNumber != b.discNumber) {
          return a.discNumber < b.discNumber;
        }
        if (a.trackNumber != b.trackNumber) {
          return a.trackNumber < b.trackNumber;
        }
        return a.displayTitle() < b.displayTitle();
      });
      albums.push_back(std::move(album));
    }
    std::ranges::sort(albums, [](const Album& a, const Album& b) {
      std::string left = a.artist + "|" + a.title;
      std::string right = b.artist + "|" + b.title;
      std::ranges::transform(left.begin(), left.end(), left.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      std::ranges::transform(right.begin(), right.end(), right.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      return left < right;
    });
    return albums;
  }

  std::string folderPathOfUri(const std::string& uri) {
    std::string path = uri;
    if (path.starts_with("mock://")) {
      path = path.substr(7);
    }
    const std::size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string{} : path.substr(0, slash);
  }

  std::string folderDisplayName(const std::string& folderPath) {
    if (folderPath.empty()) {
      return "Music Library";
    }
    const std::size_t slash = folderPath.find_last_of('/');
    return slash == std::string::npos ? folderPath : folderPath.substr(slash + 1);
  }

  std::string parentFolderPath(const std::string& folderPath) {
    const std::size_t slash = folderPath.find_last_of('/');
    return slash == std::string::npos ? std::string{} : folderPath.substr(0, slash);
  }

  bool uriUnderFolder(const std::string& uri, const std::string& folderPath) {
    const std::string folder = folderPathOfUri(uri);
    if (folderPath.empty()) {
      return true;
    }
    return folder == folderPath || folder.starts_with(folderPath + "/");
  }

  std::size_t countTracksUnderFolder(const std::vector<Track>& tracks, const std::string& folderPath) {
    std::size_t count = 0;
    for (const auto& track : tracks) {
      if (uriUnderFolder(track.uri, folderPath)) {
        ++count;
      }
    }
    return count;
  }

  std::vector<ArtistInfo> summarizeArtists(const std::vector<Track>& tracks) {
    std::unordered_map<std::string, ArtistInfo> byName;
    std::unordered_map<std::string, std::unordered_set<std::string>> albumsOf;
    std::vector<std::string> order;
    const auto ensure = [&](const std::string& name) -> ArtistInfo& {
      auto it = byName.find(name);
      if (it == byName.end()) {
        it = byName.emplace(name, ArtistInfo{.name = name}).first;
        order.push_back(name);
      }
      return it->second;
    };
    for (const Track& track : tracks) {
      // Credit both the track artist and the album artist (once each
      // per track), so guest/feature appearances index under the guest.
      std::string names[2] = {track.artist, track.displayArtist()};
      if (names[0].empty() && names[1].empty()) {
        names[0] = "Unknown Artist";
      }
      const std::string albumKey = albumKeyForTrack(track);
      for (int i = 0; i < 2; ++i) {
        if (names[i].empty() || (i == 1 && names[1] == names[0])) {
          continue;
        }
        ensure(names[i]).trackCount += 1;
        albumsOf[names[i]].insert(albumKey);
      }
    }
    for (auto& [name, info] : byName) {
      info.albumCount = albumsOf[name].size();
    }
    std::vector<ArtistInfo> artists;
    artists.reserve(order.size());
    for (auto& name : order) {
      artists.push_back(byName[name]);
    }
    std::ranges::sort(artists, [](const ArtistInfo& a, const ArtistInfo& b) { return a.name < b.name; });
    return artists;
  }

  namespace {

    struct DecodedText {
      std::vector<std::uint32_t> codepoints;
      std::vector<std::size_t> byteOffsets; // codepoints.size() + 1 entries
    };

    // Decodes UTF-8 and folds case for the ranges users actually type in
    // search boxes: ASCII and Cyrillic (А-Я/Ё).
    DecodedText decodeUtf8Folded(std::string_view text) {
      DecodedText out;
      std::size_t i = 0;
      while (i < text.size()) {
        const auto byte = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = byte;
        std::size_t len = 1;
        if (byte >= 0xC2 && byte < 0xE0) {
          cp = byte & 0x1F;
          len = 2;
        } else if (byte >= 0xE0 && byte < 0xF0) {
          cp = byte & 0x0F;
          len = 3;
        } else if (byte >= 0xF0 && byte < 0xF5) {
          cp = byte & 0x07;
          len = 4;
        }
        if (len > 1) {
          bool valid = i + len <= text.size();
          if (valid) {
            for (std::size_t k = 1; k < len; ++k) {
              const auto cont = static_cast<unsigned char>(text[i + k]);
              if ((cont & 0xC0) != 0x80) {
                valid = false;
                break;
              }
              cp = (cp << 6U) | (cont & 0x3F);
            }
          }
          if (!valid) {
            cp = byte;
            len = 1;
          }
        }
        if (cp >= 'A' && cp <= 'Z') {
          cp += 32;
        } else if (cp >= 0x0410 && cp <= 0x042F) {
          cp += 0x20;
        } else if (cp == 0x0401) {
          cp = 0x0451;
        }
        out.byteOffsets.push_back(i);
        out.codepoints.push_back(cp);
        i += len;
      }
      out.byteOffsets.push_back(text.size());
      return out;
    }

  } // namespace

  std::optional<std::pair<std::size_t, std::size_t>> findSearchMatch(std::string_view haystack,
                                                                      std::string_view needle) {
    if (needle.empty()) {
      return std::pair{std::size_t{0}, std::size_t{0}};
    }
    const DecodedText hay = decodeUtf8Folded(haystack);
    const DecodedText need = decodeUtf8Folded(needle);
    if (need.codepoints.empty() || need.codepoints.size() > hay.codepoints.size()) {
      return std::nullopt;
    }
    for (std::size_t start = 0; start + need.codepoints.size() <= hay.codepoints.size(); ++start) {
      bool match = true;
      for (std::size_t k = 0; k < need.codepoints.size(); ++k) {
        if (hay.codepoints[start + k] != need.codepoints[k]) {
          match = false;
          break;
        }
      }
      if (match) {
        return std::pair{hay.byteOffsets[start], hay.byteOffsets[start + need.codepoints.size()]};
      }
    }
    return std::nullopt;
  }

  bool containsSearchText(std::string_view haystack, std::string_view needle) {
    return findSearchMatch(haystack, needle).has_value();
  }

} // namespace mpdplayer
