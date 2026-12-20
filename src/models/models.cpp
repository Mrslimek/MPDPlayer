#include "models/models.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>
#include <string_view>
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

  const char* trackColumnTitle(const std::string& id) {
    if (id == "artist") {
      return "Artist";
    }
    if (id == "album") {
      return "Album";
    }
    if (id == "year") {
      return "Year";
    }
    if (id == "genre") {
      return "Genre";
    }
    if (id == "duration") {
      return "Duration";
    }
    return "Title";
  }

  std::vector<TrackColumnDef> defaultTrackColumns() {
    return {{"title", 0.0F}, {"artist", 190.0F}, {"album", 190.0F}, {"year", 56.0F}, {"genre", 130.0F}, {"duration", 84.0F}};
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

  std::vector<ArtistInfo> summarizeArtists(const std::vector<Album>& albums) {
    // Entry names come from albums (one per album artist — no separate
    // entries for collaboration credit strings), but the counts use
    // the same either-credit collection as the artist page, so the
    // list and the detail page agree (e.g. a guest track on another
    // artist's album counts for the guest).
    std::unordered_map<std::string, ArtistInfo> byName;
    std::unordered_map<std::string, std::unordered_set<std::string>> albumsOf;
    std::vector<std::string> order;
    for (const auto& album : albums) {
      if (!byName.contains(album.artist)) {
        byName.emplace(album.artist, ArtistInfo{.name = album.artist});
        order.push_back(album.artist);
      }
    }
    for (const auto& album : albums) {
      for (const Track& track : album.tracks) {
        for (const std::string& name : order) {
          if (trackCreditsArtist(track, name)) {
            byName[name].trackCount += 1;
            albumsOf[name].insert(album.key);
          }
        }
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

  bool trackCreditsArtist(const Track& track, const std::string& name) {
    if (name.empty()) {
      return false;
    }
    const auto trim = [](std::string_view text) {
      while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
      }
      while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
      }
      return text;
    };
    const auto matchesField = [&](const std::string& field) {
      if (field.empty()) {
        return false;
      }
      if (field == name) {
        return true;
      }
      static constexpr std::string_view kSeparators[] = {" & ", " feat. ", " feat ", " featuring ", ", "};
      std::string_view rest = field;
      while (!rest.empty()) {
        std::size_t bestPos = std::string_view::npos;
        std::size_t bestLen = 0;
        for (const std::string_view sep : kSeparators) {
          if (const std::size_t pos = rest.find(sep); pos < bestPos) {
            bestPos = pos;
            bestLen = sep.size();
          }
        }
        const std::string_view part = bestPos == std::string_view::npos ? rest : rest.substr(0, bestPos);
        if (trim(part) == name) {
          return true;
        }
        if (bestPos == std::string_view::npos) {
          break;
        }
        rest = rest.substr(bestPos + bestLen);
      }
      return false;
    };
    return matchesField(track.artist) || matchesField(track.displayArtist());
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

  int ciCompare(std::string_view a, std::string_view b) {
    const std::size_t common = std::min(a.size(), b.size());
    for (std::size_t i = 0; i < common; ++i) {
      const int la = std::tolower(static_cast<unsigned char>(a[i]));
      const int lb = std::tolower(static_cast<unsigned char>(b[i]));
      if (la != lb) {
        return la < lb ? -1 : 1;
      }
    }
    if (a.size() == b.size()) {
      return 0;
    }
    return a.size() < b.size() ? -1 : 1;
  }

  bool sortLess(int cmp, bool descending) { return descending ? cmp > 0 : cmp < 0; }

  void sortTrackList(std::vector<Track>& tracks, const SortSpec& spec) {
    if (spec.field.empty()) {
      return;
    }
    std::stable_sort(tracks.begin(), tracks.end(), [&spec](const Track& a, const Track& b) {
      int cmp = 0;
      if (spec.field == "title" || spec.field == "name") {
        cmp = ciCompare(a.displayTitle(), b.displayTitle());
      } else if (spec.field == "artist") {
        cmp = ciCompare(a.displayArtist(), b.displayArtist());
      } else if (spec.field == "album") {
        cmp = ciCompare(a.album, b.album);
      } else if (spec.field == "year") {
        const int ya = parseYear(a.date);
        const int yb = parseYear(b.date);
        cmp = ya == yb ? 0 : ya < yb ? -1 : 1;
      } else if (spec.field == "genre") {
        cmp = ciCompare(a.genre, b.genre);
      } else if (spec.field == "duration") {
        cmp = a.durationSeconds == b.durationSeconds ? 0 : a.durationSeconds < b.durationSeconds ? -1 : 1;
      }
      return sortLess(cmp, spec.descending);
    });
  }

  void sortAlbumPtrs(std::vector<const Album*>& albums, const SortSpec& spec) {
    if (spec.field.empty()) {
      return;
    }
    std::stable_sort(albums.begin(), albums.end(), [&spec](const Album* a, const Album* b) {
      int cmp = 0;
      if (spec.field == "title") {
        cmp = ciCompare(a->title, b->title);
      } else if (spec.field == "artist") {
        cmp = ciCompare(a->artist, b->artist);
      } else if (spec.field == "year") {
        cmp = a->year == b->year ? 0 : a->year < b->year ? -1 : 1;
      } else if (spec.field == "tracks") {
        cmp = a->tracks.size() == b->tracks.size() ? 0 : a->tracks.size() < b->tracks.size() ? -1 : 1;
      }
      return sortLess(cmp, spec.descending);
    });
  }

  void sortArtistList(std::vector<ArtistInfo>& artists, const SortSpec& spec) {
    if (spec.field.empty()) {
      return;
    }
    std::stable_sort(artists.begin(), artists.end(), [&spec](const ArtistInfo& a, const ArtistInfo& b) {
      int cmp = 0;
      if (spec.field == "name") {
        cmp = ciCompare(a.name, b.name);
      } else if (spec.field == "albums") {
        cmp = a.albumCount == b.albumCount ? 0 : a.albumCount < b.albumCount ? -1 : 1;
      } else if (spec.field == "tracks") {
        cmp = a.trackCount == b.trackCount ? 0 : a.trackCount < b.trackCount ? -1 : 1;
      }
      return sortLess(cmp, spec.descending);
    });
  }

} // namespace mpdplayer
