#include "app/application.hpp"

#include "core/deferred_call.h"
#include "core/input/key_modifiers.h"
#include "core/log.h"
#include "core/ui_phase.h"
#include "render/backend/render_backend.h"
#include "render/codecs/codecs.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/image.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "wayland/toplevel_surface.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <fstream>
#include <format>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdexcept>
#include <utility>
#include <wayland-client-core.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <xkbcommon/xkbcommon.h>

namespace mpdplayer {

  namespace {
    constexpr Logger kLog("app");
    constexpr auto kRefreshInterval = std::chrono::seconds(1);

    // Tiny key=value settings store for UI-owned settings (network
    // toggle, keybindings). Unknown keys are preserved.
    std::filesystem::path stateDir() {
      std::filesystem::path base;
      if (const char* xdg = std::getenv("XDG_STATE_HOME"); xdg != nullptr && xdg[0] != '\0') {
        base = xdg;
      } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        base = std::filesystem::path(home) / ".local" / "state";
      } else {
        base = "/tmp";
      }
      return base / "sirinia";
    }

    // One-time rename migration from the pre-Sirinia state directory,
    // so settings, bindings and search history survive the rename.
    void migrateLegacyStateDir() {
      const std::filesystem::path current = stateDir();
      const std::filesystem::path legacy = current.parent_path() / "mpdplayer";
      std::error_code ec;
      if (!std::filesystem::exists(current, ec) && std::filesystem::is_directory(legacy, ec)) {
        std::filesystem::rename(legacy, current, ec);
      }
    }

    std::filesystem::path uiSettingsPath() { return stateDir() / "settings.txt"; }

    std::filesystem::path searchHistoryPath() { return uiSettingsPath().parent_path() / "search-history.txt"; }

    std::vector<std::string> loadSearchHistoryFile() {
      std::vector<std::string> history;
      std::ifstream in(searchHistoryPath());
      std::string line;
      while (history.size() < 8 && std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
          line.pop_back();
        }
        if (!line.empty()) {
          history.push_back(line);
        }
      }
      return history;
    }

    void saveSearchHistoryFile(const std::vector<std::string>& history) {
      const auto path = searchHistoryPath();
      std::error_code ec;
      std::filesystem::create_directories(path.parent_path(), ec);
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out) {
        return;
      }
      for (const auto& query : history) {
        out << query << '\n';
      }
    }

    std::optional<std::string> getSetting(const std::string& key) {
      std::ifstream in(uiSettingsPath());
      std::string line;
      const std::string prefix = key + "=";
      while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
          line.pop_back();
        }
        if (line.starts_with(prefix)) {
          return line.substr(prefix.size());
        }
      }
      return std::nullopt;
    }

    void setSetting(const std::string& key, const std::string& value) {
      const auto path = uiSettingsPath();
      const std::string prefix = key + "=";
      std::vector<std::string> lines;
      {
        std::ifstream in(path);
        std::string line;
        while (std::getline(in, line)) {
          if (!line.starts_with(prefix)) {
            lines.push_back(line);
          }
        }
      }
      std::error_code ec;
      std::filesystem::create_directories(path.parent_path(), ec);
      std::ofstream out(path, std::ios::binary | std::ios::trunc);
      if (!out) {
        kLog.warn("could not write settings to {}", path.string());
        return;
      }
      for (const auto& line : lines) {
        out << line << '\n';
      }
      out << prefix << value << '\n';
    }

    bool loadArtistImagesEnabled() {
      const auto value = getSetting("artistImages");
      return !value.has_value() || *value != "0";
    }

    void saveArtistImagesEnabled(bool enabled) { setSetting("artistImages", enabled ? "1" : "0"); }

    // Stepped grid tile sizes (Luciole zoom ladder idea, adapted to
    // Sirinia tile widths). Index 2 is the historical default.
    float gridCellWidthForStep(int step) {
      static constexpr float kSteps[] = {110.0F, 130.0F, 150.0F, 180.0F, 210.0F, 250.0F, 300.0F};
      const int clamped = std::clamp(step, 0, static_cast<int>(std::size(kSteps)) - 1);
      return kSteps[static_cast<std::size_t>(clamped)];
    }

    const char* sortSettingKey(Page page) {
      switch (page) {
      case Page::Albums:
        return "sort.albums";
      case Page::Artists:
        return "sort.artists";
      case Page::Tracks:
        return "sort.tracks";
      case Page::Playlists:
        return "sort.playlists";
      case Page::Folders:
        return "sort.folders";
      default:
        return "";
      }
    }

    // (field id, display label) choices offered per page; "name" is the
    // title field on the Folders page.
    std::vector<std::pair<const char*, const char*>> sortFieldsFor(Page page) {
      switch (page) {
      case Page::Albums:
        return {{"title", "Title"}, {"artist", "Artist"}, {"year", "Year"}, {"tracks", "Tracks"}};
      case Page::Artists:
        return {{"name", "Name"}, {"albums", "Albums"}, {"tracks", "Tracks"}};
      case Page::Tracks:
        return {{"title", "Title"}, {"artist", "Artist"}, {"album", "Album"},
                {"year", "Year"},   {"genre", "Genre"},   {"duration", "Duration"}};
      case Page::Playlists:
        return {{"name", "Name"}};
      case Page::Folders:
        return {{"name", "Name"}, {"duration", "Duration"}};
      default:
        return {};
      }
    }

    // Filtered+sorted copy of one folder listing level (search query +
    // folders sort), shared by the main Folders list and Miller columns.
    void filterFolderListingInto(const FolderListing& src, const std::vector<std::size_t>& srcCounts,
                                 const std::string& query, const SortSpec& sort, FolderListing& out,
                                 std::vector<std::size_t>& outCounts) {
      const auto matches = [](std::string_view text, const std::string& q) {
        return q.empty() || containsSearchText(text, q);
      };
      out.path = src.path;
      out.subfolders.clear();
      outCounts.clear();
      for (std::size_t i = 0; i < src.subfolders.size(); ++i) {
        const std::string& subfolder = src.subfolders[i];
        if (matches(subfolder, query) || matches(folderDisplayName(subfolder), query)) {
          out.subfolders.push_back(subfolder);
          outCounts.push_back(i < srcCounts.size() ? srcCounts[i] : 0);
        }
      }
      out.tracks.clear();
      for (const auto& track : src.tracks) {
        if (matches(track.displayTitle(), query) || matches(track.displayArtist(), query) ||
            matches(track.album, query)) {
          out.tracks.push_back(track);
        }
      }
      if (!sort.field.empty()) {
        std::vector<std::pair<std::string, std::size_t>> folders;
        folders.reserve(out.subfolders.size());
        for (std::size_t i = 0; i < out.subfolders.size(); ++i) {
          folders.emplace_back(out.subfolders[i], i < outCounts.size() ? outCounts[i] : 0);
        }
        std::stable_sort(folders.begin(), folders.end(), [&sort](const auto& a, const auto& b) {
          return sortLess(ciCompare(folderDisplayName(a.first), folderDisplayName(b.first)), sort.descending);
        });
        out.subfolders.clear();
        outCounts.clear();
        for (auto& [path, count] : folders) {
          out.subfolders.push_back(path);
          outCounts.push_back(count);
        }
        sortTrackList(out.tracks, sort);
      }
    }

    float loadSidebarWidthSetting() {
      if (const auto value = getSetting("sidebarWidth")) {
        try {
          const float width = std::stof(*value);
          if (width >= 48.0F && width <= 160.0F) {
            return width;
          }
        } catch (const std::exception&) {
        }
      }
      return 48.0F;
    }

    // Artwork cache keys are per-track (the track URI), not per-album:
    // compilations can carry a different embedded cover per track, and
    // an album-keyed cache would show whichever cover was fetched first
    // for every track of the album. Album displays use their first
    // track's art.
    std::string artKeyForTrack(const Track& track) { return track.uri; }

    std::string artKeyForAlbum(const Album& album) {
      return album.tracks.empty() ? album.key : album.tracks.front().uri;
    }

    std::filesystem::path localPathForTrack(const Track& track) {
      if (!track.realUri.empty()) {
        return track.realUri;
      }
      if (track.uri.empty() || track.uri.contains("://")) {
        return {};
      }
      std::filesystem::path musicDir;
      if (const char* env = std::getenv("MPD_MUSIC_DIR"); env != nullptr && env[0] != '\0') {
        musicDir = env;
      } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
        musicDir = std::filesystem::path(home) / "Music";
      } else {
        return {};
      }
      return musicDir / track.uri;
    }

    bool showTrackInFileManager(const Track& track) {
      const std::filesystem::path path = localPathForTrack(track);
      std::error_code ec;
      if (path.empty() || !std::filesystem::is_regular_file(path, ec)) {
        return false;
      }
      std::string quoted = "'";
      for (const char c : path.parent_path().string()) {
        if (c == '\'') {
          quoted += "'\\''";
        } else {
          quoted += c;
        }
      }
      quoted += "'";
      return std::system(("xdg-open " + quoted + " >/dev/null 2>&1 &").c_str()) == 0;
    }

    void saveSidebarWidthSetting(float width) {
      setSetting("sidebarWidth", std::to_string(static_cast<int>(width + 0.5F)));
    }


    constexpr std::uint32_t kAllBindingMods = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super | KeyMod::Shift;
    constexpr std::uint32_t kStrictBindingMods = KeyMod::Ctrl | KeyMod::Alt | KeyMod::Super;

    const char* settingKeyFor(KeyAction action) {
      switch (action) {
      case KeyAction::TogglePause: return "bind.togglePause";
      case KeyAction::Next: return "bind.next";
      case KeyAction::Previous: return "bind.previous";
      case KeyAction::GlobalSearch: return "bind.globalSearch";
      case KeyAction::Back: return "bind.back";
      case KeyAction::Undo: return "bind.undo";
      case KeyAction::Redo: return "bind.redo";
      }
      return "bind.unknown";
    }

    std::string keysymName(std::uint32_t sym) {
      char buffer[64]{};
      const int length = xkb_keysym_get_name(sym, buffer, sizeof(buffer));
      return length > 0 ? std::string(buffer, static_cast<std::size_t>(length)) : std::string{};
    }

    std::string formatBinding(const KeyBinding& binding) {
      std::string out;
      const auto add = [&out](const std::string& part) {
        if (!out.empty()) {
          out.push_back('+');
        }
        out += part;
      };
      if ((binding.mods & KeyMod::Ctrl) != 0) {
        add("ctrl");
      }
      if ((binding.mods & KeyMod::Alt) != 0) {
        add("alt");
      }
      if ((binding.mods & KeyMod::Super) != 0) {
        add("super");
      }
      if ((binding.mods & KeyMod::Shift) != 0) {
        add("shift");
      }
      std::string name = keysymName(binding.sym);
      if (name.empty()) {
        name = std::format("0x{:x}", binding.sym);
      }
      add(name);
      return out;
    }

    KeyBinding parseBinding(const std::string& text) {
      KeyBinding binding;
      std::size_t start = 0;
      while (start <= text.size()) {
        const std::size_t plus = text.find('+', start);
        const std::string token =
            text.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        std::string lower = token;
        for (auto& c : lower) {
          c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (lower == "ctrl") {
          binding.mods |= KeyMod::Ctrl;
        } else if (lower == "alt") {
          binding.mods |= KeyMod::Alt;
        } else if (lower == "super") {
          binding.mods |= KeyMod::Super;
        } else if (lower == "shift") {
          binding.mods |= KeyMod::Shift;
        } else if (!token.empty()) {
          if (token.starts_with("0x") || token.starts_with("0X")) {
            int value = 0;
            const auto* begin = token.data() + 2;
            const auto* end = token.data() + token.size();
            const auto [ptr, ec] = std::from_chars(begin, end, value, 16);
            if (ec == std::errc{} && ptr == end) {
              binding.sym = static_cast<std::uint32_t>(value);
            }
          } else {
            binding.sym = static_cast<std::uint32_t>(xkb_keysym_from_name(token.c_str(), XKB_KEYSYM_CASE_INSENSITIVE));
          }
        }
        if (plus == std::string::npos) {
          break;
        }
        start = plus + 1;
      }
      return binding;
    }

    bool isModifierKeysym(std::uint32_t sym) {
      switch (sym) {
      case XKB_KEY_Shift_L:
      case XKB_KEY_Shift_R:
      case XKB_KEY_Control_L:
      case XKB_KEY_Control_R:
      case XKB_KEY_Alt_L:
      case XKB_KEY_Alt_R:
      case XKB_KEY_Super_L:
      case XKB_KEY_Super_R:
      case XKB_KEY_Meta_L:
      case XKB_KEY_Meta_R:
      case XKB_KEY_Caps_Lock:
        return true;
      default:
        return false;
      }
    }
  }

  Application::Application() {
    m_albumAdapter = std::make_unique<AlbumGridAdapter>();
    m_albumAdapter->artPathFor = [this](const Album& album) { return artPathFor(album); };
    m_albumAdapter->onNeedsArtwork = [this](const Album& album) { requestArtworkFor(album); };
    m_albumAdapter->onActivateAlbum = [this](std::size_t index) { openAlbumAt(index); };
    m_albumAdapter->onPlayAlbum = [this](const std::vector<std::string>& uris, bool isCurrentAlbum, bool isPlaying) {
      if (isCurrentAlbum) {
        // Pause when playing, resume when paused (toggle semantics).
        m_worker.togglePause();
      } else if (!uris.empty()) {
        clearQueueUndo();
        m_worker.playContext(uris, 0);
      }
    };

    m_listAdapter = std::make_unique<TrackListAdapter>();
    m_listAdapter->onPlayTrack = [this](const Track& track, int position) { playTrackInContext(track, position); };
    m_listAdapter->onPlayQueuePos = [this](int pos) { playQueuePosition(pos); };
    m_listAdapter->onDeleteQueuePos = [this](int pos) { deleteQueuePosition(pos); };
    m_listAdapter->onMoveQueuePos = [this](int from, int to) { moveQueuePosition(from, to); };
    m_listAdapter->onOpenArtist = [this](const std::string& name) { openArtist(name); };
    m_listAdapter->onPlayArtist = [this](const std::string& name) { playArtist(name); };
    m_listAdapter->onPlayPlaylist = [this](const std::string& name) { clearQueueUndo(); m_worker.playPlaylist(name); };
    m_listAdapter->onShowTrackMenu = [this](const Track& track, int queuePos, Node* anchor, float offX, float offY) {
      showTrackMenu(anchor, offX, offY, track, queuePos);
    };
    m_listAdapter->onShowAlbumMenu = [this](const Album* album, Node* anchor, float offX, float offY) {
      if (album != nullptr) {
        showAlbumMenu(anchor, offX, offY, *album);
      }
    };
    m_listAdapter->onShowArtistMenu = [this](const std::string& name, Node* anchor, float offX, float offY) {
      showArtistMenu(anchor, offX, offY, name);
    };
    m_listAdapter->onShowPlaylistMenu = [this](const std::string& name, Node* anchor, float offX, float offY) {
      showPlaylistMenu(anchor, offX, offY, name);
    };
    m_listAdapter->onShowFolderMenu = [this](const std::string& path, Node* anchor, float offX, float offY) {
      showFolderMenu(anchor, offX, offY, path);
    };
    m_listAdapter->onPlayAlbumUris = [this](const std::vector<std::string>& uris) {
      if (!uris.empty()) {
        clearQueueUndo();
        m_worker.playContext(uris, 0);
      }
    };
    m_listAdapter->onToggleAlbum = [this](const std::string& albumKey) { toggleAlbumCollapsed(albumKey); };
    m_listAdapter->onOpenAlbum = [this](const std::string& albumKey, bool fromArtist) {
      m_selectedAlbumKey = albumKey;
      m_albumOpenedFromArtist = fromArtist;
      m_albumDetailScrollState = ScrollViewState{};
      m_page = Page::AlbumDetail;
      requestRebuild();
    };
    m_listAdapter->onOpenPlaylist = [this](const std::string& name) { openPlaylist(name); };
    m_listAdapter->onOpenFolder = [this](const std::string& path) { openFolder(path); };
    m_listAdapter->onPlayFolder = [this](const std::string& path) { clearQueueUndo(); m_worker.playFolder(path); };
    m_listAdapter->artPathForTrack = [this](const Track& track) { return artPathForTrack(track); };
    m_listAdapter->onNeedsArtworkForTrack = [this](const Track& track) { requestArtworkForTrack(track); };
    m_listAdapter->artPathForArtist = [this](const std::string& name) { return artPathForArtist(name); };
    m_listAdapter->onNeedsArtistArtwork = [this](const std::string& name) { requestArtistArtwork(name); };

    m_entityGridAdapter = std::make_unique<EntityGridAdapter>();
    m_entityGridAdapter->onOpenArtist = [this](const std::string& name) { openArtist(name); };
    m_entityGridAdapter->onPlayArtist = [this](const std::string& name) { playArtist(name); };
    m_entityGridAdapter->onOpenPlaylist = [this](const std::string& name) { openPlaylist(name); };
    m_entityGridAdapter->onPlayPlaylist = [this](const std::string& name) { clearQueueUndo(); m_worker.playPlaylist(name); };
    m_entityGridAdapter->onPlayTrack = [this](const Track& track, int position) { playTrackInContext(track, position); };
    m_entityGridAdapter->onOpenFolder = [this](const std::string& path) { openFolder(path); };
    m_entityGridAdapter->onPlayFolder = [this](const std::string& path) { clearQueueUndo(); m_worker.playFolder(path); };
    m_entityGridAdapter->artPathForTrack = [this](const Track& track) { return artPathForTrack(track); };
    m_entityGridAdapter->onNeedsArtworkForTrack = [this](const Track& track) { requestArtworkForTrack(track); };
    m_entityGridAdapter->artPathForArtist = [this](const std::string& name) { return artPathForArtist(name); };
    m_entityGridAdapter->onNeedsArtistArtwork = [this](const std::string& name) { requestArtistArtwork(name); };

    const auto activationGate = [this](const std::string& key) { return activationAllowed(key); };
    m_albumAdapter->activationGate = activationGate;
    m_entityGridAdapter->activationGate = activationGate;
    m_listAdapter->activationGate = activationGate;

    m_albumAdapter->onShowAlbumMenu = [this](const Album* album, Node* anchor, float offX, float offY) {
      if (album != nullptr) {
        showAlbumMenu(anchor, offX, offY, *album);
      }
    };
    m_entityGridAdapter->onShowArtistMenu = [this](const std::string& name, Node* anchor, float offX, float offY) {
      showArtistMenu(anchor, offX, offY, name);
    };
    m_entityGridAdapter->onShowPlaylistMenu = [this](const std::string& name, Node* anchor, float offX, float offY) {
      showPlaylistMenu(anchor, offX, offY, name);
    };
    m_entityGridAdapter->onShowFolderMenu = [this](const std::string& path, Node* anchor, float offX, float offY) {
      showFolderMenu(anchor, offX, offY, path);
    };
    m_entityGridAdapter->onShowTrackMenu = [this](const Track& track, int queuePos, Node* anchor, float offX,
                                                  float offY) { showTrackMenu(anchor, offX, offY, track, queuePos); };

    const auto iconPathFor = [this](const std::string& name, int targetSize) {
      return themeIconPath(name, targetSize);
    };
    m_listAdapter->iconPathFor = iconPathFor;
    m_entityGridAdapter->iconPathFor = iconPathFor;

    // Miller column adapters: clones of the main list adapter with
    // per-column folder-open / track-play context.
    for (std::size_t i = 0; i < m_millerListAdapters.size(); ++i) {
      auto clone = std::make_unique<TrackListAdapter>(*m_listAdapter);
      clone->trackColumns = nullptr;
      clone->selectedKey.clear();
      clone->focusIndex.reset();
      clone->boundRows.clear();
      clone->contextSelectedRow = nullptr;
      const std::size_t column = i;
      clone->onOpenFolder = [this, column](const std::string& path) {
        openMillerFolder(static_cast<int>(column), path);
      };
      clone->onPlayTrack = [this, column](const Track& track, int position) {
        if (column < m_millerLevels.size()) {
          m_folderPath = m_millerLevels[column].path;
        }
        playTrackInContext(track, position);
      };
      m_millerListAdapters[i] = std::move(clone);
    }
    m_artistImagesEnabled = loadArtistImagesEnabled();
    m_artistArtwork.setEnabled(m_artistImagesEnabled);
    m_sidebarWidth = loadSidebarWidthSetting();
    std::weak_ptr<void> artistGuard = m_aliveGuard;
    m_artistArtwork.setCallback([this, guard = artistGuard](ArtistArtworkUpdate update) mutable {
      DeferredCall::callLater([this, guard, update = std::move(update)]() mutable {
        if (guard.expired()) {
          return;
        }
        applyArtistArtwork(std::move(update));
      });
    });
    m_nextRefresh = std::chrono::steady_clock::now() + kRefreshInterval;
    if (const char* startPage = std::getenv("MPDPLAYER_START_PAGE"); startPage != nullptr) {
      const std::string_view name = startPage;
      if (name == "Artists") {
        m_page = Page::Artists;
      } else if (name == "Tracks") {
        m_page = Page::Tracks;
      } else if (name == "Playlists") {
        m_page = Page::Playlists;
      } else if (name == "Folders") {
        m_page = Page::Folders;
      } else if (name == "Queue") {
        m_page = Page::Queue;
      } else if (name == "Settings") {
        m_settingsDialogOpen = true;
        m_settingsDialogJustOpened = true;
      } else if (name == "NowPlaying") {
        m_page = Page::NowPlaying;
      }
    }
    if (const char* album = std::getenv("MPDPLAYER_TEST_OPEN_ALBUM"); album != nullptr && album[0] != '\0') {
      m_testOpenAlbum = album;
      m_page = Page::AlbumDetail;
    }
    if (const char* artist = std::getenv("MPDPLAYER_TEST_ARTIST"); artist != nullptr && artist[0] != '\0') {
      m_testArtist = artist;
    }
    if (const char* folder = std::getenv("MPDPLAYER_TEST_FOLDER"); folder != nullptr && folder[0] != '\0') {
      m_testFolder = folder;
      m_folderPath = folder;
      m_page = Page::Folders;
    }
    // Apply the active Noctalia palette before the first build; the
    // fallback from main() stays in place when there is none.
    m_paletteWatcher.poll();
    m_searchHistory = loadSearchHistoryFile();
    for (const KeyAction action : {KeyAction::TogglePause, KeyAction::Next, KeyAction::Previous,
                                   KeyAction::GlobalSearch, KeyAction::Back, KeyAction::Undo, KeyAction::Redo}) {
      if (const auto saved = getSetting(settingKeyFor(action))) {
        const KeyBinding parsed = parseBinding(*saved);
        if (parsed.sym != 0) {
          bindingRef(action) = parsed;
        }
      }
    }
    if (const auto saved = getSetting("view.albums")) {
      m_albumsListView = *saved == "list";
    }
    if (const auto saved = getSetting("view.artists")) {
      m_artistsGridView = *saved == "grid";
    }
    if (const auto saved = getSetting("view.playlists")) {
      m_playlistsGridView = *saved == "grid";
    }
    if (const auto saved = getSetting("view.folders")) {
      m_foldersViewMode = *saved == "grid" ? 0 : *saved == "miller" ? 2 : 1;
    }
    const auto loadSort = [](const char* key, SortSpec& spec) {
      if (const auto saved = getSetting(key)) {
        const std::size_t colon = saved->rfind(':');
        if (colon != std::string::npos) {
          spec.field = saved->substr(0, colon);
          spec.descending = saved->substr(colon + 1) == "desc";
        }
      }
    };
    loadSort(sortSettingKey(Page::Albums), m_albumsSort);
    loadSort(sortSettingKey(Page::Artists), m_artistsSort);
    loadSort(sortSettingKey(Page::Tracks), m_tracksSort);
    loadSort(sortSettingKey(Page::Playlists), m_playlistsSort);
    loadSort(sortSettingKey(Page::Folders), m_foldersSort);
    m_trackColumns = defaultTrackColumns();
    if (const auto saved = getSetting("columns.tracks")) {
      std::size_t start = 0;
      while (start <= saved->size()) {
        const std::size_t comma = saved->find(',', start);
        const std::string entry = saved->substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        const std::size_t colon = entry.rfind(':');
        if (colon != std::string::npos) {
          const std::string id = entry.substr(0, colon);
          try {
            const float width = std::stof(entry.substr(colon + 1));
            for (auto& def : m_trackColumns) {
              if (def.id == id) {
                def.width = width;
              }
            }
          } catch (const std::exception&) {
          }
        }
        if (comma == std::string::npos) {
          break;
        }
        start = comma + 1;
      }
    }
    m_listAdapter->trackColumns = &m_trackColumns;
    if (const auto saved = getSetting("view.gridZoom")) {
      try {
        m_gridZoomStep = std::clamp(std::stoi(*saved), 0, 6);
      } catch (const std::exception&) {
      }
    }
    if (const auto saved = getSetting("sidebar.hidden")) {
      static constexpr std::pair<const char*, Page> kNavNames[] = {
          {"Albums", Page::Albums},
          {"Artists", Page::Artists},
          {"Tracks", Page::Tracks},
          {"Folders", Page::Folders},
          {"Playlists", Page::Playlists},
      };
      std::size_t start = 0;
      while (start <= saved->size()) {
        const std::size_t comma = saved->find(',', start);
        const std::string name = saved->substr(start, comma == std::string::npos ? std::string::npos : comma - start);
        for (const auto& [label, page] : kNavNames) {
          if (name == label) {
            m_hiddenNavPages.insert(page);
          }
        }
        if (comma == std::string::npos) {
          break;
        }
        start = comma + 1;
      }
    } else {
      // No saved sidebar.hidden yet (fresh install): Playlists are
      // experimental and hidden by default. The default is in-memory
      // only until the user toggles any sidebar tab, at which point
      // setNavPageHidden persists the full list (including this).
      m_hiddenNavPages.insert(Page::Playlists);
    }
  }

  Application::~Application() {
    if (m_mpris != nullptr) {
      m_mpris->stop();
    }
    if (m_surface != nullptr) {
      m_inputDispatcher.pointerLeave();
      m_inputDispatcher.setSceneRoot(nullptr);
      m_surface->setSceneRoot(nullptr);
    }
    m_sceneRoot.reset();
    m_surface.reset();
    m_worker.setUpdateCallback(nullptr);
    m_worker.stop();
  }

  int Application::run() {
    initLogFile();
    initLogLevelFromEnvironment();
    migrateLegacyStateDir();
    kLog.info("sirinia {} starting", SIRINIA_VERSION);

    if (!m_wayland.connect()) {
      kLog.error("failed to connect to Wayland display");
      return 1;
    }
    if (!m_wayland.hasXdgShell()) {
      kLog.error("compositor does not provide xdg-shell");
      return 1;
    }

    m_glShared.initialize(m_wayland.display(), true);
    m_renderContext.initialize(m_glShared);
    m_renderContext.setAsyncTextureCache(&m_asyncTextures);
    if (!m_glShared.hasSharedContext()) {
      m_asyncTextures.setMakeCurrentCallback([this] { m_renderContext.backend().makeCurrentNoSurface(); });
    }
    m_asyncTextures.initialize(m_glShared.hasSharedContext() ? &m_glShared : nullptr);

    std::weak_ptr<void> guard = m_aliveGuard;
    m_worker.setUpdateCallback([this, guard](WorkerUpdate update) mutable {
      if (guard.expired()) {
        return;
      }
      applyWorkerUpdate(std::move(update));
    });
    m_worker.start();
    m_worker.requestLoad();
    initMpris();
    if (m_settingsDialogOpen) {
      m_worker.loadOutputs();
    }

    m_wayland.setPointerEventCallback([this](const PointerEvent& event) { onPointerEvent(event); });
    m_wayland.setKeyboardEventCallback([this](const KeyboardEvent& event) { onKeyboardEvent(event); });
    m_inputDispatcher.setHoverChangeCallback(
        [this](InputArea* /*oldArea*/, InputArea* newArea) { onTooltipHoverChanged(newArea); });

    wl_output* output = m_wayland.lastPointerOutput();
    if (output == nullptr && !m_wayland.outputs().empty()) {
      output = m_wayland.outputs().front().output;
    }
    m_output = output;

    m_surface = std::make_unique<ToplevelSurface>(m_wayland);
    m_surface->setRenderContext(&m_renderContext);
    m_surface->setAnimationManager(&m_animations);
    m_surface->setClosedCallback([this] { m_shutdown = true; });
    m_surface->setOutputChangedCallback([this](wl_output* current) {
      m_output = current;
      requestLayout();
    });
    m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { requestLayout(); });
    m_surface->setPrepareFrameCallback([this](bool needsUpdate, bool needsLayout) {
      prepareFrame(needsUpdate, needsLayout);
    });
    m_surface->setUpdateCallback([] {});
    m_surface->setDebugName("sirinia");

    const ToplevelSurfaceConfig config{
        .width = 1200,
        .height = 800,
        .minWidth = 720,
        .minHeight = 500,
        .title = "Sirinia",
        .appId = "sirinia",
    };
    if (!m_surface->initialize(output, config)) {
      kLog.error("failed to create toplevel window");
      m_worker.stop();
      return 1;
    }
    m_surface->setOpaque(true);

    const auto dispatchPending = [this]() -> int {
      try {
        return wl_display_dispatch_pending(m_wayland.display());
      } catch (const std::exception& e) {
        kLog.error("exception in Wayland handler: {}", e.what());
        return 0;
      }
    };

    while (!m_shutdown) {
      for (auto& fn : DeferredCall::takePending()) {
        if (fn) {
          fn();
        }
      }

      const auto now = std::chrono::steady_clock::now();
      if (now >= m_nextRefresh) {
        m_worker.requestRefresh();
        if (m_paletteWatcher.poll()) {
          m_rebuildRequested = true;
          requestLayout();
        }
        m_nextRefresh = now + kRefreshInterval;
      }
      if (m_searchPending && now >= m_searchDeadline) {
        m_searchPending = false;
        rebuildVisibleAlbums();
        applySearchFilters();
      }
      if (m_clearArmed && now >= m_clearArmDeadline) {
        m_clearArmed = false;
        if (m_page == Page::Queue) {
          requestRebuild();
        }
      }
      if (m_globalSearchPending && now >= m_globalSearchDeadline) {
        m_globalSearchPending = false;
        applyGlobalSearch();
        rebuildSearchResultsPanel();
      }
      if (m_tooltipPending && now >= m_tooltipDeadline) {
        m_tooltipPending = false;
        showTooltip();
      }
      if (m_tooltipVisible) {
        refreshTooltip();
      }
      if (m_volumePopupShowPending) {
        m_volumePopupShowPending = false;
        showVolumePopup();
      }
      if (m_volumePopupHidePending && now >= m_volumePopupHideDeadline) {
        hideVolumePopup();
      }
      if (m_volumePopupVisible) {
        refreshVolumePopup();
      }

      while (wl_display_prepare_read(m_wayland.display()) != 0) {
        if (dispatchPending() < 0) {
          m_shutdown = true;
          break;
        }
      }
      if (m_shutdown) {
        break;
      }

      int flushResult = 0;
      do {
        flushResult = wl_display_flush(m_wayland.display());
      } while (flushResult < 0 && errno == EINTR);
      const bool flushBlocked = flushResult < 0 && errno != EAGAIN;
      if (flushResult < 0 && errno != EAGAIN) {
        wl_display_cancel_read(m_wayland.display());
        kLog.error("failed to flush Wayland display");
        break;
      }
      (void)flushBlocked;

      std::vector<pollfd> fds;
      short waylandEvents = POLLIN;
      if (flushResult < 0) {
        waylandEvents = static_cast<short>(waylandEvents | POLLOUT);
      }
      fds.push_back(pollfd{.fd = wl_display_get_fd(m_wayland.display()), .events = waylandEvents, .revents = 0});
      const int deferredFd = DeferredCall::wakeFd();
      std::size_t deferredIndex = fds.size();
      if (deferredFd >= 0) {
        fds.push_back(pollfd{.fd = deferredFd, .events = POLLIN, .revents = 0});
      } else {
        deferredIndex = fds.size();
      }
      const std::size_t asyncStart = fds.size();
      m_asyncTextures.addPollFds(fds);

      int timeoutMs = 250;
      if (Surface::hasPendingFrameWork() || Surface::hasPendingRenders()) {
        timeoutMs = 0;
      }
      const int pollResult = ::poll(fds.data(), fds.size(), timeoutMs);
      if (pollResult < 0) {
        wl_display_cancel_read(m_wayland.display());
        if (errno == EINTR) {
          continue;
        }
        kLog.error("poll failed");
        break;
      }

      // Retry a blocked flush now that the socket may be writable again.
      if (flushResult < 0 && (fds[0].revents & POLLOUT) != 0) {
        do {
          flushResult = wl_display_flush(m_wayland.display());
        } while (flushResult < 0 && errno == EINTR);
        if (flushResult < 0 && errno != EAGAIN) {
          wl_display_cancel_read(m_wayland.display());
          kLog.error("failed to flush Wayland display after POLLOUT");
          break;
        }
      }

      const bool waylandReadable = (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) != 0;
      if (waylandReadable) {
        if (wl_display_read_events(m_wayland.display()) < 0) {
          kLog.error("failed to read Wayland events");
          break;
        }
      } else {
        wl_display_cancel_read(m_wayland.display());
      }
      if (dispatchPending() < 0) {
        kLog.error("failed to dispatch Wayland events");
        break;
      }
      if ((fds[0].revents & (POLLHUP | POLLERR)) != 0) {
        kLog.info("Wayland display closed");
        break;
      }

      if (deferredFd >= 0 && deferredIndex < fds.size() && (fds[deferredIndex].revents & POLLIN) != 0) {
        DeferredCall::drainWakeFd();
      }
      bool asyncReady = false;
      for (std::size_t i = asyncStart; i < fds.size(); ++i) {
        if (fds[i].revents != 0) {
          asyncReady = true;
          break;
        }
      }
      if (asyncReady) {
        m_asyncTextures.dispatch(fds, asyncStart);
      }

      Surface::drainPendingFrameWork();
      Surface::drainPendingRenders();
    }

    m_worker.stop();
    if (m_surface != nullptr) {
      m_inputDispatcher.pointerLeave();
      m_inputDispatcher.setSceneRoot(nullptr);
      m_surface->setSceneRoot(nullptr);
    }
    m_sceneRoot.reset();
    m_surface.reset();
    kLog.info("sirinia shutdown");
    return 0;
  }

  void Application::prepareFrame(bool needsUpdate, bool needsLayout) {
    (void)needsUpdate;
    if (m_surface == nullptr) {
      return;
    }
    const std::uint32_t width = m_surface->width();
    const std::uint32_t height = m_surface->height();
    if (width == 0 || height == 0) {
      return;
    }
    m_renderContext.makeCurrent(m_surface->renderTarget());
    m_renderer = &m_surface->renderTarget().renderer();
    if (m_albumAdapter != nullptr) {
      m_albumAdapter->renderer = m_renderer;
    }
    if (m_entityGridAdapter != nullptr) {
      m_entityGridAdapter->renderer = m_renderer;
    }

    const bool firstBuild = m_sceneRoot == nullptr;
    const bool sizeChanged = !firstBuild && (m_lastWidth != width || m_lastHeight != height);
    if (firstBuild || m_rebuildRequested) {
      UiPhaseScope phase(UiPhase::Layout);
      m_inputDispatcher.stashTabFocus();
      buildScene(width, height);
      m_inputDispatcher.restoreStashedTabFocus();
      m_rebuildRequested = false;
    } else if ((needsLayout || sizeChanged) && m_sceneRoot != nullptr) {
      UiPhaseScope phase(UiPhase::Layout);
      const auto w = static_cast<float>(width);
      const auto h = static_cast<float>(height);
      m_sceneRoot->setSize(w, h);
      if (m_background != nullptr) {
        m_background->setSize(w, h);
      }
      if (m_mainColumn != nullptr) {
        m_mainColumn->setSize(w, h);
      }
      m_sceneRoot->layout(*m_renderer);
      syncSidebarHandle();
    }
    m_lastWidth = width;
    m_lastHeight = height;
  }

  void Application::applyWorkerUpdate(WorkerUpdate update) {
    switch (update.kind) {
    case WorkerUpdate::Kind::Library: {
      m_library = std::move(update.library);
      m_artists = summarizeArtists(m_library.albums);
      if (!m_testAlbumApplied && !m_testOpenAlbum.empty()) {
        m_testAlbumApplied = true;
        for (const auto& album : m_library.albums) {
          if (album.title.find(m_testOpenAlbum) != std::string::npos) {
            m_selectedAlbumKey = album.key;
            break;
          }
        }
      }
      if (!m_testAlbumApplied && !m_testArtist.empty()) {
        m_testAlbumApplied = true;
        m_selectedArtist = m_testArtist;
        m_page = Page::ArtistDetail;
      }
      rebuildVisibleAlbums();
      applySearchFilters();
      rebuildArtistDetail();
      if (!m_selectedArtist.empty() &&
          std::ranges::none_of(m_artists, [this](const ArtistInfo& artist) { return artist.name == m_selectedArtist; })) {
        m_selectedArtist.clear();
        rebuildArtistDetail();
        if (m_page == Page::ArtistDetail) {
          m_page = Page::Artists;
        }
      }
      m_folderCache.clear();
      m_folderRequestedFor.reset();
      m_folderLoaded = false;
      // Missing artwork gets one retry per library load (e.g. after
      // reconnecting once cover files were added); hits stay cached.
      m_artRequested.clear();
      m_artFailed.clear();
      if (m_page == Page::Folders) {
        requestFolderListing(m_folderPath);
      }
      if (m_selectedAlbumKey.empty() == false && findAlbum(m_selectedAlbumKey) == nullptr) {
        m_selectedAlbumKey.clear();
        if (m_page == Page::AlbumDetail) {
          m_page = (m_albumOpenedFromArtist && !m_selectedArtist.empty()) ? Page::ArtistDetail : Page::Albums;
          m_albumOpenedFromArtist = false;
        }
      }
      if (m_globalSearchOpen) {
        applyGlobalSearch();
        rebuildSearchResultsPanel();
      }
      m_rebuildRequested = true;
      if (m_surface != nullptr) {
        m_surface->requestLayout();
      }
      break;
    }
    case WorkerUpdate::Kind::Playback: {
      bool queueChanged = update.playback.queueVersion != m_playback.queueVersion ||
          update.playback.queue.size() != m_playback.queue.size();
      if (!queueChanged && update.playback.queue.size() == m_playback.queue.size()) {
        for (std::size_t i = 0; i < update.playback.queue.size(); ++i) {
          if (update.playback.queue[i].uri != m_playback.queue[i].uri ||
              update.playback.queue[i].id != m_playback.queue[i].id) {
            queueChanged = true;
            break;
          }
        }
      }
      const bool wasUpdating = m_playback.updatingDb != 0;
      const bool nowUpdating = update.playback.updatingDb != 0;
      const bool songChanged = update.playback.songId != m_playback.songId ||
          update.playback.songPos != m_playback.songPos || update.playback.state != m_playback.state;
      m_playback = std::move(update.playback);
      syncPlaybackBar();
      refreshStatusLabels();
      if (nowUpdating) {
        m_databaseUpdateState = DatabaseUpdateState::Running;
      } else if (wasUpdating) {
        m_databaseUpdateState = DatabaseUpdateState::Done;
        m_worker.requestLoad();
      }
      if (wasUpdating != nowUpdating && m_settingsDialogOpen) {
        m_rebuildRequested = true;
        requestLayout();
      }
      if ((queueChanged || songChanged) && m_page == Page::Queue) {
        m_rebuildRequested = true;
        requestLayout();
      }
      break;
    }
    case WorkerUpdate::Kind::Artwork: {
      if (update.artOk) {
        m_artByKey[update.artKey] = update.artPath;
      } else {
        m_artFailed.insert(update.artKey);
      }
      if (m_albumGrid != nullptr) {
        for (std::size_t i = 0; i < m_visibleAlbums.size(); ++i) {
          if (m_visibleAlbums[i]->key == update.artKey) {
            m_albumGrid->notifyItemChanged(i);
            break;
          }
        }
      }
      syncPlaybackBar();
      if (m_page == Page::AlbumDetail && m_selectedAlbumKey == update.artKey) {
        m_rebuildRequested = true;
        requestLayout();
      }
      if (m_page == Page::ArtistDetail) {
        for (const Track& track : m_artistTracks) {
          if (track.uri == update.artKey) {
            m_rebuildRequested = true;
            requestLayout();
            break;
          }
        }
      }
      // Refresh every row showing this exact track (keys are per-track;
      // duplicates in a playlist share the URI and still match).
      if (m_listView != nullptr && m_listAdapter != nullptr) {
        if (m_listAdapter->mode == TrackListMode::Folders && m_listAdapter->folder != nullptr) {
          const auto& tracks = m_listAdapter->folder->tracks;
          for (std::size_t i = 0; i < tracks.size(); ++i) {
            if (artKeyForTrack(tracks[i]) == update.artKey) {
              m_listView->notifyItemChanged(m_listAdapter->folder->subfolders.size() + i);
            }
          }
        } else if (m_listAdapter->mode != TrackListMode::Artists &&
                   m_listAdapter->mode != TrackListMode::Playlists && m_listAdapter->tracks != nullptr) {
          const auto& tracks = *m_listAdapter->tracks;
          for (std::size_t i = 0; i < tracks.size(); ++i) {
            if (artKeyForTrack(tracks[i]) == update.artKey) {
              m_listView->notifyItemChanged(i);
            }
          }
        }
      }
      break;
    }
    case WorkerUpdate::Kind::FolderListingUpdate: {
      if (!update.folderOk) {
        if (update.folder.path == m_folderPath) {
          m_folderRequestedFor.reset();
          m_folderLoaded = false;
          m_folderError = update.folderError.empty()
              ? "Could not load folder."
              : std::format("Could not load folder: {}", update.folderError);
          m_rebuildRequested = true;
          requestLayout();
        }
        m_millerRequested.erase(update.folder.path);
        if (m_page == Page::Folders && m_foldersViewMode == 2) {
          m_rebuildRequested = true;
          requestLayout();
        }
        break;
      }
      m_folderCache[update.folder.path] = update.folder;
      m_millerRequested.erase(update.folder.path);
      if (update.folder.path == m_folderPath) {
        adoptFolderListing(update.folder);
        m_rebuildRequested = true;
        requestLayout();
      } else if (m_page == Page::Folders && m_foldersViewMode == 2) {
        m_rebuildRequested = true;
        requestLayout();
      }
      break;
    }
    case WorkerUpdate::Kind::OutputsUpdate: {
      if (update.outputsOk) {
        m_audioOutputs = std::move(update.outputs);
        m_audioOutputsLoaded = true;
        m_audioOutputsError.clear();
      } else {
        m_audioOutputsLoaded = false;
        m_audioOutputsError = "Audio outputs unavailable.";
      }
      if (m_settingsDialogOpen) {
        m_rebuildRequested = true;
        requestLayout();
      }
      break;
    }
    case WorkerUpdate::Kind::PlaylistTracks:
      if (update.playlistName == m_selectedPlaylist) {
        m_playlistTracks = std::move(update.playlistTracks);
        m_playlistTracksLoaded = true;
        m_rebuildRequested = true;
        requestLayout();
      }
      break;
    }
  }

  void Application::requestLayout() {
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  }

  void Application::requestRebuild() {
    m_rebuildRequested = true;
    requestLayout();
  }

  void Application::openQueueView() {
    // Fresh find + disarmed Clear on every visit (the queue query is
    // an overlay-local search, cleared on open/close like other
    // pages' tab-switch clearing).
    m_queueQuery.clear();
    m_searchExpanded = false;
    m_clearArmed = false;
    if (m_page != Page::Queue) {
      m_pageBeforeOverlay = m_page;
      m_page = Page::Queue;
    }
    requestRebuild();
  }

  void Application::closeQueueView() {
    m_queueQuery.clear();
    m_searchExpanded = false;
    m_clearArmed = false;
    if (m_page == Page::Queue) {
      m_page = m_pageBeforeOverlay;
    }
    requestRebuild();
  }

  void Application::showEntityMenu(Node* anchor, float offsetX, float offsetY, std::vector<EntityMenuItem> items) {
    if (anchor == nullptr || m_sceneRoot == nullptr || m_renderer == nullptr || items.empty()) {
      return;
    }
    hideEntityMenu();
    const float sceneW = m_sceneRoot->width();
    const float sceneH = m_sceneRoot->height();

    auto overlay = ui::inputArea({
        .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
        .hitShape = InputArea::HitShape::Rect,
        .width = sceneW,
        .height = sceneH,
        .zIndex = 999,
        .participatesInLayout = false,
        .onClick = [this](const InputArea::PointerData&) {
          // Deferred: destroying the menu (and this overlay area) during
          // click dispatch would free the captured area mid-release.
          DeferredCall::callLater([this] { hideEntityMenu(); });
        },
        .configure = [](InputArea& inputArea) { inputArea.setTabStop(false); },
    });
    m_menuOverlayNode = static_cast<Node*>(m_sceneRoot->addChild(std::move(overlay)));

    auto menu = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 2.0F,
        .paddingV = 6.0F,
        .paddingH = 6.0F,
        .fill = colorSpecFromRole(ColorRole::SurfaceContainerHigh),
        .styleRadius = Style::radiusMd,
        .border = colorSpecFromRole(ColorRole::OutlineVariant),
        .width = 240.0F,
        .participatesInLayout = false,
    });
    menu->setZIndex(1000);
    for (EntityMenuItem& item : items) {
      auto props = ui::ButtonProps{
          .text = item.label,
          .enabled = item.enabled,
          .contentAlign = ButtonContentAlign::Start,
          .variant = item.danger ? ButtonVariant::Destructive : ButtonVariant::Ghost,
          .minHeight = 36.0F,
          .styleRadius = Style::radiusSm,
          .onClick = [this, action = std::move(item.action)] {
            // Deferred: see overlay note — never destroy the menu (or
            // run rebuilding actions) inside click dispatch.
            DeferredCall::callLater([this, action = std::move(action)] {
              hideEntityMenu();
              if (action) {
                action();
              }
            });
          },
          .configure = [](Button& button) { button.setTabStop(false); },
      };
      if (!item.glyph.empty()) {
        props.glyph = item.glyph;
      }
      menu->addChild(ui::button(std::move(props)));
    }
    menu->measure(*m_renderer, LayoutConstraints::unconstrained());
    const float menuW = menu->width();
    const float menuH = menu->height();
    m_menuNode = static_cast<Node*>(m_sceneRoot->addChild(std::move(menu)));
    m_menuNode->layout(*m_renderer);

    float anchorX = 0.0F;
    float anchorY = 0.0F;
    Node::mapToScene(anchor, offsetX, offsetY, anchorX, anchorY);
    float x = std::clamp(anchorX - menuW, 4.0F, std::max(4.0F, sceneW - menuW - 4.0F));
    float y = anchorY;
    if (y + menuH > sceneH - 4.0F) {
      y = std::max(4.0F, anchorY - offsetY - menuH - 8.0F);
    }
    y = std::clamp(y, 4.0F, std::max(4.0F, sceneH - menuH - 4.0F));
    m_menuNode->setPosition(x, y);

    m_menuVisible = true;
    requestLayout();
  }

  void Application::hideEntityMenu() {
    m_menuVisible = false;
    if (m_menuNode != nullptr && m_menuNode->parent() != nullptr) {
      m_menuWidget = m_menuNode->parent()->removeChild(m_menuNode);
    }
    if (m_menuOverlayNode != nullptr && m_menuOverlayNode->parent() != nullptr) {
      m_menuOverlayWidget = m_menuOverlayNode->parent()->removeChild(m_menuOverlayNode);
    }
    m_menuWidget.reset();
    m_menuOverlayWidget.reset();
    m_menuNode = nullptr;
    m_menuOverlayNode = nullptr;
  }

  void Application::showTrackMenu(Node* anchor, float offsetX, float offsetY, const Track& track, int queuePos) {
    std::vector<EntityMenuItem> items;
    if (queuePos >= 0) {
      // Queue row: removal lives here now that rows have no trash
      // button (callers pass the real queue position, -1 elsewhere).
      items.push_back({"Remove from queue", "trash", true, true,
                       [this, queuePos] { deleteQueuePosition(queuePos); }});
    }
    items.push_back({"Add to queue", "playlist-add", false, true,
                     [this, track] { addTrackToQueue(track); }});
    if (!track.displayArtist().empty()) {
      items.push_back({"Open artist", "microphone", false, true,
                       [this, track] { openArtist(track.displayArtist()); }});
    }
    items.push_back({"Track information", "info-circle", false, true,
                     [this, track] {
                       m_npOverrideTrack = track;
                       openNowPlayingView();
                     }});
    {
      const std::filesystem::path local = localPathForTrack(track);
      std::error_code ec;
      if (!local.empty() && std::filesystem::is_regular_file(local, ec)) {
        items.push_back({"Show in file manager", "folder", false, true, [this, track] { showTrackInFileManager(track); }});
      }
    }
    showEntityMenu(anchor, offsetX, offsetY, std::move(items));
  }

  void Application::showAlbumMenu(Node* anchor, float offsetX, float offsetY, const Album& album) {
    std::vector<EntityMenuItem> items;
    items.push_back({"Add to queue", "playlist-add", false, !album.tracks.empty(),
                     [this, album] { addAlbumToQueue(album); }});
    showEntityMenu(anchor, offsetX, offsetY, std::move(items));
  }

  void Application::showArtistMenu(Node* anchor, float offsetX, float offsetY, const std::string& name) {
    std::vector<EntityMenuItem> items;
    items.push_back({"Add to queue", "playlist-add", false, true,
                     [this, name] { addArtistToQueue(name); }});
    showEntityMenu(anchor, offsetX, offsetY, std::move(items));
  }

  void Application::showPlaylistMenu(Node* anchor, float offsetX, float offsetY, const std::string& name) {
    std::vector<EntityMenuItem> items;
    items.push_back({"Add to queue", "playlist-add", false, true,
                     [this, name] { addPlaylistToQueue(name); }});
    showEntityMenu(anchor, offsetX, offsetY, std::move(items));
  }

  void Application::showFolderMenu(Node* anchor, float offsetX, float offsetY, const std::string& path) {
    std::vector<EntityMenuItem> items;
    items.push_back({"Add to queue", "playlist-add", false, true,
                     [this, path] { addFolderToQueue(path); }});
    showEntityMenu(anchor, offsetX, offsetY, std::move(items));
  }

  void Application::sidebarHandlePressed(float sceneX) {
    m_sidebarDragging = true;
    m_sidebarDragStartX = sceneX;
    m_sidebarDragStartWidth = m_sidebarWidth;
  }

  void Application::sidebarHandleMoved(float sceneX) {
    if (!m_sidebarDragging || m_sidebarNode == nullptr) {
      return;
    }
    const float width = std::clamp(m_sidebarDragStartWidth + (sceneX - m_sidebarDragStartX), 48.0F, 160.0F);
    if (width == m_sidebarWidth) {
      return;
    }
    m_sidebarWidth = width;
    m_sidebarNode->setSize(width, m_sidebarNode->height());
    syncSidebarHandle();
    saveSidebarWidthSetting(width);
    requestLayout();
  }

  void Application::syncSidebarHandle() {
    if (m_sidebarHandle != nullptr && m_sidebarNode != nullptr) {
      m_sidebarHandle->setFrameSize(10.0F, m_sidebarNode->height());
      m_sidebarHandle->setPosition(m_sidebarNode->width() - 5.0F, 0.0F);
    }
  }

  void Application::toggleQueueView() {
    if (m_page == Page::Queue) {
      closeQueueView();
    } else {
      openQueueView();
    }
  }

  void Application::openNowPlayingView() {
    if (m_page != Page::NowPlaying) {
      m_pageBeforeOverlay = m_page;
      m_page = Page::NowPlaying;
    }
    requestRebuild();
  }

  void Application::closeNowPlayingView() {
    m_npOverrideTrack.reset();
    if (m_page == Page::NowPlaying) {
      m_page = m_pageBeforeOverlay;
    }
    requestRebuild();
  }

  void Application::toggleNowPlayingView() {
    m_npOverrideTrack.reset();
    if (m_page == Page::NowPlaying) {
      closeNowPlayingView();
    } else {
      openNowPlayingView();
    }
  }

  void Application::goToPage(Page page) {
    if (page == Page::Settings) {
      openSettingsDialog();
      return;
    }
    // Switching sidebar tabs clears contextual searches so a stale
    // filter doesn't resurrect on return. Coming from the Queue /
    // track-details overlays preserves the underlying section's state.
    const bool fromOverlay = m_page == Page::Queue || m_page == Page::NowPlaying;
    if (!fromOverlay && page != m_page) {
      m_albumsQuery.clear();
      m_artistsQuery.clear();
      m_tracksQuery.clear();
      m_foldersQuery.clear();
      m_playlistsQuery.clear();
      applySearchFilters();
    }
    m_page = page;
    if (page != Page::NowPlaying) {
      m_npOverrideTrack.reset();
    }
    m_searchExpanded = false;
    m_clearArmed = false;
    if (page == Page::Albums) {
      m_artistFilter.clear();
      rebuildVisibleAlbums();
      m_albumScrollState = ScrollViewState{};
    }
    if (page == Page::Folders) {
      requestFolderListing(m_folderPath);
    }
    if (page == Page::Settings) {
      m_worker.loadOutputs();
    }
    m_rebuildRequested = true;
    requestLayout();
  }

  void Application::rebuildVisibleAlbums() {
    m_visibleAlbums.clear();
    for (const auto& album : m_library.albums) {
      if ((m_artistFilter.empty() || album.artist == m_artistFilter) &&
          (m_albumsQuery.empty() || containsSearchText(album.title, m_albumsQuery) ||
           containsSearchText(album.artist, m_albumsQuery))) {
        m_visibleAlbums.push_back(&album);
      }
    }
    sortAlbumPtrs(m_visibleAlbums, m_albumsSort);
  }

  const Album* Application::findAlbum(const std::string& key) const {
    for (const auto& album : m_library.albums) {
      if (album.key == key) {
        return &album;
      }
    }
    return nullptr;
  }

  void Application::openAlbumAt(std::size_t visibleIndex) {
    if (visibleIndex >= m_visibleAlbums.size()) {
      return;
    }
    m_selectedAlbumKey = m_visibleAlbums[visibleIndex]->key;
    m_albumOpenedFromArtist = false;
    m_albumDetailScrollState = ScrollViewState{};
    m_page = Page::AlbumDetail;
    requestArtworkFor(*m_visibleAlbums[visibleIndex]);
    requestRebuild();
  }

  void Application::playTrackInContext(const Track& track, int position) {
    const auto urisOfList = [](const std::vector<Track>& tracks) {
      std::vector<std::string> uris;
      uris.reserve(tracks.size());
      for (const Track& item : tracks) {
        uris.push_back(item.uri);
      }
      return uris;
    };
    const auto playList = [this, &track, position](std::vector<std::string> uris) {
      if (uris.empty()) {
        return;
      }
      int start = 0;
      if (position >= 0 && position < static_cast<int>(uris.size()) && uris[static_cast<std::size_t>(position)] == track.uri) {
        start = position;
      } else {
        for (std::size_t i = 0; i < uris.size(); ++i) {
          if (uris[i] == track.uri) {
            start = static_cast<int>(i);
            break;
          }
        }
      }
      clearQueueUndo();
      m_worker.playContext(std::move(uris), start);
    };
    switch (m_page) {
    case Page::AlbumDetail:
      if (const Album* album = findAlbum(m_selectedAlbumKey)) {
        playList(urisOfList(album->tracks));
      }
      return;
    case Page::ArtistDetail:
      playList(urisOfList(m_artistTracks));
      return;
    case Page::PlaylistDetail:
      playList(urisOfList(m_playlistTracks));
      return;
    case Page::Folders:
      // Parent folder context is resolved recursively by the worker.
      clearQueueUndo();
      m_worker.playFolder(m_folderPath, track.uri);
      return;
    case Page::Tracks:
      // Displayed (filtered/sorted) library order is the context.
      playList(urisOfList(m_visibleTracks));
      return;
    default:
      playList(urisOfList(m_library.allTracks));
      return;
    }
  }

  std::vector<std::string> Application::artistCollectionUris(const std::string& name) const {
    std::vector<std::string> uris;
    for (const Track& track : m_library.allTracks) {
      if (trackCreditsArtist(track, name)) {
        uris.push_back(track.uri);
      }
    }
    return uris;
  }

  void Application::playArtist(const std::string& name) {
    std::vector<std::string> uris = artistCollectionUris(name);
    if (!uris.empty()) {
      clearQueueUndo();
      m_worker.playContext(std::move(uris), 0);
    }
  }

  void Application::addTrackToQueue(const Track& track) {
    if (!track.uri.empty()) {
      m_worker.addToQueue({track.uri});
    }
  }

  void Application::addAlbumToQueue(const Album& album) {
    std::vector<std::string> uris;
    uris.reserve(album.tracks.size());
    for (const Track& track : album.tracks) {
      uris.push_back(track.uri);
    }
    if (!uris.empty()) {
      m_worker.addToQueue(std::move(uris));
    }
  }

  void Application::addArtistToQueue(const std::string& name) {
    std::vector<std::string> uris = artistCollectionUris(name);
    if (!uris.empty()) {
      m_worker.addToQueue(std::move(uris));
    }
  }

  void Application::addPlaylistToQueue(const std::string& name) { m_worker.addPlaylistToQueue(name); }

  void Application::addFolderToQueue(const std::string& path) { m_worker.addFolderToQueue(path); }

  void Application::playLibraryTrack(const Track& track) {
    // Global-search activation: whole-library context, independent of
    // the page underneath the search overlay.
    std::vector<std::string> uris;
    uris.reserve(m_library.allTracks.size());
    int start = 0;
    for (std::size_t i = 0; i < m_library.allTracks.size(); ++i) {
      if (m_library.allTracks[i].uri == track.uri && start == 0) {
        start = static_cast<int>(i);
      }
      uris.push_back(m_library.allTracks[i].uri);
    }
    if (uris.empty()) {
      uris = {track.uri};
    }
    clearQueueUndo();
    m_worker.playContext(std::move(uris), start);
  }

  void Application::playQueuePosition(int pos) {
    if (pos >= 0) {
      m_worker.playQueuePos(pos);
    }
  }

  void Application::deleteQueuePosition(int pos) {
    const int length = static_cast<int>(m_playback.queue.size());
    if (pos < 0 || pos >= length) {
      return;
    }
    QueueUndoAction action;
    action.kind = QueueUndoAction::Kind::Delete;
    action.pos = pos;
    action.uri = m_playback.queue[static_cast<std::size_t>(pos)].uri;
    recordQueueAction(action);
    m_worker.deleteQueuePos(pos);
  }

  void Application::moveQueuePosition(int from, int to) {
    const int length = static_cast<int>(m_playback.queue.size());
    if (from >= 0 && from < length && to >= 0 && to < length && from != to) {
      QueueUndoAction action;
      action.kind = QueueUndoAction::Kind::Move;
      action.from = from;
      action.to = to;
      recordQueueAction(action);
      m_worker.moveQueuePos(from, to);
    }
  }

  void Application::clearQueue() {
    if (m_playback.queue.empty()) {
      return;
    }
    QueueUndoAction action;
    action.kind = QueueUndoAction::Kind::Clear;
    action.uris.reserve(m_playback.queue.size());
    for (const Track& track : m_playback.queue) {
      action.uris.push_back(track.uri);
    }
    recordQueueAction(action);
    m_worker.clearQueue();
  }

  void Application::recordQueueAction(QueueUndoAction action) {
    constexpr std::size_t kMaxUndoDepth = 100;
    m_undoStack.push_back(std::move(action));
    if (m_undoStack.size() > kMaxUndoDepth) {
      m_undoStack.erase(m_undoStack.begin());
    }
    m_redoStack.clear();
  }

  void Application::clearQueueUndo() {
    m_undoStack.clear();
    m_redoStack.clear();
  }

  void Application::executeQueueAction(const QueueUndoAction& action, bool inverse) {
    const int length = static_cast<int>(m_playback.queue.size());
    switch (action.kind) {
    case QueueUndoAction::Kind::Move: {
      const int from = inverse ? action.to : action.from;
      const int to = inverse ? action.from : action.to;
      if (from >= 0 && from < length && to >= 0 && to < length) {
        m_worker.moveQueuePos(from, to);
      }
      break;
    }
    case QueueUndoAction::Kind::Delete:
      if (inverse) {
        if (!action.uri.empty()) {
          m_worker.insertQueueAt(std::clamp(action.pos, 0, length), {action.uri});
        }
      } else if (action.pos >= 0 && action.pos < length) {
        m_worker.deleteQueuePos(action.pos);
      }
      break;
    case QueueUndoAction::Kind::Clear:
      if (inverse) {
        m_worker.replaceQueueNoPlay(action.uris);
      } else {
        m_worker.clearQueue();
      }
      break;
    }
  }

  void Application::undoQueueAction() {
    if (m_undoStack.empty()) {
      return;
    }
    QueueUndoAction action = m_undoStack.back();
    m_undoStack.pop_back();
    executeQueueAction(action, true);
    // Focus the row the inverse lands on (rebuild shows the result).
    const int focusPos = action.kind == QueueUndoAction::Kind::Move    ? action.from
                         : action.kind == QueueUndoAction::Kind::Delete ? action.pos
                                                                        : 0;
    if (m_page == Page::Queue && m_listAdapter != nullptr && focusPos >= 0) {
      m_listAdapter->focusIndex = static_cast<std::size_t>(focusPos);
      m_listAdapter->selectedKey = "queuepos:" + std::to_string(focusPos);
      setKeyboardModality(true);
    }
    m_redoStack.push_back(std::move(action));
  }

  void Application::redoQueueAction() {
    if (m_redoStack.empty()) {
      return;
    }
    QueueUndoAction action = m_redoStack.back();
    m_redoStack.pop_back();
    executeQueueAction(action, false);
    const int focusPos = action.kind == QueueUndoAction::Kind::Move    ? action.to
                         : action.kind == QueueUndoAction::Kind::Delete ? action.pos
                                                                        : -1;
    if (m_page == Page::Queue && m_listAdapter != nullptr && focusPos >= 0) {
      m_listAdapter->focusIndex = static_cast<std::size_t>(focusPos);
      m_listAdapter->selectedKey = "queuepos:" + std::to_string(focusPos);
      setKeyboardModality(true);
    }
    m_undoStack.push_back(std::move(action));
  }

  void Application::openArtist(const std::string& name) {
    m_selectedArtist = name;
    rebuildArtistDetail();
    m_artistScrollState = ScrollViewState{};
    m_page = Page::ArtistDetail;
    requestRebuild();
  }

  const std::string& Application::themeIconPath(const std::string& name, int targetSize) {
    return m_iconResolver.resolve(name, targetSize);
  }

  void Application::setAlbumsListView(bool list) {
    m_albumsListView = list;
    setSetting("view.albums", list ? "list" : "grid");
    requestRebuild();
  }

  void Application::setPageGridView(Page page, bool grid) {
    const char* key = nullptr;
    switch (page) {
    case Page::Artists:
      m_artistsGridView = grid;
      key = "view.artists";
      break;
    case Page::Playlists:
      m_playlistsGridView = grid;
      key = "view.playlists";
      break;
    default:
      return;
    }
    setSetting(key, grid ? "grid" : "list");
    requestRebuild();
  }

  void Application::setFoldersViewMode(int mode) {
    m_foldersViewMode = std::clamp(mode, 0, 2);
    setSetting("view.folders", m_foldersViewMode == 0 ? "grid" : m_foldersViewMode == 2 ? "miller" : "list");
    requestRebuild();
  }

  const SortSpec* Application::sortSpecFor(Page page) const {
    switch (page) {
    case Page::Albums:
      return &m_albumsSort;
    case Page::Artists:
      return &m_artistsSort;
    case Page::Tracks:
      return &m_tracksSort;
    case Page::Playlists:
      return &m_playlistsSort;
    case Page::Folders:
      return &m_foldersSort;
    default:
      return nullptr;
    }
  }

  void Application::setSort(Page page, SortSpec spec) {
    const SortSpec* found = sortSpecFor(page);
    if (found == nullptr) {
      return;
    }
    const_cast<SortSpec&>(*found) = spec;
    setSetting(sortSettingKey(page), spec.field.empty() ? "" : spec.field + (spec.descending ? ":desc" : ":asc"));
    if (page == Page::Albums) {
      rebuildVisibleAlbums();
    } else {
      applySearchFilters();
    }
    requestRebuild();
  }

  std::string Application::sortSummary(Page page) const {
    const SortSpec* spec = sortSpecFor(page);
    if (spec == nullptr || spec->field.empty()) {
      return "Sort: library order";
    }
    for (const auto& [field, label] : sortFieldsFor(page)) {
      if (spec->field == field) {
        return std::format("Sort: {} ({})", label, spec->descending ? "descending" : "ascending");
      }
    }
    return "Sort: library order";
  }

  void Application::showSortMenu(Page page, Node* anchor, float offsetX, float offsetY) {
    const SortSpec* current = sortSpecFor(page);
    if (current == nullptr || anchor == nullptr) {
      return;
    }
    std::vector<EntityMenuItem> items;
    items.push_back({"Library order", "library", false, true,
                     [this, page] { setSort(page, SortSpec{}); }});
    const SortSpec cur = *current;
    for (const auto& [field, label] : sortFieldsFor(page)) {
      const bool active = cur.field == field;
      std::string text = label;
      if (active) {
        text += cur.descending ? " ↓" : " ↑";
      }
      items.push_back({text, active ? "check" : "", false, true,
                       [this, page, field = std::string(field), active, descending = cur.descending] {
                         SortSpec spec;
                         spec.field = field;
                         spec.descending = active ? !descending : false;
                         setSort(page, spec);
                       }});
    }
    showEntityMenu(anchor, offsetX, offsetY, std::move(items));
  }

  void Application::persistTrackColumns() {
    std::string joined;
    for (const auto& def : m_trackColumns) {
      if (!joined.empty()) {
        joined += ",";
      }
      joined += def.id + ":" + std::to_string(static_cast<int>(std::round(def.width)));
    }
    setSetting("columns.tracks", joined);
  }

  void Application::refreshTracksHeaderCells() {
    for (std::size_t i = 0; i < m_tracksHeaderCells.size() && i < m_trackColumns.size(); ++i) {
      auto& cell = m_tracksHeaderCells[i];
      if (cell.root == nullptr || cell.label == nullptr) {
        continue;
      }
      const auto& def = m_trackColumns[i];
      std::string text = trackColumnTitle(def.id);
      if (m_tracksSort.field == def.id) {
        text += m_tracksSort.descending ? " ↓" : " ↑";
      }
      cell.label->setText(text);
      const bool flex = def.width <= 0.0F;
      if (cell.area != nullptr) {
        cell.area->setFlexGrow(flex ? 1.0F : 0.0F);
      }
      cell.root->setFlexGrow(flex ? 1.0F : 0.0F);
      cell.root->setMinWidth(flex ? 90.0F : def.width);
      cell.root->setMaxWidth(flex ? std::numeric_limits<float>::max() : def.width);
    }
  }

  void Application::tracksHeaderPressed(int cell, bool resizing, float sceneX) {
    // A press on the resize handle may also reach the cell area (nested
    // areas); keep an in-flight drag on the same cell instead of
    // restarting it (and never lose the resizing flag that way).
    const TracksHeaderDragState previous = m_tracksHeaderDrag;
    if (previous.active && previous.cell == cell) {
      m_tracksHeaderDrag = previous;
      m_tracksHeaderDrag.resizing = previous.resizing || resizing;
      return;
    }
    m_tracksHeaderDrag = TracksHeaderDragState{};
    m_tracksHeaderDrag.active = true;
    m_tracksHeaderDrag.resizing = resizing;
    m_tracksHeaderDrag.cell = cell;
    m_tracksHeaderDrag.startSceneX = sceneX;
    if (cell >= 0 && cell < static_cast<int>(m_tracksHeaderCells.size()) && m_tracksHeaderCells[static_cast<std::size_t>(cell)].root != nullptr) {
      m_tracksHeaderDrag.startWidth = m_tracksHeaderCells[static_cast<std::size_t>(cell)].root->width();
    }
  }

  void Application::tracksHeaderMoved(int cell, float sceneX) {
    auto& drag = m_tracksHeaderDrag;
    if (!drag.active || drag.cell != cell) {
      return;
    }
    const float delta = sceneX - drag.startSceneX;
    if (std::abs(delta) > 3.0F) {
      drag.moved = true;
    }
    if (!drag.moved) {
      return;
    }
    const int pos = drag.cell;
    if (pos < 0 || pos >= static_cast<int>(m_trackColumns.size())) {
      return;
    }
    if (drag.resizing) {
      m_trackColumns[static_cast<std::size_t>(pos)].width = std::clamp(drag.startWidth + delta, 56.0F, 640.0F);
      refreshTracksHeaderCells();
      if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
      return;
    }
    float cellW = 120.0F;
    if (pos < static_cast<int>(m_tracksHeaderCells.size()) && m_tracksHeaderCells[static_cast<std::size_t>(pos)].root != nullptr) {
      cellW = m_tracksHeaderCells[static_cast<std::size_t>(pos)].root->width();
    }
    const float threshold = cellW * 0.5F + 12.0F;
    const int count = static_cast<int>(m_trackColumns.size());
    if (delta > threshold && pos + 1 < count) {
      std::swap(m_trackColumns[static_cast<std::size_t>(pos)], m_trackColumns[static_cast<std::size_t>(pos + 1)]);
      drag.cell = pos + 1;
      drag.startSceneX = sceneX;
      refreshTracksHeaderCells();
      if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
    } else if (delta < -threshold && pos > 0) {
      std::swap(m_trackColumns[static_cast<std::size_t>(pos)], m_trackColumns[static_cast<std::size_t>(pos - 1)]);
      drag.cell = pos - 1;
      drag.startSceneX = sceneX;
      refreshTracksHeaderCells();
      if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
    }
  }

  void Application::tracksHeaderClicked(int cell) {
    const TracksHeaderDragState drag = m_tracksHeaderDrag;
    m_tracksHeaderDrag = TracksHeaderDragState{};
    if (drag.active && drag.moved) {
      persistTrackColumns();
      if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
      return;
    }
    const int pos = drag.active ? drag.cell : cell;
    if (pos < 0 || pos >= static_cast<int>(m_trackColumns.size())) {
      return;
    }
    SortSpec spec;
    spec.field = m_trackColumns[static_cast<std::size_t>(pos)].id;
    spec.descending = m_tracksSort.field == spec.field && !m_tracksSort.descending;
    setSort(Page::Tracks, spec);
  }

  bool Application::activationAllowed(const std::string& key) {
    const auto now = std::chrono::steady_clock::now();
    const bool repeated = key == m_lastActivationKey &&
                          now - m_lastActivationTime <= std::chrono::milliseconds(400);
    if (repeated) {
      m_lastActivationKey.clear();
      return true;
    }
    m_lastActivationKey = key;
    m_lastActivationTime = now;
    return false;
  }

  void Application::setNavPageHidden(Page page, bool hidden) {
    if (hidden) {
      m_hiddenNavPages.insert(page);
    } else {
      m_hiddenNavPages.erase(page);
    }
    static constexpr std::pair<const char*, Page> kNavOrder[] = {
        {"Albums", Page::Albums},
        {"Artists", Page::Artists},
        {"Tracks", Page::Tracks},
        {"Folders", Page::Folders},
        {"Playlists", Page::Playlists},
    };
    std::string joined;
    for (const auto& [label, navPage] : kNavOrder) {
      if (m_hiddenNavPages.contains(navPage)) {
        if (!joined.empty()) {
          joined += ',';
        }
        joined += label;
      }
    }
    setSetting("sidebar.hidden", joined);
    if (hidden && m_page == page) {
      // Never strand the user on a hidden tab: fall back to the first
      // visible destination.
      Page fallback = Page::Albums;
      for (const auto& [label, navPage] : kNavOrder) {
        (void)label;
        if (!m_hiddenNavPages.contains(navPage)) {
          fallback = navPage;
          break;
        }
      }
      goToPage(fallback);
      return;
    }
    requestRebuild();
  }

  void Application::toggleAlbumCollapsed(const std::string& albumKey) {
    if (m_collapsedAlbums.contains(albumKey)) {
      m_collapsedAlbums.erase(albumKey);
    } else {
      m_collapsedAlbums.insert(albumKey);
    }
    rebuildArtistDetail();
    requestRebuild();
  }

  void Application::rebuildArtistDetail() {
    m_artistAlbums.clear();
    m_artistTracks.clear();
    m_artistGroupedItems.clear();
    if (m_selectedArtist.empty()) {
      return;
    }
    // A track belongs to the artist when either its own artist credit or
    // its album artist matches (guest spots on other artists' albums
    // count), grouped into per-album sections, newest album first.
    const auto matches = [this](const Track& track) { return trackCreditsArtist(track, m_selectedArtist); };
    struct Section {
      const Album* album;
      std::vector<Track> tracks;
    };
    std::vector<Section> sections;
    for (const auto& album : m_library.albums) {
      std::vector<Track> sub;
      for (const Track& track : album.tracks) {
        if (matches(track)) {
          sub.push_back(track);
        }
      }
      if (!sub.empty()) {
        sections.push_back({&album, std::move(sub)});
      }
    }
    std::ranges::sort(sections, [](const Section& a, const Section& b) {
      if (a.album->year != b.album->year) {
        return a.album->year > b.album->year;
      }
      return a.album->title < b.album->title;
    });
    for (const Section& section : sections) {
      m_artistAlbums.push_back(section.album);
      const bool collapsed = m_collapsedAlbums.contains(section.album->key);
      ArtistGroupedItem header;
      header.isHeader = true;
      header.collapsed = collapsed;
      header.album = section.album;
      header.track = section.tracks.front();
      for (const Track& track : section.tracks) {
        header.albumUris.push_back(track.uri);
      }
      m_artistGroupedItems.push_back(std::move(header));
      for (const Track& track : section.tracks) {
        m_artistTracks.push_back(track);
        if (!collapsed) {
          ArtistGroupedItem item;
          item.track = track;
          m_artistGroupedItems.push_back(std::move(item));
        }
      }
    }
  }

  void Application::openFolder(const std::string& path) {
    m_folderPath = path;
    m_detailScrollState = ScrollViewState{};
    requestFolderListing(path);
    requestRebuild();
  }

  void Application::navigateUpFolder() {
    const std::string parent = parentFolderPath(m_folderPath);
    if (parent != m_folderPath) {
      openFolder(parent);
    }
  }

  void Application::requestFolderListing(const std::string& path) {
    auto it = m_folderCache.find(path);
    if (it != m_folderCache.end()) {
      adoptFolderListing(it->second);
      return;
    }
    m_folderLoaded = false;
    if (m_folderRequestedFor.has_value() && *m_folderRequestedFor == path) {
      return;
    }
    m_folderRequestedFor = path;
    m_folderError.clear();
    m_worker.loadFolder(path);
  }

  void Application::adoptFolderListing(const FolderListing& listing) {
    m_folderListing = listing;
    m_folderLoaded = true;
    m_folderRequestedFor.reset();
    m_folderError.clear();
    m_folderTrackCounts.clear();
    m_folderTrackCounts.reserve(listing.subfolders.size());
    for (const auto& subfolder : listing.subfolders) {
      m_folderTrackCounts.push_back(countTracksUnderFolder(m_library.allTracks, subfolder));
    }
    applySearchFilters();
  }

  void Application::initMillerFromPath(const std::string& path) {
    std::vector<std::string> chain;
    std::string cur = path;
    while (true) {
      chain.push_back(cur);
      if (cur.empty()) {
        break;
      }
      const std::string parent = parentFolderPath(cur);
      if (parent == cur) {
        break;
      }
      cur = parent;
    }
    std::reverse(chain.begin(), chain.end());
    if (chain.size() > 6) {
      chain.erase(chain.begin(), chain.end() - 6);
    }
    m_millerLevels.clear();
    for (auto& levelPath : chain) {
      MillerLevel level;
      level.path = std::move(levelPath);
      m_millerLevels.push_back(std::move(level));
    }
    for (auto& state : m_millerScrollStates) {
      state = ScrollViewState{};
    }
  }

  void Application::refreshMillerLevels() {
    if (m_millerLevels.empty() || m_millerLevels.back().path != m_folderPath) {
      initMillerFromPath(m_folderPath);
    }
    for (auto& level : m_millerLevels) {
      const auto it = m_folderCache.find(level.path);
      if (it == m_folderCache.end()) {
        requestMillerListing(level.path);
        level.loaded = false;
        level.filtered = FolderListing{};
        level.filtered.path = level.path;
        level.filteredCounts.clear();
        continue;
      }
      const FolderListing& cached = it->second;
      const bool stale = !level.loaded || level.listing.subfolders.size() != cached.subfolders.size() ||
                         level.listing.tracks.size() != cached.tracks.size() ||
                         (!cached.tracks.empty() &&
                          (level.listing.tracks.empty() || level.listing.tracks.front().uri != cached.tracks.front().uri ||
                           level.listing.tracks.back().uri != cached.tracks.back().uri));
      if (stale) {
        level.listing = cached;
        level.counts.clear();
        level.counts.reserve(cached.subfolders.size());
        for (const auto& subfolder : cached.subfolders) {
          level.counts.push_back(countTracksUnderFolder(m_library.allTracks, subfolder));
        }
        level.loaded = true;
      }
      filterFolderListingInto(level.listing, level.counts, m_foldersQuery, m_foldersSort, level.filtered,
                              level.filteredCounts);
    }
  }

  void Application::requestMillerListing(const std::string& path) {
    if (m_folderCache.contains(path) || m_millerRequested.contains(path)) {
      return;
    }
    m_millerRequested.insert(path);
    m_worker.loadFolder(path);
  }

  void Application::openMillerFolder(int column, const std::string& path) {
    if (column < 0) {
      return;
    }
    if (column + 1 >= static_cast<int>(m_millerLevels.size())) {
      if (m_millerLevels.size() >= 6) {
        initMillerFromPath(path);
      } else {
        MillerLevel level;
        level.path = path;
        m_millerLevels.push_back(std::move(level));
        if (column + 1 < static_cast<int>(m_millerScrollStates.size())) {
          m_millerScrollStates[static_cast<std::size_t>(column + 1)] = ScrollViewState{};
        }
      }
    } else {
      m_millerLevels.resize(static_cast<std::size_t>(column + 2));
      auto& level = m_millerLevels[static_cast<std::size_t>(column + 1)];
      if (level.path != path) {
        level = MillerLevel{};
        level.path = path;
        if (column + 1 < static_cast<int>(m_millerScrollStates.size())) {
          m_millerScrollStates[static_cast<std::size_t>(column + 1)] = ScrollViewState{};
        }
      }
    }
    m_folderPath = path;
    requestRebuild();
  }

  void Application::openPlaylist(const std::string& name) {
    m_selectedPlaylist = name;
    m_playlistTracks.clear();
    m_playlistTracksLoaded = false;
    m_page = Page::PlaylistDetail;
    m_worker.loadPlaylistTracks(name);
    requestRebuild();
  }

  std::filesystem::path Application::artCachePathForKey(const std::string& key) const {
    std::filesystem::path base;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
      base = xdg;
    } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
      base = std::filesystem::path(home) / ".cache";
    } else {
      base = "/tmp";
    }
    return base / "sirinia" / "art" / artCacheFileName(key);
  }

  std::filesystem::path Application::artCachePathFor(const Album& album) const {
    return artCachePathForKey(artKeyForAlbum(album));
  }

  std::string Application::artPathForKey(const std::string& key) {
    auto it = m_artByKey.find(key);
    if (it != m_artByKey.end()) {
      return it->second;
    }
    if (m_artRequested.contains(key) || m_artFailed.contains(key)) {
      return {};
    }
    // One stat for a not-yet-requested track: a warm cache from a previous
    // run makes most artwork available on the first bind. Keyed by track
    // URI, so queue/folder tracks work even outside the library.
    const auto path = artCachePathForKey(key);
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec) && std::filesystem::file_size(path, ec) > 0 && !ec) {
      m_artByKey[key] = path.string();
      return path.string();
    }
    return {};
  }

  const std::string& Application::artPathFor(const Album& album) {
    static const std::string empty;
    const std::string key = artKeyForAlbum(album);
    const std::string path = artPathForKey(key);
    if (path.empty()) {
      return empty;
    }
    return m_artByKey[key];
  }

  void Application::requestArtworkFor(const Album& album) {
    if (m_playback.mock || m_library.mock) {
      return;
    }
    if (!m_library.connected && !m_playback.connected) {
      return;
    }
    const std::string key = artKeyForAlbum(album);
    if (m_artRequested.contains(key) || m_artFailed.contains(key)) {
      return;
    }
    if (!artPathForKey(key).empty()) {
      return;
    }
    m_artRequested.insert(key);
    const std::string realUri = album.tracks.empty() ? std::string{} : album.tracks.front().realUri;
    m_worker.fetchArtwork(key, album.firstUri, realUri, artCachePathFor(album));
  }

  std::string Application::artPathForTrack(const Track& track) { return artPathForKey(artKeyForTrack(track)); }

  void Application::requestArtworkForTrack(const Track& track) {
    if (m_playback.mock || m_library.mock) {
      return;
    }
    if (!m_library.connected && !m_playback.connected) {
      return;
    }
    const std::string key = artKeyForTrack(track);
    if (m_artRequested.contains(key) || m_artFailed.contains(key)) {
      return;
    }
    if (!artPathForKey(key).empty()) {
      return;
    }
    m_artRequested.insert(key);
    m_worker.fetchArtwork(key, track.uri, track.realUri, artCachePathForKey(key));
  }

  std::string Application::artPathForArtist(const std::string& name) {
    if (const auto it = m_artistArtByName.find(name); it != m_artistArtByName.end()) {
      return it->second;
    }
    if (const auto cached = m_artistArtwork.cachedPath(name)) {
      m_artistArtByName[name] = *cached;
      return *cached;
    }
    return {};
  }

  void Application::requestArtistArtwork(const std::string& name) {
    if (name.empty() || !m_artistImagesEnabled) {
      return;
    }
    m_artistArtwork.request(name);
  }

  void Application::applyArtistArtwork(ArtistArtworkUpdate update) {
    if (!update.ok || update.path.empty()) {
      return;
    }
    m_artistArtByName[update.artist] = update.path;
    if (m_page == Page::ArtistDetail && m_selectedArtist == update.artist) {
      m_rebuildRequested = true;
      requestLayout();
      return;
    }
    if (m_page == Page::Artists && m_listView != nullptr) {
      for (std::size_t i = 0; i < m_artists.size(); ++i) {
        if (m_artists[i].name == update.artist) {
          m_listView->notifyItemChanged(i);
          break;
        }
      }
    }
  }

  void Application::setArtistImagesEnabled(bool enabled) {
    m_artistImagesEnabled = enabled;
    m_artistArtwork.setEnabled(enabled);
    saveArtistImagesEnabled(enabled);
    requestRebuild();
  }

  void Application::refreshStatusLabels() {
    if (m_statusLabel != nullptr) {
      if (m_library.connected || m_playback.connected) {
        m_statusLabel->setText("Connected to MPD");
      } else if (m_library.mock || m_playback.mock) {
        m_statusLabel->setText("Disconnected — mock library");
      } else if (!m_library.albums.empty()) {
        m_statusLabel->setText("Disconnected");
      } else {
        m_statusLabel->setText("Connecting to MPD…");
      }
    }
    if (m_errorLabel != nullptr) {
      const std::string& error = !m_playback.error.empty() ? m_playback.error : m_library.error;
      const bool show = !error.empty();
      m_errorLabel->setVisible(show);
      if (show) {
        m_errorLabel->setText(std::format("localhost:6600 — {}", error));
      }
    }
    if (m_statsLabel != nullptr) {
      if (m_library.albums.empty()) {
        m_statsLabel->setText("Loading library…");
      } else {
        m_statsLabel->setText(std::format("{} albums · {} tracks", m_library.albums.size(), m_library.allTracks.size()));
      }
    }
  }

  bool headerDragContains(float x, float y) { return y < 56.0F && x >= 0.0F; }

  void Application::onPointerEvent(const PointerEvent& event) {
    if (m_surface == nullptr || m_sceneRoot == nullptr) {
      return;
    }
    const bool onThis = event.surface != nullptr && event.surface == m_surface->wlSurface();
    switch (event.type) {
    case PointerEvent::Type::Enter:
      if (onThis) {
        m_pointerInside = true;
        m_inputDispatcher.pointerEnter(static_cast<float>(event.sx), static_cast<float>(event.sy), event.serial);
      }
      break;
    case PointerEvent::Type::Leave:
      if (onThis) {
        m_pointerInside = false;
        m_inputDispatcher.pointerLeave();
      }
      break;
    case PointerEvent::Type::Motion:
      if (onThis || m_pointerInside) {
        if (onThis) {
          m_pointerInside = true;
        }
        m_inputDispatcher.pointerMotion(
            static_cast<float>(event.sx), static_cast<float>(event.sy), m_wayland.lastInputSerial());
      }
      break;
    case PointerEvent::Type::Button:
      if (event.pressed) {
        setKeyboardModality(false);
      }
      if (onThis || m_pointerInside) {
        if (onThis) {
          m_pointerInside = true;
        }
        const float x = static_cast<float>(event.sx);
        const float y = static_cast<float>(event.sy);
        m_inputDispatcher.pointerMotion(x, y, event.serial);
        if (event.pressed && event.button == BTN_LEFT && m_inputDispatcher.hoveredArea() == nullptr &&
            headerDragContains(x, y)) {
          m_surface->beginMove(event.serial);
          break;
        }
        if (event.pressed) {
          dismissTooltipPopup();
        }
        m_inputDispatcher.pointerButton(x, y, event.button, event.pressed, event.serial, event.time, event.touch);
      }
      break;
    case PointerEvent::Type::Axis:
      if (m_pointerInside) {
        const bool ctrlOnly = (m_keyboardModifiers & KeyMod::Ctrl) != 0 &&
                              (m_keyboardModifiers & (KeyMod::Alt | KeyMod::Super | KeyMod::Shift)) == 0;
        if (ctrlOnly && showingGrid() && event.axis == 0) {
          float steps = 0.0F;
          if (event.axisDiscrete != 0) {
            steps = static_cast<float>(event.axisDiscrete);
          } else if (event.axisValue120 != 0) {
            steps = static_cast<float>(event.axisValue120) / 120.0F;
          } else {
            steps = static_cast<float>(event.axisValue) / 15.0F;
          }
          m_zoomScrollAccum -= steps;
          int step = m_gridZoomStep;
          while (m_zoomScrollAccum >= 1.0F) {
            ++step;
            m_zoomScrollAccum -= 1.0F;
          }
          while (m_zoomScrollAccum <= -1.0F) {
            --step;
            m_zoomScrollAccum += 1.0F;
          }
          if (step != m_gridZoomStep) {
            setGridZoomStep(step);
          }
          break;
        }
        m_inputDispatcher.pointerAxis(static_cast<float>(event.sx), static_cast<float>(event.sy), event.axis,
                                      event.axisSource, event.axisValue, event.axisDiscrete, event.axisValue120,
                                      event.axisLines);
      }
      break;
    }
    if (m_sceneRoot->layoutDirty()) {
      m_surface->requestLayout();
    } else if (m_sceneRoot->paintDirty()) {
      m_surface->requestRedraw();
    }
  }

  void Application::queueSearchApply() {
    m_searchPending = true;
    m_searchDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  }

  void Application::queueGlobalSearchApply() {
    m_globalSearchPending = true;
    m_globalSearchDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
  }

  void Application::rebuildVisibleQueue() {
    m_visibleQueue.clear();
    m_visibleQueue.reserve(m_playback.queue.size());
    for (const auto& track : m_playback.queue) {
      if (m_queueQuery.empty() || containsSearchText(track.displayTitle(), m_queueQuery) ||
          containsSearchText(track.displayArtist(), m_queueQuery) || containsSearchText(track.album, m_queueQuery) ||
          containsSearchText(track.uri, m_queueQuery)) {
        m_visibleQueue.push_back(track);
      }
    }
  }

  void Application::applySearchFilters() {
    const auto matches = [](std::string_view text, const std::string& query) {
      return query.empty() || containsSearchText(text, query);
    };
    m_visibleTracks.clear();
    for (const auto& track : m_library.allTracks) {
      if (matches(track.displayTitle(), m_tracksQuery) || matches(track.displayArtist(), m_tracksQuery) ||
          matches(track.album, m_tracksQuery) || matches(track.uri, m_tracksQuery)) {
        m_visibleTracks.push_back(track);
      }
    }
    sortTrackList(m_visibleTracks, m_tracksSort);
    m_visibleArtists.clear();
    for (const auto& artist : m_artists) {
      if (matches(artist.name, m_artistsQuery)) {
        m_visibleArtists.push_back(artist);
      }
    }
    sortArtistList(m_visibleArtists, m_artistsSort);
    m_visiblePlaylists.clear();
    for (const auto& playlist : m_library.playlists) {
      if (matches(playlist.name, m_playlistsQuery)) {
        m_visiblePlaylists.push_back(playlist);
      }
    }
    if (!m_playlistsSort.field.empty()) {
      std::stable_sort(m_visiblePlaylists.begin(), m_visiblePlaylists.end(),
                       [this](const PlaylistInfo& a, const PlaylistInfo& b) {
                         return sortLess(ciCompare(a.name, b.name), m_playlistsSort.descending);
                       });
    }
    rebuildVisibleQueue();
    filterFolderListingInto(m_folderListing, m_folderTrackCounts, m_foldersQuery, m_foldersSort,
                            m_filteredFolderListing, m_filteredFolderCounts);
    if (m_foldersViewMode == 2) {
      refreshMillerLevels();
    }

    if (m_searchCountLabel != nullptr) {
      switch (m_page) {
      case Page::Albums:
        m_searchCountLabel->setText(std::format("{} albums", m_visibleAlbums.size()));
        break;
      case Page::Artists:
        m_searchCountLabel->setText(std::format("{} artists", m_visibleArtists.size()));
        break;
      case Page::Tracks:
        m_searchCountLabel->setText(std::format("{} tracks", m_visibleTracks.size()));
        break;
      case Page::Playlists:
        m_searchCountLabel->setText(std::format("{} playlists", m_visiblePlaylists.size()));
        break;
      case Page::Folders:
        m_searchCountLabel->setText(std::format("{} folders · {} tracks", m_filteredFolderListing.subfolders.size(),
                                                m_filteredFolderListing.tracks.size()));
        break;
      case Page::Queue:
        m_searchCountLabel->setText(std::format("{} of {} tracks", m_visibleQueue.size(), m_playback.queue.size()));
        break;
      default:
        break;
      }
    }
    switch (m_page) {
    case Page::Albums:
      if (m_albumGrid != nullptr) {
        m_albumGrid->notifyDataChanged();
      }
      break;
    case Page::Queue:
      if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
      break;
    case Page::Artists:
    case Page::Tracks:
    case Page::Playlists:
    case Page::Folders:
      if (m_foldersViewMode == 2) {
        for (VirtualListView* view : m_millerListViews) {
          if (view != nullptr) {
            view->notifyDataChanged();
          }
        }
      } else if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
      break;
    default:
      break;
    }
  }

  void Application::applyGlobalSearch() {
    m_globalResults = {};
    m_globalFlat.clear();
    const std::string& query = m_globalQuery;
    if (!query.empty()) {
      for (const auto& artist : m_artists) {
        if (m_globalResults.artists.size() >= 6) {
          break;
        }
        if (containsSearchText(artist.name, query)) {
          m_globalFlat.emplace_back(GlobalSearchKind::Artist, m_globalResults.artists.size());
          m_globalResults.artists.push_back(&artist);
        }
      }
      for (const auto& album : m_library.albums) {
        if (m_globalResults.albums.size() >= 6) {
          break;
        }
        if (containsSearchText(album.title, query) || containsSearchText(album.artist, query)) {
          m_globalFlat.emplace_back(GlobalSearchKind::Album, m_globalResults.albums.size());
          m_globalResults.albums.push_back(&album);
        }
      }
      for (const auto& track : m_library.allTracks) {
        if (m_globalResults.tracks.size() >= 10) {
          break;
        }
        if (containsSearchText(track.displayTitle(), query) || containsSearchText(track.displayArtist(), query) ||
            containsSearchText(track.album, query)) {
          m_globalFlat.emplace_back(GlobalSearchKind::Track, m_globalResults.tracks.size());
          m_globalResults.tracks.push_back(&track);
        }
      }
      for (const auto& playlist : m_library.playlists) {
        if (m_globalResults.playlists.size() >= 6) {
          break;
        }
        if (containsSearchText(playlist.name, query)) {
          m_globalFlat.emplace_back(GlobalSearchKind::Playlist, m_globalResults.playlists.size());
          m_globalResults.playlists.push_back(&playlist);
        }
      }
    }
    if (m_globalResults.total() == 0) {
      m_searchSelection = 0;
    } else {
      m_searchSelection = std::clamp(m_searchSelection, 0, static_cast<int>(m_globalResults.total()) - 1);
    }
  }

  void Application::recordSearchHistory(const std::string& query) {
    bool blank = true;
    for (const unsigned char c : query) {
      if (std::isspace(c) == 0) {
        blank = false;
        break;
      }
    }
    if (blank) {
      return;
    }
    std::erase(m_searchHistory, query);
    m_searchHistory.insert(m_searchHistory.begin(), query);
    if (m_searchHistory.size() > 8) {
      m_searchHistory.resize(8);
    }
    saveSearchHistoryFile(m_searchHistory);
  }

  void Application::initMpris() {
    m_mpris = std::make_unique<MprisServer>();
    MprisActions actions;
    // All actions run on the bus thread; marshal to the UI thread so
    // worker calls happen exactly like button clicks do.
    const auto toggle = [this] { DeferredCall::callLater([this] { m_worker.togglePause(); }); };
    actions.play = toggle;
    actions.pause = toggle;
    actions.playPause = toggle;
    actions.stop = [this] { DeferredCall::callLater([this] { m_worker.stopPlayback(); }); };
    actions.next = [this] { DeferredCall::callLater([this] { m_worker.playNext(); }); };
    actions.previous = [this] { DeferredCall::callLater([this] { m_worker.playPrevious(); }); };
    actions.seekTo = [this](double seconds) {
      DeferredCall::callLater([this, seconds] { m_worker.seekCurrent(seconds); });
    };
    actions.setVolume = [this](double volume) {
      const int level = static_cast<int>(std::round(std::clamp(volume, 0.0, 1.0) * 100.0));
      DeferredCall::callLater([this, level] { m_worker.setVolume(level); });
    };
    actions.setShuffle = [this](bool shuffle) {
      DeferredCall::callLater([this, shuffle] { m_worker.setShuffle(shuffle); });
    };
    actions.setLoopStatus = [this](const std::string& status) {
      const int mode = status == "Playlist" ? 1 : status == "Track" ? 2 : 0;
      DeferredCall::callLater([this, mode] { m_worker.setRepeatMode(mode); });
    };
    actions.openUri = [this](const std::string& uri) {
      std::string path = uri;
      if (path.starts_with("file://")) {
        path = path.substr(7);
      }
      DeferredCall::callLater([this, path] {
        if (!path.empty()) {
          clearQueueUndo();
          m_worker.playContext({path}, 0);
        }
      });
    };
    actions.quit = [this] { DeferredCall::callLater([this] { m_shutdown = true; }); };
    // actions.raise intentionally unset: CanRaise is false.
    m_mpris->setActions(std::move(actions));
    if (!m_mpris->start()) {
      kLog.warn("MPRIS unavailable (no session bus?); continuing without it");
      m_mpris.reset();
    }
  }

  void Application::openSettingsDialog() {
    if (m_settingsDialogOpen) {
      return;
    }
    if (m_globalSearchOpen) {
      closeGlobalSearch();
    }
    m_settingsDialogOpen = true;
    m_settingsDialogJustOpened = true;
    m_settingsScrollState = ScrollViewState{};
    m_worker.loadOutputs();
    requestRebuild();
  }

  void Application::closeSettingsDialog() {
    if (!m_settingsDialogOpen) {
      return;
    }
    m_settingsDialogOpen = false;
    requestRebuild();
  }

  void Application::toggleGlobalSearch() {
    if (m_settingsDialogOpen) {
      closeSettingsDialog();
    }
    if (m_globalSearchOpen) {
      closeGlobalSearch();
      return;
    }
    m_globalSearchOpen = true;
    m_searchSelection = 0;
    applyGlobalSearch();
    m_rebuildRequested = true;
    requestLayout();
  }

  void Application::closeGlobalSearch() {
    if (!m_globalSearchOpen) {
      return;
    }
    m_globalSearchOpen = false;
    m_rebuildRequested = true;
    requestLayout();
  }

  void Application::moveSearchSelection(int delta) {
    if (m_globalResults.total() == 0) {
      return;
    }
    m_searchSelection =
        std::clamp(m_searchSelection + delta, 0, static_cast<int>(m_globalResults.total()) - 1);
    rebuildSearchResultsPanel();
  }

  void Application::activateSearchSelection() {
    if (m_searchSelection < 0 || static_cast<std::size_t>(m_searchSelection) >= m_globalFlat.size()) {
      return;
    }
    const auto [kind, index] = m_globalFlat[static_cast<std::size_t>(m_searchSelection)];
    activateSearchResult(kind, index);
  }

  void Application::activateSearchResult(GlobalSearchKind kind, std::size_t index) {
    recordSearchHistory(m_globalQuery);
    m_globalSearchOpen = false;
    switch (kind) {
    case GlobalSearchKind::Artist:
      openArtist(m_globalResults.artists[index]->name);
      break;
    case GlobalSearchKind::Album: {
      m_selectedAlbumKey = m_globalResults.albums[index]->key;
      m_albumOpenedFromArtist = false;
      m_albumDetailScrollState = ScrollViewState{};
      m_page = Page::AlbumDetail;
      m_rebuildRequested = true;
      requestLayout();
      break;
    }
    case GlobalSearchKind::Track:
      playLibraryTrack(*m_globalResults.tracks[index]);
      m_rebuildRequested = true;
      requestLayout();
      break;
    case GlobalSearchKind::Playlist:
      openPlaylist(m_globalResults.playlists[index]->name);
      break;
    }
  }

  void Application::setSearchExpanded(bool expanded) {
    // Guard against re-entry: collapsing calls setFocus(nullptr), which
    // synchronously fires onFocusLoss on the still-focused area, whose
    // handler tries to collapse again — without this the nesting never
    // unwinds (the dispatcher's focus pointer updates only afterwards).
    if (!expanded && !m_searchExpanded) {
      return;
    }
    m_searchExpanded = expanded;
    if (m_searchSpacer != nullptr) {
      m_searchSpacer->setVisible(!expanded);
    }
    if (m_searchIconButton != nullptr) {
      m_searchIconButton->setVisible(!expanded);
    }
    if (m_searchInput != nullptr) {
      m_searchInput->setVisible(expanded);
    }
    if (m_searchCountLabel != nullptr) {
      m_searchCountLabel->setVisible(expanded);
    }
    if (expanded) {
      if (m_searchInput != nullptr) {
        m_inputDispatcher.setFocus(m_searchInput->inputArea());
        m_searchFieldFocused = true;
      }
    } else {
      m_inputDispatcher.setFocus(nullptr);
      m_searchFieldFocused = false;
    }
    requestLayout();
  }

  void Application::clearActiveSearch() {
    std::string* query = nullptr;
    switch (m_page) {
    case Page::Albums: query = &m_albumsQuery; break;
    case Page::Artists: query = &m_artistsQuery; break;
    case Page::Tracks: query = &m_tracksQuery; break;
    case Page::Folders: query = &m_foldersQuery; break;
    case Page::Playlists: query = &m_playlistsQuery; break;
    case Page::Queue: query = &m_queueQuery; break;
    default: return;
    }
    if (query->empty()) {
      return;
    }
    query->clear();
    if (m_searchInput != nullptr) {
      m_searchInput->setValue("");
    }
    queueSearchApply();
  }

  KeyBinding& Application::bindingRef(KeyAction action) {
    switch (action) {
    case KeyAction::TogglePause: return m_bindTogglePause;
    case KeyAction::Next: return m_bindNext;
    case KeyAction::Previous: return m_bindPrevious;
    case KeyAction::GlobalSearch: return m_bindGlobalSearch;
    case KeyAction::Back: return m_bindBack;
    case KeyAction::Undo: return m_bindUndo;
    case KeyAction::Redo: return m_bindRedo;
    }
    return m_bindTogglePause;
  }

  KeyBinding Application::bindingFor(KeyAction action) const {
    switch (action) {
    case KeyAction::TogglePause: return m_bindTogglePause;
    case KeyAction::Next: return m_bindNext;
    case KeyAction::Previous: return m_bindPrevious;
    case KeyAction::GlobalSearch: return m_bindGlobalSearch;
    case KeyAction::Back: return m_bindBack;
    case KeyAction::Undo: return m_bindUndo;
    case KeyAction::Redo: return m_bindRedo;
    }
    return m_bindTogglePause;
  }

  KeyBinding Application::defaultBindingFor(KeyAction action) {
    switch (action) {
    case KeyAction::TogglePause: return {XKB_KEY_space, 0};
    case KeyAction::Next: return {XKB_KEY_n, KeyMod::Ctrl};
    case KeyAction::Previous: return {XKB_KEY_p, KeyMod::Ctrl};
    case KeyAction::GlobalSearch: return {XKB_KEY_k, KeyMod::Ctrl};
    case KeyAction::Back: return {XKB_KEY_Escape, 0};
    case KeyAction::Undo: return {XKB_KEY_z, KeyMod::Ctrl};
    case KeyAction::Redo: return {XKB_KEY_y, KeyMod::Ctrl};
    }
    return {XKB_KEY_space, 0};
  }

  std::string Application::describeBinding(const KeyBinding& binding) {
    std::string out;
    const auto add = [&out](const std::string& part) {
      if (!out.empty()) {
        out += " + ";
      }
      out += part;
    };
    if ((binding.mods & KeyMod::Ctrl) != 0) {
      add("Ctrl");
    }
    if ((binding.mods & KeyMod::Alt) != 0) {
      add("Alt");
    }
    if ((binding.mods & KeyMod::Super) != 0) {
      add("Super");
    }
    if ((binding.mods & KeyMod::Shift) != 0) {
      add("Shift");
    }
    std::string name = keysymName(binding.sym);
    if (name == "space") {
      name = "Space";
    } else if (name.size() == 1) {
      name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
    } else if (name.empty()) {
      name = std::format("0x{:x}", binding.sym);
    }
    add(name);
    return out;
  }

  void Application::setBinding(KeyAction action, const KeyBinding& binding) {
    bindingRef(action) = binding;
    setSetting(settingKeyFor(action), formatBinding(binding));
  }

  void Application::resetBinding(KeyAction action) {
    setBinding(action, defaultBindingFor(action));
    requestRebuild();
  }

  void Application::resetAllBindings() {
    for (const KeyAction action : {KeyAction::TogglePause, KeyAction::Next, KeyAction::Previous,
                                   KeyAction::GlobalSearch, KeyAction::Back, KeyAction::Undo, KeyAction::Redo}) {
      resetBinding(action);
    }
    m_captureAction.reset();
    requestRebuild();
  }

  void Application::beginCapture(KeyAction action) {
    if (m_captureAction.has_value() && *m_captureAction == action) {
      m_captureAction.reset();
    } else {
      m_captureAction = action;
    }
    requestRebuild();
  }

  bool Application::matchesBinding(const KeyBinding& binding, const KeyboardEvent& event) const {
    if (event.sym != binding.sym) {
      return false;
    }
    if ((event.modifiers & kStrictBindingMods) != (binding.mods & kStrictBindingMods)) {
      return false;
    }
    if ((binding.mods & KeyMod::Shift) != 0 && (event.modifiers & KeyMod::Shift) == 0) {
      return false;
    }
    return true;
  }

  float Application::gridCellWidth() const { return gridCellWidthForStep(m_gridZoomStep); }

  bool Application::showingGrid() const {
    switch (m_page) {
    case Page::Albums:
      return !m_albumsListView;
    case Page::Artists:
      return m_artistsGridView;
    case Page::Playlists:
      return m_playlistsGridView;
    case Page::Folders:
      return m_foldersViewMode == 0;
    default:
      return false;
    }
  }

  void Application::setGridZoomStep(int step) {
    const int clamped = std::clamp(step, 0, 6);
    if (clamped == m_gridZoomStep) {
      return;
    }
    m_gridZoomStep = clamped;
    setSetting("view.gridZoom", std::to_string(clamped));
    requestRebuild();
  }

  void Application::setKeyboardModality(bool on) {
    if (m_keyboardModality == on) {
      return;
    }
    m_keyboardModality = on;
    if (m_albumAdapter != nullptr) {
      m_albumAdapter->focusRingVisible = on;
    }
    if (m_entityGridAdapter != nullptr) {
      m_entityGridAdapter->focusRingVisible = on;
    }
    if (m_listAdapter != nullptr) {
      m_listAdapter->focusRingVisible = on;
    }
    if (m_albumGrid != nullptr) {
      m_albumGrid->notifyDataChanged();
    }
    if (m_entityGrid != nullptr) {
      m_entityGrid->notifyDataChanged();
    }
    if (m_listView != nullptr) {
      m_listView->notifyDataChanged();
    }
  }

  bool Application::handleQueueKeyboard(const KeyboardEvent& event) {
    if (m_page != Page::Queue || !event.pressed || event.preedit || m_listAdapter == nullptr ||
        m_listAdapter->mode != TrackListMode::Queue || m_listAdapter->tracks == nullptr) {
      return false;
    }
    auto& adapter = *m_listAdapter;
    const std::size_t count = adapter.itemCount();
    if (count == 0) {
      return false;
    }
    const auto focusedIndex = [&adapter, count]() -> std::optional<std::size_t> {
      if (adapter.focusIndex && *adapter.focusIndex < count) {
        return *adapter.focusIndex;
      }
      if (!adapter.selectedKey.empty()) {
        for (std::size_t i = 0; i < count; ++i) {
          if (adapter.keyForIndex(i) == adapter.selectedKey) {
            return i;
          }
        }
      }
      return std::nullopt;
    };
    const auto realPos = [&adapter](std::size_t index) {
      const Track& track = (*adapter.tracks)[index];
      return track.pos >= 0 ? track.pos : static_cast<int>(index);
    };
    if (event.sym == XKB_KEY_Delete || event.sym == XKB_KEY_KP_Delete) {
      if ((event.modifiers & kStrictBindingMods) != 0) {
        return false;
      }
      const auto index = focusedIndex();
      if (!index) {
        return false;
      }
      const int pos = realPos(*index);
      deleteQueuePosition(pos);
      // Focus stays at this index: the next track slides into it.
      adapter.focusIndex = *index;
      adapter.selectedKey = "queuepos:" + std::to_string(pos);
      setKeyboardModality(true);
      // No notifyDataChanged: it would rebind slots from the stale
      // pre-move snapshot (and cancel pressed slots); the worker's
      // playback update rebuilds the queue right after the job.
      requestLayout();
      return true;
    }
    const bool altOnly =
        (event.modifiers & KeyMod::Alt) != 0 && (event.modifiers & (KeyMod::Ctrl | KeyMod::Super)) == 0;
    if (altOnly && (event.sym == XKB_KEY_Up || event.sym == XKB_KEY_Down)) {
      if (!m_queueQuery.empty()) {
        return false; // filtered indices are not queue positions
      }
      const auto index = focusedIndex();
      if (!index) {
        return false;
      }
      const int from = static_cast<int>(*index);
      const int to = event.sym == XKB_KEY_Down ? from + 1 : from - 1;
      if (to < 0 || to >= static_cast<int>(count)) {
        return true; // at the edge: consume, no movement
      }
      moveQueuePosition(from, to);
      adapter.focusIndex = static_cast<std::size_t>(to);
      adapter.selectedKey = "queuepos:" + std::to_string(to);
      setKeyboardModality(true);
      // No notifyDataChanged: it would rebind slots from the stale
      // pre-move snapshot (and cancel pressed slots); the worker's
      // playback update rebuilds the queue right after the job.
      requestLayout();
      return true;
    }
    return false;
  }

  void Application::jumpToCurrentQueueTrack() {
    if (m_page != Page::Queue || m_listView == nullptr || m_listAdapter == nullptr ||
        m_listAdapter->tracks == nullptr || m_playback.songPos < 0) {
      return;
    }
    const auto& tracks = *m_listAdapter->tracks;
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i < tracks.size(); ++i) {
      if (tracks[i].pos == m_playback.songPos) {
        found = i;
        break;
      }
    }
    if (!found && m_playback.current.has_value()) {
      for (std::size_t i = 0; i < tracks.size(); ++i) {
        if (tracks[i].uri == m_playback.current->uri) {
          found = i;
          break;
        }
      }
    }
    if (!found) {
      return; // filtered out by the find query, or stale snapshot
    }
    m_listAdapter->focusIndex = *found;
    m_listAdapter->selectedKey = m_listAdapter->keyForIndex(*found);
    setKeyboardModality(true);
    m_listView->scrollToIndex(*found);
    m_listView->notifyDataChanged();
    requestLayout();
  }

  bool Application::handleListNavigation(const KeyboardEvent& event) {
    auto& adapter = *m_listAdapter;
    const std::size_t count = adapter.itemCount();
    if (count == 0) {
      return false;
    }
    enum class Nav { None, Enter, Down, Up, PageDown, PageUp, Home, End };
    Nav nav = Nav::None;
    if (event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter) {
      nav = Nav::Enter;
    } else if (event.sym == XKB_KEY_Down) {
      nav = Nav::Down;
    } else if (event.sym == XKB_KEY_Up) {
      nav = Nav::Up;
    } else if (event.sym == XKB_KEY_Page_Down) {
      nav = Nav::PageDown;
    } else if (event.sym == XKB_KEY_Page_Up) {
      nav = Nav::PageUp;
    } else if (event.sym == XKB_KEY_Home) {
      nav = Nav::Home;
    } else if (event.sym == XKB_KEY_End) {
      nav = Nav::End;
    }
    if (nav == Nav::None) {
      return false;
    }
    setKeyboardModality(true);
    const bool has = adapter.focusIndex && *adapter.focusIndex < count;
    if (nav == Nav::Enter) {
      const std::size_t index = has ? *adapter.focusIndex : 0;
      adapter.focusIndex = index;
      adapter.activateIndex(index, false);
      if (m_listView != nullptr) {
        m_listView->notifyDataChanged();
      }
      if (m_surface != nullptr) {
        m_surface->requestLayout();
      }
      return true;
    }
    const int stride = m_lastHeight > 0 ? std::max(1, static_cast<int>(m_lastHeight) / 54 - 1) : 10;
    std::size_t next = 0;
    if (nav == Nav::Home) {
      next = 0;
    } else if (nav == Nav::End) {
      next = count - 1;
    } else if (!has) {
      next = 0;
    } else if (nav == Nav::Down) {
      next = std::min(count - 1, *adapter.focusIndex + 1);
    } else if (nav == Nav::Up) {
      next = *adapter.focusIndex > 0 ? *adapter.focusIndex - 1 : 0;
    } else if (nav == Nav::PageDown) {
      next = std::min(count - 1, *adapter.focusIndex + static_cast<std::size_t>(stride));
    } else {
      next = *adapter.focusIndex > static_cast<std::size_t>(stride)
                 ? *adapter.focusIndex - static_cast<std::size_t>(stride)
                 : 0;
    }
    adapter.focusIndex = next;
    adapter.selectedKey = adapter.keyForIndex(next);
    if (m_listView != nullptr) {
      m_listView->scrollToIndex(next);
      m_listView->notifyDataChanged();
    }
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
    return true;
  }

  bool Application::handleGridNavigation(const KeyboardEvent& event, VirtualGridAdapter* adapter, VirtualGridView* view,
                                         const std::function<std::optional<std::size_t>()>& getFocus,
                                         const std::function<void(std::optional<std::size_t>)>& setFocus,
                                         const std::function<void(std::size_t)>& activateForced) {
    if (adapter == nullptr) {
      return false;
    }
    const std::size_t count = adapter->itemCount();
    if (count == 0) {
      return false;
    }
    const bool isEnter = event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter;
    const bool isNav = event.sym == XKB_KEY_Up || event.sym == XKB_KEY_Down || event.sym == XKB_KEY_Left ||
                       event.sym == XKB_KEY_Right || event.sym == XKB_KEY_Page_Up || event.sym == XKB_KEY_Page_Down ||
                       event.sym == XKB_KEY_Home || event.sym == XKB_KEY_End;
    if (!isEnter && !isNav) {
      return false;
    }
    setKeyboardModality(true);
    const auto cur = getFocus();
    const bool has = cur && *cur < count;
    if (isEnter) {
      const std::size_t index = has ? *cur : 0;
      setFocus(index);
      if (view != nullptr) {
        view->setSelectedIndex(index, false);
        view->notifyDataChanged();
      }
      activateForced(index);
      return true;
    }
    std::size_t next = 0;
    if (event.sym == XKB_KEY_Home) {
      next = 0;
    } else if (event.sym == XKB_KEY_End) {
      next = count - 1;
    } else if (!has) {
      next = 0;
    } else if (event.sym == XKB_KEY_Left) {
      next = *cur > 0 ? *cur - 1 : 0;
    } else if (event.sym == XKB_KEY_Right) {
      next = std::min(count - 1, *cur + 1);
    } else if (view != nullptr) {
      const int dir = (event.sym == XKB_KEY_Down || event.sym == XKB_KEY_Page_Down) ? 1 : -1;
      const bool page = event.sym == XKB_KEY_Page_Down || event.sym == XKB_KEY_Page_Up;
      next = view->verticalIndex(*cur, dir, page);
    } else if (event.sym == XKB_KEY_Down) {
      next = std::min(count - 1, *cur + 1);
    } else {
      next = *cur > 0 ? *cur - 1 : 0;
    }
    next = std::min(next, count - 1);
    setFocus(next);
    if (view != nullptr) {
      view->setSelectedIndex(next, true);
      view->notifyDataChanged();
    }
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
    return true;
  }

  bool Application::handleViewKeyboard(const KeyboardEvent& event) {
    if (!event.pressed || event.preedit) {
      return false;
    }
    const bool ctrlOnly = (event.modifiers & KeyMod::Ctrl) != 0 &&
                          (event.modifiers & (KeyMod::Alt | KeyMod::Super | KeyMod::Shift)) == 0;
    if (ctrlOnly) {
      int mode = -1;
      if (event.sym == XKB_KEY_1) {
        mode = 0;
      } else if (event.sym == XKB_KEY_2) {
        mode = 1;
      } else if (event.sym == XKB_KEY_3) {
        mode = 2;
      }
      if (mode >= 0) {
        switch (m_page) {
        case Page::Albums:
          if (mode == 2) {
            return false;
          }
          setAlbumsListView(mode == 1);
          return true;
        case Page::Artists:
          if (mode == 2) {
            return false;
          }
          setPageGridView(Page::Artists, mode == 0);
          return true;
        case Page::Playlists:
          if (mode == 2) {
            return false;
          }
          setPageGridView(Page::Playlists, mode == 0);
          return true;
        case Page::Folders:
          setFoldersViewMode(mode);
          return true;
        default:
          return false;
        }
      }
      if (showingGrid()) {
        if (event.sym == XKB_KEY_equal || event.sym == XKB_KEY_KP_Add || event.sym == XKB_KEY_plus) {
          setGridZoomStep(m_gridZoomStep + 1);
          return true;
        }
        if (event.sym == XKB_KEY_minus || event.sym == XKB_KEY_KP_Subtract) {
          setGridZoomStep(m_gridZoomStep - 1);
          return true;
        }
        if (event.sym == XKB_KEY_0 || event.sym == XKB_KEY_KP_0) {
          setGridZoomStep(2);
          return true;
        }
      }
      return false;
    }
    if ((event.modifiers & kStrictBindingMods) != 0) {
      return false;
    }
    switch (m_page) {
    case Page::Albums:
      if (m_albumsListView) {
        return handleListNavigation(event);
      }
      return handleGridNavigation(event, m_albumAdapter.get(), m_albumGrid,
                                  [this] { return m_albumAdapter->focusIndex; },
                                  [this](std::optional<std::size_t> v) { m_albumAdapter->focusIndex = v; },
                                  [this](std::size_t i) { m_albumAdapter->activateIndex(i, false); });
    case Page::Artists:
      if (m_artistsGridView) {
        return handleGridNavigation(event, m_entityGridAdapter.get(), m_entityGrid,
                                    [this] { return m_entityGridAdapter->focusIndex; },
                                    [this](std::optional<std::size_t> v) { m_entityGridAdapter->focusIndex = v; },
                                    [this](std::size_t i) { m_entityGridAdapter->activateIndex(i, false); });
      }
      return handleListNavigation(event);
    case Page::Playlists:
      if (m_playlistsGridView) {
        return handleGridNavigation(event, m_entityGridAdapter.get(), m_entityGrid,
                                    [this] { return m_entityGridAdapter->focusIndex; },
                                    [this](std::optional<std::size_t> v) { m_entityGridAdapter->focusIndex = v; },
                                    [this](std::size_t i) { m_entityGridAdapter->activateIndex(i, false); });
      }
      return handleListNavigation(event);
    case Page::Tracks:
    case Page::AlbumDetail:
    case Page::PlaylistDetail:
    case Page::Queue:
      return handleListNavigation(event);
    case Page::Folders:
      if (m_foldersViewMode == 1) {
        return handleListNavigation(event);
      }
      if (m_foldersViewMode == 0) {
        return handleGridNavigation(event, m_entityGridAdapter.get(), m_entityGrid,
                                    [this] { return m_entityGridAdapter->focusIndex; },
                                    [this](std::optional<std::size_t> v) { m_entityGridAdapter->focusIndex = v; },
                                    [this](std::size_t i) { m_entityGridAdapter->activateIndex(i, false); });
      }
      return false;
    default:
      return false;
    }
  }

  void Application::onKeyboardEvent(const KeyboardEvent& event) {
    if (m_surface == nullptr) {
      return;
    }
    m_keyboardModifiers = event.modifiers;
    // Keybinding capture (Settings): swallow input until a key is
    // pressed; Escape cancels, other keys become the new binding.
    if (m_captureAction.has_value()) {
      if (event.pressed && !event.preedit) {
        if (event.sym == XKB_KEY_Escape) {
          m_captureAction.reset();
          requestRebuild();
          return;
        }
        if (event.sym != 0 && !isModifierKeysym(event.sym)) {
          setBinding(*m_captureAction, KeyBinding{event.sym, event.modifiers & kAllBindingMods});
          m_captureAction.reset();
          requestRebuild();
        }
      }
      return;
    }
    if (event.pressed && !event.preedit && matchesBinding(m_bindGlobalSearch, event)) {
      toggleGlobalSearch();
      return;
    }
    if (m_menuVisible && event.pressed && !event.preedit &&
        (event.sym == XKB_KEY_Escape || matchesBinding(m_bindBack, event))) {
      hideEntityMenu();
      return;
    }
    if (m_settingsDialogOpen && event.pressed && !event.preedit &&
        (event.sym == XKB_KEY_Escape || matchesBinding(m_bindBack, event))) {
      closeSettingsDialog();
      return;
    }
    // Start typing anywhere outside a text field to jump straight into
    // the current page's search field; the character is delivered there
    // by the dispatch below. Keys already bound to actions keep their
    // shortcuts, and pages without a search field are unaffected.
    const bool boundToAction = matchesBinding(m_bindTogglePause, event) || matchesBinding(m_bindNext, event) ||
        matchesBinding(m_bindPrevious, event) || matchesBinding(m_bindBack, event);
    if (!boundToAction && !m_settingsDialogOpen && !m_globalSearchOpen && !m_searchFieldFocused &&
        m_searchInput != nullptr && event.pressed &&
        !event.preedit && event.utf32 >= 0x21 && event.utf32 != 0x7f &&
        (event.modifiers & kStrictBindingMods) == 0) {
      // Expands the collapsed magnifier field (or refocuses it) — the
      // character itself is delivered by the dispatch below.
      setSearchExpanded(true);
    }
    if (m_globalSearchOpen) {
      if (event.pressed && !event.preedit) {
        if (event.sym == XKB_KEY_Escape || matchesBinding(m_bindBack, event)) {
          closeGlobalSearch();
          return;
        }
        if (event.sym == XKB_KEY_Up) {
          moveSearchSelection(-1);
          return;
        }
        if (event.sym == XKB_KEY_Down) {
          moveSearchSelection(1);
          return;
        }
        if (event.sym == XKB_KEY_Return || event.sym == XKB_KEY_KP_Enter) {
          activateSearchSelection();
          return;
        }
      }
    } else if (m_searchFieldFocused && !m_settingsDialogOpen) {
      if (event.pressed && !event.preedit && matchesBinding(m_bindBack, event)) {
        clearActiveSearch();
        setSearchExpanded(false);
        return;
      }
    } else if (!m_settingsDialogOpen) {
      if (event.pressed && !event.preedit) {
        bool handled = true;
        if (matchesBinding(m_bindTogglePause, event)) {
          m_worker.togglePause();
        } else if (matchesBinding(m_bindNext, event)) {
          m_worker.playNext();
        } else if (matchesBinding(m_bindPrevious, event)) {
          m_worker.playPrevious();
        } else if (matchesBinding(m_bindUndo, event)) {
          undoQueueAction();
        } else if (matchesBinding(m_bindRedo, event)) {
          redoQueueAction();
        } else if (handleQueueKeyboard(event)) {
          handled = true;
        } else if (handleViewKeyboard(event)) {
          handled = true;
        } else if (matchesBinding(m_bindBack, event)) {
          if (m_page == Page::Queue) {
            // Same resets as closeQueueView (this path bypasses it).
            m_queueQuery.clear();
            m_searchExpanded = false;
            m_clearArmed = false;
            m_page = m_pageBeforeOverlay;
          } else if (m_page == Page::NowPlaying) {
            m_page = m_pageBeforeOverlay;
          } else if (m_page == Page::AlbumDetail) {
            m_page = (m_albumOpenedFromArtist && !m_selectedArtist.empty()) ? Page::ArtistDetail : Page::Albums;
            m_albumOpenedFromArtist = false;
          } else if (m_page == Page::ArtistDetail) {
            m_page = Page::Artists;
          } else if (m_page == Page::Folders) {
            if (m_folderPath.empty()) {
              handled = false;
            } else {
              navigateUpFolder();
            }
          } else if (m_page == Page::PlaylistDetail) {
            m_page = Page::Playlists;
          } else if (!m_artistFilter.empty()) {
            m_artistFilter.clear();
            rebuildVisibleAlbums();
          } else if (handleViewKeyboard(event)) {
            handled = true;
          } else {
            handled = false;
          }
          if (handled) {
            requestRebuild();
          }
        } else {
          handled = false;
        }
        if (handled) {
          return;
        }
      }
    }
    m_inputDispatcher.keyEvent(event.sym, event.utf32, event.modifiers, event.pressed, event.preedit);
    if (m_sceneRoot != nullptr && m_sceneRoot->layoutDirty()) {
      m_surface->requestLayout();
    } else if (m_sceneRoot != nullptr && m_sceneRoot->paintDirty()) {
      m_surface->requestRedraw();
    }
  }

} // namespace mpdplayer
