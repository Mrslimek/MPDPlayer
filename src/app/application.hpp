#pragma once

#include "core/input/key_modifiers.h"
#include "models/models.hpp"
#include "metadata/artist_artwork.hpp"
#include "theme/noctalia_palette.hpp"
#include "mpd/mpd_worker.hpp"
#include "render/animation/animation_manager.h"
#include "render/core/async_texture_cache.h"
#include "render/gl_shared_context.h"
#include "render/render_context.h"
#include "render/scene/input_dispatcher.h"
#include "system/icon_resolver.hpp"
#include "system/mpris_server.hpp"
#include "ui/adapters.hpp"
#include "ui/controls/scroll_view.h"
#include "wayland/wayland_connection.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <set>
#include <unordered_set>
#include <vector>
#include <xkbcommon/xkbcommon-keysyms.h>

#ifndef SIRINIA_VERSION
#define SIRINIA_VERSION "0.0.2" // fallback; meson defines it from project version
#endif

class Button;
class Flex;
class InputArea;
class Glyph;
class Image;
class Input;
class Label;
class Node;
class Renderer;
class Slider;
class ToplevelSurface;

namespace mpdplayer {

  enum class Page : std::uint8_t {
    Albums,
    Artists,
    Tracks,
    Folders,
    Playlists,
    Queue,
    AlbumDetail,
    PlaylistDetail,
    ArtistDetail,
    Settings,
    NowPlaying,
  };

  enum class DatabaseUpdateState : std::uint8_t { Idle, Running, Done };

  // One configurable shortcut: an XKB keysym plus a KeyMod modifier mask
  // (Ctrl/Alt/Super always compared; Shift only when bound).
  struct KeyBinding {
    std::uint32_t sym = 0;
    std::uint32_t mods = 0;
    bool operator==(const KeyBinding&) const = default;
  };

  enum class KeyAction : std::uint8_t { TogglePause, Next, Previous, GlobalSearch, Back, Undo, Redo };

  // One reversible queue mutation (move / delete / clear), recorded
  // when issued through Application's queue methods so Ctrl+Z /
  // Ctrl+Y (bindable like every other action) can undo/redo it.
  // Positions refer to the queue at issue time; execution validates
  // them against the current queue size.
  struct QueueUndoAction {
    enum class Kind : std::uint8_t { Move, Delete, Clear };
    Kind kind = Kind::Move;
    int from = -1; // Move: original position
    int to = -1; // Move: destination position
    int pos = -1; // Delete: position the URI was removed from
    std::string uri; // Delete: removed track URI
    std::vector<std::string> uris; // Clear: whole queue URIs before clearing
  };

  enum class GlobalSearchKind : std::uint8_t { Artist, Album, Track, Playlist };

  struct GlobalSearchResults {
    std::vector<const ArtistInfo*> artists;
    std::vector<const Album*> albums;
    std::vector<const Track*> tracks;
    std::vector<const PlaylistInfo*> playlists;
    [[nodiscard]] std::size_t total() const noexcept {
      return artists.size() + albums.size() + tracks.size() + playlists.size();
    }
  };

  class Application {
  public:
    Application();
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;

    int run();

    // ---- Used by the UI adapters (main_window.cpp) ----
    [[nodiscard]] Renderer* renderer() const noexcept { return m_renderer; }
    [[nodiscard]] const std::string& artPathFor(const Album& album);
    void requestArtworkFor(const Album& album);
    [[nodiscard]] std::string artPathForTrack(const Track& track);
    void requestArtworkForTrack(const Track& track);
    [[nodiscard]] std::string artPathForArtist(const std::string& name);
    void requestArtistArtwork(const std::string& name);
    void setArtistImagesEnabled(bool enabled);
    void openAlbumAt(std::size_t visibleIndex);
    void playTrackInContext(const Track& track, int position);
    void playLibraryTrack(const Track& track);
    void playArtist(const std::string& name);
    // "Add to queue" menu actions: append the entity's tracks (the
    // same resolution/order Play uses) to the queue end. Playback
    // and the existing queue are left untouched.
    void addTrackToQueue(const Track& track);
    void addAlbumToQueue(const Album& album);
    void addArtistToQueue(const std::string& name);
    void addPlaylistToQueue(const std::string& name);
    void addFolderToQueue(const std::string& path);
    void setNavPageHidden(Page page, bool hidden);
    // System icon-theme lookup (folder icons etc., Luciole-style).
    [[nodiscard]] const std::string& themeIconPath(const std::string& name, int targetSize);
    void setAlbumsListView(bool list);
    void setPageGridView(Page page, bool grid);
    void setFoldersViewMode(int mode);
    // Double-click gate for entity activation (Luciole file-view
    // model): the first click on an entity only records it (the row/
    // tile is highlighted as selected), and a second click on the
    // same entity within 400 ms activates it — opens albums/artists/
    // playlists/folders, plays tracks. Explicit Play buttons are not
    // gated. There is no setting to change this.
    [[nodiscard]] bool activationAllowed(const std::string& key);
    struct EntityMenuItem {
      std::string label;
      std::string glyph;
      bool danger = false;
      bool enabled = true;
      std::function<void()> action;
    };
    void showEntityMenu(Node* anchor, float offsetX, float offsetY, std::vector<EntityMenuItem> items);
    void hideEntityMenu();
    void showTrackMenu(Node* anchor, float offsetX, float offsetY, const Track& track, int queuePos);
    void showAlbumMenu(Node* anchor, float offsetX, float offsetY, const Album& album);
    void showArtistMenu(Node* anchor, float offsetX, float offsetY, const std::string& name);
    void showPlaylistMenu(Node* anchor, float offsetX, float offsetY, const std::string& name);
    void showFolderMenu(Node* anchor, float offsetX, float offsetY, const std::string& path);
    [[nodiscard]] std::vector<std::string> artistCollectionUris(const std::string& name) const;
    void toggleAlbumCollapsed(const std::string& albumKey);
    void playQueuePosition(int pos);
    void deleteQueuePosition(int pos);
    void moveQueuePosition(int from, int to);
    // Clear the whole queue (recorded for undo; see QueueUndoAction).
    void clearQueue();
    // Undo/redo the last queue mutation (move/delete/clear).
    void undoQueueAction();
    void redoQueueAction();
    void openArtist(const std::string& name);
    void openPlaylist(const std::string& name);
    void openFolder(const std::string& path);

    void syncPlaybackBar();
    void requestRebuild();

  private:
    void applyWorkerUpdate(WorkerUpdate update);
    void prepareFrame(bool needsUpdate, bool needsLayout);
    void buildScene(std::uint32_t width, std::uint32_t height);
    void onPointerEvent(const PointerEvent& event);
    void onKeyboardEvent(const KeyboardEvent& event);
    // View keyboard handling (Luciole-style): Ctrl+1/2/3 switches the
    // current page's display mode; zoom and arrow/Enter navigation
    // join this. Returns true when the key was consumed.
    bool handleViewKeyboard(const KeyboardEvent& event);
    [[nodiscard]] float gridCellWidth() const;
    [[nodiscard]] bool showingGrid() const;
    void setGridZoomStep(int step);
    void setKeyboardModality(bool on);
    bool handleListNavigation(const KeyboardEvent& event);
    // Queue-page keyboard ops (Delete removes the focused row,
    // Alt+Up/Down reorders it); only reached with no text field
    // focused. Returns true when the key was consumed.
    bool handleQueueKeyboard(const KeyboardEvent& event);
    // Record a queue mutation for undo (clears the redo stack);
    // executeQueueAction applies one direction without recording.
    void recordQueueAction(QueueUndoAction action);
    void executeQueueAction(const QueueUndoAction& action, bool inverse);
    // Invalidate undo history (queue replaced by a Play action).
    void clearQueueUndo();
    // Scroll the Queue list to the currently playing track and focus
    // its row (no-op when stopped or filtered out by the find query).
    void jumpToCurrentQueueTrack();
    bool handleGridNavigation(const KeyboardEvent& event, VirtualGridAdapter* adapter, VirtualGridView* view,
                              const std::function<std::optional<std::size_t>()>& getFocus,
                              const std::function<void(std::optional<std::size_t>)>& setFocus,
                              const std::function<void(std::size_t)>& activateForced);
    // Settings page (Luciole-style nav + cards + search): row registry
    // for in-place search filtering without rebuilding the scene.
    struct SettingsSearchRow {
      Node* node = nullptr;
      int card = -1;
      int page = 0;
      std::string text;
    };
    struct SettingsCardRef {
      Flex* node = nullptr;
      int page = 0;
    };
    void registerSettingsRow(Node* node, int card, int page, const std::string& text);
    void applySettingsSearch();
    void selectSettingsSection(int index);
    void clearSettingsSearch();
    void openSettingsDialog();
    void closeSettingsDialog();
    void initMpris();
    void goToPage(Page page);
    void toggleQueueView();
    void openQueueView();
    void closeQueueView();
    void toggleNowPlayingView();
    void openNowPlayingView();
    void closeNowPlayingView();
    void requestLayout();
    void rebuildVisibleAlbums();
    [[nodiscard]] const SortSpec* sortSpecFor(Page page) const;
    void setSort(Page page, SortSpec spec);
    [[nodiscard]] std::string sortSummary(Page page) const;
    void showSortMenu(Page page, Node* anchor, float offsetX, float offsetY);
    void persistTrackColumns();
    void refreshTracksHeaderCells();
    void tracksHeaderPressed(int cell, bool resizing, float sceneX);
    void tracksHeaderMoved(int cell, float sceneX);
    void tracksHeaderClicked(int cell);
    const Album* findAlbum(const std::string& key) const;
    [[nodiscard]] std::filesystem::path artCachePathFor(const Album& album) const;
    [[nodiscard]] std::filesystem::path artCachePathForKey(const std::string& key) const;
    [[nodiscard]] std::string artPathForKey(const std::string& key);
    void rebuildArtistDetail();
    void applyArtistArtwork(ArtistArtworkUpdate update);
    void requestFolderListing(const std::string& path);
    void navigateUpFolder();
    void adoptFolderListing(const FolderListing& listing);
    // Miller (columns) view for Folders: one level per path component,
    // each backed by its own TrackListAdapter clone.
    struct MillerLevel {
      std::string path;
      FolderListing listing;
      std::vector<std::size_t> counts;
      FolderListing filtered;
      std::vector<std::size_t> filteredCounts;
      bool loaded = false;
    };
    void initMillerFromPath(const std::string& path);
    void refreshMillerLevels();
    void requestMillerListing(const std::string& path);
    void openMillerFolder(int column, const std::string& path);
    void updateArtworkImage(Image& image, const std::string& key);
    void refreshStatusLabels();
    void applySearchFilters();
    // Rebuild m_visibleQueue from the playback queue + find query
    // (copies keep their real queue position in Track::pos).
    void rebuildVisibleQueue();
    void applyGlobalSearch();
    void rebuildSearchResultsPanel();
    void activateSearchResult(GlobalSearchKind kind, std::size_t index);
    void activateSearchSelection();
    void moveSearchSelection(int delta);
    void toggleGlobalSearch();
    void closeGlobalSearch();
    void clearActiveSearch();
    void setSearchExpanded(bool expanded);
    void recordSearchHistory(const std::string& query);
    void queueSearchApply();
    void queueGlobalSearchApply();
    void syncNowPlaying();
    void syncSidebarHandle();
    void showVolumePopup();
    void hideVolumePopup();
    void scheduleVolumePopupHide();
    void refreshVolumePopup();
    void sidebarHandlePressed(float sceneX);
    void sidebarHandleMoved(float sceneX);
    // Tooltip host side: the lib only stores tooltip text on the
    // hovered InputArea; rendering the popup is the app's job.
    void onTooltipHoverChanged(InputArea* newArea);
    void dismissTooltipPopup();
    void showTooltip();
    void refreshTooltip();
    [[nodiscard]] std::string tooltipTextOf(InputArea* area) const;
    KeyBinding& bindingRef(KeyAction action);
    [[nodiscard]] KeyBinding bindingFor(KeyAction action) const;
    [[nodiscard]] static KeyBinding defaultBindingFor(KeyAction action);
    [[nodiscard]] static std::string describeBinding(const KeyBinding& binding);
    void setBinding(KeyAction action, const KeyBinding& binding);
    void resetBinding(KeyAction action);
    void resetAllBindings();
    void beginCapture(KeyAction action);
    [[nodiscard]] bool matchesBinding(const KeyBinding& binding, const KeyboardEvent& event) const;

    WaylandConnection m_wayland;
    GlSharedContext m_glShared;
    RenderContext m_renderContext;
    AsyncTextureCache m_asyncTextures;
    AnimationManager m_animations;
    InputDispatcher m_inputDispatcher;
    MpdWorker m_worker;
    NoctaliaPaletteWatcher m_paletteWatcher;

    std::unique_ptr<ToplevelSurface> m_surface;
    std::unique_ptr<Node> m_sceneRoot;
    // Playback bar subtree, built once and reattached across scene
    // rebuilds so its layout never shifts when pages toggle.
    std::unique_ptr<Node> m_playbackBarWidget;
    Node* m_playbackBarNode = nullptr;
    Node* m_background = nullptr;
    Flex* m_mainColumn = nullptr;
    // Sidebar rail width, persisted in settings.txt.
    float m_sidebarWidth = 48.0F;
    Flex* m_sidebarNode = nullptr;
    InputArea* m_sidebarHandle = nullptr;
    bool m_sidebarDragging = false;
    float m_sidebarDragStartX = 0.0F;
    float m_sidebarDragStartWidth = 0.0F;
    wl_output* m_output = nullptr;
    Renderer* m_renderer = nullptr;

    bool m_shutdown = false;
    bool m_rebuildRequested = true;
    bool m_pointerInside = false;
    std::uint32_t m_lastWidth = 0;
    std::uint32_t m_lastHeight = 0;
    std::chrono::steady_clock::time_point m_nextRefresh{};

    // Library / playback state, mutated only on the UI thread.
    LibrarySnapshot m_library;
    PlaybackSnapshot m_playback;
    std::vector<ArtistInfo> m_artists;
    Page m_page = Page::Albums;
    // Queue and Now Playing are toggle full-page views over the
    // current section, not sidebar destinations: remember the page
    // underneath (shared, since only one overlay page is open at a
    // time) so closing returns there and the sidebar keeps its
    // selection.
    Page m_pageBeforeOverlay = Page::Albums;
    std::string m_artistFilter;
    std::string m_selectedAlbumKey;
    bool m_albumOpenedFromArtist = false;
    std::string m_selectedPlaylist;
    std::vector<Track> m_playlistTracks;
    bool m_playlistTracksLoaded = false;
    std::string m_selectedArtist;
    std::vector<const Album*> m_artistAlbums;
    std::vector<Track> m_artistTracks;
    std::vector<ArtistGroupedItem> m_artistGroupedItems;
    std::set<Page> m_hiddenNavPages;
    bool m_albumsListView = false;
    bool m_artistsGridView = false;
    bool m_playlistsGridView = false;
    // Folders display mode by segmented index: 0 grid, 1 list, 2 columns (Miller).
    int m_foldersViewMode = 1;
    SortSpec m_albumsSort;
    SortSpec m_artistsSort;
    SortSpec m_tracksSort;
    SortSpec m_playlistsSort;
    SortSpec m_foldersSort;
    std::vector<TrackColumnDef> m_trackColumns;
    struct TracksHeaderCellState {
      Flex* root = nullptr;
      InputArea* area = nullptr;
      Label* label = nullptr;
    };
    std::array<TracksHeaderCellState, 6> m_tracksHeaderCells{};
    struct TracksHeaderDragState {
      bool active = false;
      bool resizing = false;
      bool moved = false;
      float startSceneX = 0.0F;
      float startWidth = 0.0F;
      int cell = -1;
    };
    TracksHeaderDragState m_tracksHeaderDrag;
    std::string m_lastActivationKey;
    std::chrono::steady_clock::time_point m_lastActivationTime{};
    std::unordered_set<std::string> m_collapsedAlbums;
    ArtistArtworkProvider m_artistArtwork;
    IconResolver m_iconResolver;
    std::unique_ptr<MprisServer> m_mpris;
    std::unordered_map<std::string, std::string> m_artistArtByName;
    bool m_artistImagesEnabled = true;
    std::string m_folderPath;
    FolderListing m_folderListing;
    std::vector<std::size_t> m_folderTrackCounts;
    bool m_folderLoaded = false;
    // nullopt = no listing request in flight. A plain "" cannot be the
    // sentinel: "" is also the root folder path.
    std::optional<std::string> m_folderRequestedFor;
    std::string m_folderError;
    std::vector<MillerLevel> m_millerLevels;
    std::array<std::unique_ptr<TrackListAdapter>, 6> m_millerListAdapters;
    std::array<ScrollViewState, 6> m_millerScrollStates{};
    std::array<VirtualListView*, 6> m_millerListViews{};
    std::unordered_set<std::string> m_millerRequested;
    std::unordered_map<std::string, FolderListing> m_folderCache;
    std::vector<AudioOutputInfo> m_audioOutputs;
    bool m_audioOutputsLoaded = false;
    std::string m_audioOutputsError;
    DatabaseUpdateState m_databaseUpdateState = DatabaseUpdateState::Idle;
    // Debug/testing aids: MPDPLAYER_START_PAGE, MPDPLAYER_TEST_OPEN_ALBUM,
    // MPDPLAYER_TEST_ARTIST and MPDPLAYER_TEST_FOLDER.
    std::string m_testOpenAlbum;
    std::string m_testArtist;
    std::string m_testFolder;
    bool m_testAlbumApplied = false;
    std::vector<const Album*> m_visibleAlbums;

    // Search state (Phase 6): per-page contextual queries with filtered
    // copies for the adapters, plus the Ctrl+K global overlay.
    std::string m_albumsQuery;
    std::string m_artistsQuery;
    std::string m_tracksQuery;
    std::string m_foldersQuery;
    std::string m_playlistsQuery;
    // Queue find/filter (overlay page: cleared on open/close, not by
    // sidebar-tab switches). m_visibleQueue always backs the queue
    // adapter — a full copy when the query is empty, a filtered copy
    // (real positions preserved in Track::pos) otherwise.
    std::string m_queueQuery;
    std::vector<Track> m_visibleQueue;
    // Two-step Clear guard in the Queue header: first click arms
    // ("Click again to clear"), second within the deadline clears.
    bool m_clearArmed = false;
    std::chrono::steady_clock::time_point m_clearArmDeadline{};
    std::vector<ArtistInfo> m_visibleArtists;
    std::vector<PlaylistInfo> m_visiblePlaylists;
    std::vector<Track> m_visibleTracks;
    FolderListing m_filteredFolderListing;
    std::vector<std::size_t> m_filteredFolderCounts;
    bool m_searchPending = false;
    std::chrono::steady_clock::time_point m_searchDeadline{};
    bool m_searchFieldFocused = false;
    bool m_globalSearchOpen = false;
    std::string m_globalQuery;
    GlobalSearchResults m_globalResults;
    std::vector<std::pair<GlobalSearchKind, std::size_t>> m_globalFlat;
    int m_searchSelection = 0;
    bool m_globalSearchPending = false;
    std::chrono::steady_clock::time_point m_globalSearchDeadline{};
    std::vector<std::string> m_searchHistory;
    KeyBinding m_bindTogglePause{XKB_KEY_space, 0};
    KeyBinding m_bindNext{XKB_KEY_n, KeyMod::Ctrl};
    KeyBinding m_bindPrevious{XKB_KEY_p, KeyMod::Ctrl};
    KeyBinding m_bindGlobalSearch{XKB_KEY_k, KeyMod::Ctrl};
    KeyBinding m_bindBack{XKB_KEY_Escape, 0};
    KeyBinding m_bindUndo{XKB_KEY_z, KeyMod::Ctrl};
    KeyBinding m_bindRedo{XKB_KEY_y, KeyMod::Ctrl};
    std::vector<QueueUndoAction> m_undoStack;
    std::vector<QueueUndoAction> m_redoStack;
    std::optional<KeyAction> m_captureAction;

    // Artwork bookkeeping: key -> cache file, plus per-session request marks.
    std::unordered_map<std::string, std::string> m_artByKey;
    std::unordered_set<std::string> m_artRequested;
    std::unordered_set<std::string> m_artFailed;
    std::string m_barArtKey;
    std::string m_barArtPath;

    std::unique_ptr<AlbumGridAdapter> m_albumAdapter;
    std::unique_ptr<EntityGridAdapter> m_entityGridAdapter;
    std::unique_ptr<TrackListAdapter> m_listAdapter;
    ScrollViewState m_albumScrollState{};
    ScrollViewState m_listScrollState{};
    ScrollViewState m_detailScrollState{};
    ScrollViewState m_artistScrollState{};
    ScrollViewState m_albumDetailScrollState{};
    ScrollViewState m_globalSearchScrollState{};
    ScrollViewState m_settingsScrollState{};
    int m_settingsSection = 0;
    bool m_settingsDialogOpen = false;
    bool m_settingsDialogJustOpened = false;
    std::string m_settingsQuery;
    std::vector<SettingsSearchRow> m_settingsSearchRows;
    std::vector<SettingsCardRef> m_settingsCards;
    std::vector<Flex*> m_settingsPages;
    std::vector<Flex*> m_settingsHeadings;
    std::vector<Button*> m_settingsNavButtons;
    Input* m_settingsSearchInput = nullptr;
    Label* m_settingsNoResults = nullptr;
    ScrollView* m_settingsBodyScroll = nullptr;
    ScrollViewState m_artistsGridScrollState{};
    ScrollViewState m_playlistsGridScrollState{};
    ScrollViewState m_foldersGridScrollState{};

    // Persistent playback-bar / sidebar widgets, updated in place so the
    // one-second playback refresh never rebuilds the scene.
    Label* m_statusLabel = nullptr;
    Label* m_errorLabel = nullptr;
    Label* m_statsLabel = nullptr;
    Label* m_nowTitle = nullptr;
    Button* m_barArtistButton = nullptr;
    Button* m_barAlbumButton = nullptr;
    Label* m_barSeparatorLabel = nullptr;
    Label* m_timeLabel = nullptr;
    Label* m_durationLabel = nullptr;
    Button* m_playPauseButton = nullptr;
    Button* m_shuffleButton = nullptr;
    Button* m_repeatButton = nullptr;
    Button* m_consumeButton = nullptr;
    Button* m_queueButton = nullptr;
    Button* m_volumeButton = nullptr;
    Slider* m_volumePopupSlider = nullptr;
    std::unique_ptr<Node> m_volumePopupWidget;
    Node* m_volumePopupNode = nullptr;
    bool m_volumePopupVisible = false;
    bool m_volumePopupShowPending = false;
    std::unique_ptr<Node> m_menuWidget;
    std::unique_ptr<Node> m_menuOverlayWidget;
    Node* m_menuNode = nullptr;
    Node* m_menuOverlayNode = nullptr;
    bool m_menuVisible = false;
    std::optional<Track> m_npOverrideTrack;
    bool m_volumePopupHidePending = false;
    std::chrono::steady_clock::time_point m_volumePopupHideDeadline{};
    Slider* m_progressBar = nullptr;
    Image* m_nowArtwork = nullptr;
    Glyph* m_nowArtworkPlaceholder = nullptr;
    VirtualGridView* m_albumGrid = nullptr;
    VirtualGridView* m_entityGrid = nullptr;
    VirtualListView* m_listView = nullptr;
    int m_gridZoomStep = 2;
    float m_zoomScrollAccum = 0.0F;
    bool m_keyboardModality = false;
    std::uint32_t m_keyboardModifiers = 0;
    Label* m_searchCountLabel = nullptr;
    Input* m_searchInput = nullptr;
    Button* m_searchIconButton = nullptr;
    Flex* m_searchSpacer = nullptr;
    bool m_searchExpanded = false;
    const std::string* m_activeSearchQuery = nullptr;
    Input* m_globalSearchInput = nullptr;
    Flex* m_searchResultsBox = nullptr;
    // Expanded Now Playing (track details) page widgets. Metadata
    // rows are built per track; only the artwork is synced in place.
    Image* m_npArtwork = nullptr;
    Glyph* m_npArtPlaceholder = nullptr;
    std::string m_npArtKey;
    std::string m_npArtPath;
    std::string m_npUri;
    InputArea* m_tooltipArea = nullptr;
    bool m_tooltipPending = false;
    std::chrono::steady_clock::time_point m_tooltipDeadline{};
    bool m_tooltipVisible = false;
    std::string m_tooltipText;
    std::unique_ptr<Node> m_tooltipWidget;
    Node* m_tooltipNode = nullptr;
    Label* m_tooltipLabel = nullptr;
    std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);
  };

} // namespace mpdplayer
