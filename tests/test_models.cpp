// Unit tests for the pure model layer (src/models): album grouping,
// artist summarization/credits, search matching, folder helpers and
// sorting. These pin current behavior so refactors that change
// semantics fail loudly here instead of in the UI.

#include "models/models.hpp"
#include "test_harness.hpp"

#include <cmath>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

using namespace mpdplayer;

namespace {

  Track makeTrack(const std::string& uri, const std::string& title, const std::string& artist,
                  const std::string& albumArtist, const std::string& album, const std::string& date = "",
                  const std::string& genre = "", double duration = 0.0, int disc = 1, int number = 0) {
    Track track;
    track.uri = uri;
    track.title = title;
    track.artist = artist;
    track.albumArtist = albumArtist;
    track.album = album;
    track.date = date;
    track.genre = genre;
    track.durationSeconds = duration;
    track.discNumber = disc;
    track.trackNumber = number;
    return track;
  }

  std::vector<std::string> urisOf(const std::vector<Track>& tracks) {
    std::vector<std::string> uris;
    for (const auto& track : tracks) {
      uris.push_back(track.uri);
    }
    return uris;
  }

  void testAlbumKey() {
    CHECK_EQ_STR(albumKeyForTrack(makeTrack("u", "t", "A", "AA", "Al")), "AA|Al");
    CHECK_EQ_STR(albumKeyForTrack(makeTrack("u", "t", "A", "", "Al")), "A|Al");
    CHECK_EQ_STR(albumKeyForTrack(makeTrack("u", "t", "", "", "")), "Unknown Artist|Unknown Album");
    CHECK_EQ_STR(albumKeyForTrack(makeTrack("u", "t", "", "", "Al")), "Unknown Artist|Al");
  }

  void testParseInts() {
    CHECK_EQ_INT(parseLeadingInt("2020"), 2020);
    CHECK_EQ_INT(parseLeadingInt(" 1999"), 1999);
    CHECK_EQ_INT(parseLeadingInt("12abc"), 12);
    CHECK_EQ_INT(parseLeadingInt("abc"), 0);
    CHECK_EQ_INT(parseLeadingInt(""), 0);
    CHECK_EQ_INT(parseLeadingInt("-5"), -5);
    CHECK_EQ_INT(parseYear("2020-05-01"), 2020);
    CHECK_EQ_INT(parseYear("1000"), 1000);
    CHECK_EQ_INT(parseYear("2999"), 2999);
    CHECK_EQ_INT(parseYear("999"), 0);
    CHECK_EQ_INT(parseYear("3000"), 0);
    CHECK_EQ_INT(parseYear(""), 0);
    CHECK_EQ_INT(parseYear("abcd"), 0);
  }

  void testFormatTime() {
    CHECK_EQ_STR(formatTime(0), "0:00");
    CHECK_EQ_STR(formatTime(9), "0:09");
    CHECK_EQ_STR(formatTime(65), "1:05");
    CHECK_EQ_STR(formatTime(95.9), "1:35");
    CHECK_EQ_STR(formatTime(600), "10:00");
    CHECK_EQ_STR(formatTime(3661), "61:01");
    CHECK_EQ_STR(formatTime(-5), "0:00");
    CHECK_EQ_STR(formatTime(std::numeric_limits<double>::quiet_NaN()), "0:00");
  }

  void testArtCacheFileName() {
    // Pinned hashes: changing the cache key format must be a deliberate
    // version bump, not an accident (the "v2" suffix exists for that).
    CHECK_EQ_STR(artCacheFileName("Artist|Album"), "c5c94a6d9380153fv2.art");
    CHECK_EQ_STR(artCacheFileName(""), "14650fb0739d0383v2.art");
    CHECK(artCacheFileName("a") != artCacheFileName("b"));
    CHECK_EQ_INT(static_cast<int>(artCacheFileName("x").size()), 22);
  }

  void testGroupTracksIntoAlbums() {
    const std::vector<Track> tracks = {
        makeTrack("c3", "Third", "Beta", "", "Second", "2001", "", 0, 1, 3),
        makeTrack("c1", "First", "Beta", "", "Second", "", "", 0, 1, 1),
        makeTrack("c2", "Second", "Beta", "", "Second", "2001-05", "", 0, 1, 2),
        makeTrack("a1", "Song A", "alpha", "Alpha", "First", "1999", "", 0, 1, 1),
        makeTrack("u1", "Orphan", "", "", "", "", "", 0, 1, 1),
    };
    const auto albums = groupTracksIntoAlbums(tracks);
    CHECK_EQ_INT(static_cast<int>(albums.size()), 3);
    if (albums.size() != 3) {
      return;
    }
    // Albums sorted case-insensitively by artist|title.
    CHECK_EQ_STR(albums[0].key, "Alpha|First");
    CHECK_EQ_STR(albums[0].artist, "Alpha");
    CHECK_EQ_INT(albums[0].year, 1999);
    CHECK_EQ_STR(albums[0].firstUri, "a1");
    CHECK_EQ_STR(albums[1].key, "Beta|Second");
    CHECK_EQ_INT(albums[1].year, 2001); // later track fills the year
    CHECK_EQ_STR(albums[1].firstUri, "c3"); // first in input order, not sorted order
    CHECK((urisOf(albums[1].tracks) == std::vector<std::string>{"c1", "c2", "c3"}));
    CHECK_EQ_STR(albums[2].key, "Unknown Artist|Unknown Album");
    CHECK_EQ_STR(albums[2].title, "Unknown Album");

    // Disc number dominates track number.
    const auto discAlbums = groupTracksIntoAlbums({
        makeTrack("d2", "B", "X", "", "Al", "", "", 0, 2, 1),
        makeTrack("d1", "A", "X", "", "Al", "", "", 0, 1, 9),
    });
    CHECK_EQ_INT(static_cast<int>(discAlbums.size()), 1);
    if (discAlbums.size() == 1) {
      CHECK((urisOf(discAlbums[0].tracks) == std::vector<std::string>{"d1", "d2"}));
    }
  }

  void testFolderHelpers() {
    CHECK_EQ_STR(folderPathOfUri("a/b/c.mp3"), "a/b");
    CHECK_EQ_STR(folderPathOfUri("c.mp3"), "");
    CHECK_EQ_STR(folderPathOfUri("mock://a/b.mp3"), "a");
    CHECK_EQ_STR(folderPathOfUri(""), "");
    CHECK_EQ_STR(folderPathOfUri("a/b/"), "a/b");
    CHECK_EQ_STR(folderPathOfUri("/x.mp3"), "");

    CHECK_EQ_STR(folderDisplayName(""), "Music Library");
    CHECK_EQ_STR(folderDisplayName("a/b"), "b");
    CHECK_EQ_STR(folderDisplayName("abc"), "abc");
    CHECK_EQ_STR(folderDisplayName("a/b/"), "");

    CHECK_EQ_STR(parentFolderPath("a/b/c"), "a/b");
    CHECK_EQ_STR(parentFolderPath("abc"), "");
    CHECK_EQ_STR(parentFolderPath(""), "");
    CHECK_EQ_STR(parentFolderPath("a/"), "a");

    CHECK(uriUnderFolder("a/b/c.mp3", "a"));
    CHECK(uriUnderFolder("a/b/c.mp3", "a/b"));
    CHECK(!uriUnderFolder("a/b/c.mp3", "ab"));
    CHECK(!uriUnderFolder("ab/c.mp3", "a")); // path-component boundary
    CHECK(uriUnderFolder("c.mp3", ""));
    CHECK(uriUnderFolder("a/c.mp3", ""));
    CHECK(!uriUnderFolder("a/b/c.mp3", "a/b/c"));

    const std::vector<Track> tracks = {
        makeTrack("a/x.mp3", "", "", "", ""),
        makeTrack("a/b/y.mp3", "", "", "", ""),
        makeTrack("b/z.mp3", "", "", "", ""),
        makeTrack("root.mp3", "", "", "", ""),
    };
    CHECK_EQ_INT(static_cast<int>(countTracksUnderFolder(tracks, "a")), 2);
    CHECK_EQ_INT(static_cast<int>(countTracksUnderFolder(tracks, "")), 4);
    CHECK_EQ_INT(static_cast<int>(countTracksUnderFolder(tracks, "a/b")), 1);
    CHECK_EQ_INT(static_cast<int>(countTracksUnderFolder(tracks, "nope")), 0);
  }

  void testTrackCreditsArtist() {
    const auto credits = [](const std::string& artist, const std::string& albumArtist, const std::string& name) {
      return trackCreditsArtist(makeTrack("u", "t", artist, albumArtist, ""), name);
    };
    CHECK(credits("Jay-Z", "Jay-Z", "Jay-Z"));
    CHECK(credits("Jay-Z & Beyoncé", "", "Jay-Z"));
    CHECK(credits("Jay-Z & Beyoncé", "", "Beyoncé"));
    CHECK(credits("Jay-Z & Beyoncé", "", "Jay-Z & Beyoncé"));
    CHECK(credits("A feat. B", "", "A"));
    CHECK(credits("A feat. B", "", "B"));
    CHECK(credits("A feat B", "", "B"));
    CHECK(credits("A featuring B", "", "A"));
    CHECK(credits("A, B", "", "B"));
    CHECK(!credits("A&B", "", "A")); // separators need their spaces
    CHECK(credits("A&B", "", "A&B"));
    CHECK(credits("A", "Album Artist", "Album Artist"));
    CHECK(credits("A", "Album Artist", "A"));
    CHECK(!credits("a & b", "", "A")); // case-sensitive
    CHECK(!credits("A", "", ""));
    CHECK(!credits("", "", "X"));
    CHECK(credits("  A  ", "", "A")); // parts are trimmed
  }

  void testSummarizeArtists() {
    Album first;
    first.key = "k1";
    first.artist = "Alpha";
    first.tracks = {
        makeTrack("t1", "", "Alpha", "", ""),
        makeTrack("t2", "", "Beta", "Alpha", ""), // guest track on Alpha's album
    };
    Album second;
    second.key = "k2";
    second.artist = "Beta";
    second.tracks = {
        makeTrack("t3", "", "Beta & Alpha", "", ""), // collab credits both
        makeTrack("t4", "", "Gamma", "", ""),        // Gamma has no album entry
    };
    Album collab;
    collab.key = "k3";
    collab.artist = "A & B";
    collab.tracks = {makeTrack("t5", "", "A & B", "", "")};

    const auto artists = summarizeArtists({first, second, collab});
    CHECK_EQ_INT(static_cast<int>(artists.size()), 3);
    if (artists.size() != 3) {
      return;
    }
    // Byte-wise name sort: "A & B" < "Alpha" < "Beta".
    CHECK_EQ_STR(artists[0].name, "A & B");
    CHECK_EQ_INT(static_cast<int>(artists[0].trackCount), 1);
    CHECK_EQ_INT(static_cast<int>(artists[0].albumCount), 1);
    CHECK_EQ_STR(artists[1].name, "Alpha");
    CHECK_EQ_INT(static_cast<int>(artists[1].trackCount), 3); // t1, t2, t3
    CHECK_EQ_INT(static_cast<int>(artists[1].albumCount), 2); // k1, k2
    CHECK_EQ_STR(artists[2].name, "Beta");
    CHECK_EQ_INT(static_cast<int>(artists[2].trackCount), 2); // t2, t3
    CHECK_EQ_INT(static_cast<int>(artists[2].albumCount), 2);
  }

  void testSearch() {
    CHECK(containsSearchText("Hello World", "hello"));
    CHECK(!containsSearchText("Hello", "bye"));
    CHECK(containsSearchText("anything", ""));
    CHECK(containsSearchText("", ""));
    CHECK(!containsSearchText("", "x"));
    CHECK(containsSearchText("AbC", "aBc"));

    CHECK(containsSearchText("Привет Мир", "мир"));
    CHECK(containsSearchText("Ёлка", "ёлка"));
    const auto match = findSearchMatch("Привет Мир", "МИР");
    CHECK(match.has_value());
    if (match) {
      CHECK_EQ_INT(static_cast<int>(match->first), 13);
      CHECK_EQ_INT(static_cast<int>(match->second), 19);
    }
    const auto first = findSearchMatch("Hello Hello", "hello");
    CHECK(first && first->first == 0 && first->second == 5);
    CHECK(!findSearchMatch("abc", "d").has_value());
    const auto empty = findSearchMatch("abc", "");
    CHECK(empty && empty->first == 0 && empty->second == 0);
    CHECK(!findSearchMatch("abc", "abcd").has_value());
    CHECK(containsSearchText(std::string("\xFF" "abc"), "ABC"));
  }

  void testSorting() {
    CHECK(ciCompare("abc", "abd") < 0);
    CHECK_EQ_INT(ciCompare("ABC", "abc"), 0);
    CHECK(ciCompare("ab", "abc") < 0);
    CHECK(ciCompare("", "a") < 0);
    CHECK(ciCompare("b", "A") > 0);
    CHECK_EQ_INT(ciCompare("", ""), 0);
    CHECK(sortLess(-1, false));
    CHECK(!sortLess(-1, true));
    CHECK(sortLess(1, true));

    std::vector<Track> tracks = {
        makeTrack("u-beta", "beta", "Zed", "", "Al B", "2000", "Rock", 30),
        makeTrack("u-alpha", "Alpha", "Amy", "", "Al A", "1999", "Pop", 10),
        makeTrack("u-gamma", "gamma", "Amy", "", "Al A", "2020", "Rock", 20),
        makeTrack("u-alpha2", "Alpha", "Bob", "", "Al C", "1999", "Jazz", 10),
    };
    const auto titles = [&tracks] {
      std::vector<std::string> out;
      for (const auto& track : tracks) {
        out.push_back(track.uri);
      }
      return out;
    };
    sortTrackList(tracks, SortSpec{});
    CHECK((titles() == std::vector<std::string>{"u-beta", "u-alpha", "u-gamma", "u-alpha2"}));
    sortTrackList(tracks, SortSpec{.field = "title"});
    CHECK((titles() == std::vector<std::string>{"u-alpha", "u-alpha2", "u-beta", "u-gamma"})); // stable
    sortTrackList(tracks, SortSpec{.field = "title", .descending = true});
    CHECK((titles() == std::vector<std::string>{"u-gamma", "u-beta", "u-alpha", "u-alpha2"}));
    sortTrackList(tracks, SortSpec{.field = "name"});
    CHECK((titles() == std::vector<std::string>{"u-alpha", "u-alpha2", "u-beta", "u-gamma"}));
    sortTrackList(tracks, SortSpec{.field = "duration"});
    CHECK((titles() == std::vector<std::string>{"u-alpha", "u-alpha2", "u-gamma", "u-beta"}));
    sortTrackList(tracks, SortSpec{.field = "year", .descending = true});
    CHECK((titles() == std::vector<std::string>{"u-gamma", "u-beta", "u-alpha", "u-alpha2"}));
    sortTrackList(tracks, SortSpec{.field = "artist"});
    // Stable: within Amy, gamma precedes alpha (order left by the year sort).
    CHECK((titles() == std::vector<std::string>{"u-gamma", "u-alpha", "u-alpha2", "u-beta"}));

    Album beta;
    beta.key = "k-beta";
    beta.title = "Beta";
    beta.artist = "Zed";
    beta.year = 2001;
    beta.tracks = {makeTrack("x", "", "", "", ""), makeTrack("y", "", "", "", "")};
    Album alpha;
    alpha.key = "k-alpha";
    alpha.title = "alpha";
    alpha.artist = "amy";
    alpha.year = 1999;
    alpha.tracks.resize(5);
    Album gamma;
    gamma.key = "k-gamma";
    gamma.title = "Gamma";
    gamma.artist = "Bob";
    gamma.year = 2010;
    gamma.tracks.resize(1);
    std::vector<const Album*> albums = {&beta, &alpha, &gamma};
    const auto albumKeys = [&albums] {
      std::vector<std::string> out;
      for (const Album* album : albums) {
        out.push_back(album->key);
      }
      return out;
    };
    sortAlbumPtrs(albums, SortSpec{.field = "artist"});
    CHECK((albumKeys() == std::vector<std::string>{"k-alpha", "k-gamma", "k-beta"}));
    sortAlbumPtrs(albums, SortSpec{.field = "tracks", .descending = true});
    CHECK((albumKeys() == std::vector<std::string>{"k-alpha", "k-beta", "k-gamma"}));
    sortAlbumPtrs(albums, SortSpec{.field = "year"});
    CHECK((albumKeys() == std::vector<std::string>{"k-alpha", "k-beta", "k-gamma"}));

    std::vector<ArtistInfo> artists = {
        {.name = "Beta", .albumCount = 2, .trackCount = 9},
        {.name = "alpha", .albumCount = 1, .trackCount = 3},
        {.name = "Gamma", .albumCount = 5, .trackCount = 1},
    };
    const auto artistNames = [&artists] {
      std::vector<std::string> out;
      for (const auto& artist : artists) {
        out.push_back(artist.name);
      }
      return out;
    };
    sortArtistList(artists, SortSpec{.field = "name"});
    CHECK((artistNames() == std::vector<std::string>{"alpha", "Beta", "Gamma"}));
    sortArtistList(artists, SortSpec{.field = "albums", .descending = true});
    CHECK((artistNames() == std::vector<std::string>{"Gamma", "Beta", "alpha"}));
    sortArtistList(artists, SortSpec{.field = "tracks"});
    CHECK((artistNames() == std::vector<std::string>{"Gamma", "alpha", "Beta"}));
  }

  void testTrackColumns() {
    const auto columns = defaultTrackColumns();
    CHECK_EQ_INT(static_cast<int>(columns.size()), 6);
    if (columns.size() != 6) {
      return;
    }
    CHECK_EQ_STR(columns[0].id, "title");
    CHECK_EQ_STR(columns[1].id, "artist");
    CHECK_EQ_STR(columns[2].id, "album");
    CHECK_EQ_STR(columns[3].id, "year");
    CHECK_EQ_STR(columns[4].id, "genre");
    CHECK_EQ_STR(columns[5].id, "duration");
    CHECK(columns[0].width == 0.0F);
    CHECK(columns[5].width == 84.0F);
    CHECK_EQ_STR(trackColumnTitle("artist"), "Artist");
    CHECK_EQ_STR(trackColumnTitle("duration"), "Duration");
    CHECK_EQ_STR(trackColumnTitle("title"), "Title");
    CHECK_EQ_STR(trackColumnTitle("unknown"), "Title");
  }

} // namespace

int main() {
  testAlbumKey();
  testParseInts();
  testFormatTime();
  testArtCacheFileName();
  testGroupTracksIntoAlbums();
  testFolderHelpers();
  testTrackCreditsArtist();
  testSummarizeArtists();
  testSearch();
  testSorting();
  testTrackColumns();
  return testharness::report("models");
}
