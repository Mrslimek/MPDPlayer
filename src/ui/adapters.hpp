#pragma once

#include "models/models.hpp"
#include "ui/controls/virtual_grid_view.h"
#include "ui/controls/virtual_list_view.h"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

class Renderer;

namespace mpdplayer {

  // Album grid backed by a borrowed, filtered view of the library albums.
  class AlbumGridAdapter final : public VirtualGridAdapter {
  public:
    const std::vector<const Album*>* visibleAlbums = nullptr;
    Renderer* renderer = nullptr;
    std::function<std::string(const Album&)> artPathFor;
    std::function<void(const Album&)> onNeedsArtwork;
    std::function<void(std::size_t)> onActivateAlbum;
    std::function<void(const std::vector<std::string>&, bool, bool)> onPlayAlbum;
    std::function<void(const Album*, Node*, float, float)> onShowAlbumMenu;
    std::function<bool(const std::string&)> activationGate;
    // Release-based activation capture (Luciole model): a press only
    // records the tile; activation fires on release on the same tile
    // unless a drag intervened.
    std::optional<std::size_t> pressedIndex;
    std::optional<std::size_t> contextSelectedIndex;
    Node* contextSelectedTile = nullptr;
    std::unordered_map<std::size_t, Node*> boundTiles;
    std::optional<std::size_t> focusIndex;
    bool focusRingVisible = false;
    std::string currentTrackUri;
    bool currentIsPlaying = false;

    [[nodiscard]] std::size_t itemCount() const override;
    [[nodiscard]] std::unique_ptr<Node> createTile() override;
    void bindTile(Node& tile, std::size_t index, bool selected, bool hovered) override;
    void onActivate(std::size_t index) override;
    // Open the album at `index`; gated=false bypasses the double-click
    // gate (keyboard Enter activation).
    void activateIndex(std::size_t index, bool gated);
    // True when `index` is the currently playing album (its tile shows
    // the state-only equalizer instead of the hover Play/Pause button).
    [[nodiscard]] bool isCurrentAlbumPlayingAt(std::size_t index) const;
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> index) override;
    bool onPointerDrag(std::optional<std::size_t> index, float localX, float localY, float cellWidth,
                       float cellHeight) override;
    void onPointerCancel() override;
    void onSecondaryActivate(std::size_t index, float anchorX, float anchorY) override;
    void releaseTile(Node& tile, Renderer& renderer) override;
    void destroyTile(Node& tile) override;
    // Hover Play button on the artwork: visible while the pointer is
    // over its rect, and presses there play instead of activating.
    bool overlayHitTest(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                        float cellHeight) const override;
    void applyOverlayHover(Node& tile, bool hovered) override;
    bool onPointerPress(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                        float cellHeight) override;
  };

  enum class EntityGridMode : std::uint8_t {
    Artists,
    Playlists,
    Folders,
  };

  // Card grid shared by the Artists/Playlists/Folders pages
  // (the grid counterpart of TrackListAdapter's list modes). Tiles show
  // artwork (or a placeholder glyph), title, subtitle and a hover Play
  // button. Single click selects (grid selection highlight); double
  // click activates — opens the entity, or plays a folder's track.
  class EntityGridAdapter final : public VirtualGridAdapter {
  public:
    EntityGridMode mode = EntityGridMode::Artists;
    const std::vector<ArtistInfo>* artists = nullptr;
    const std::vector<PlaylistInfo>* playlists = nullptr;
    const FolderListing* folder = nullptr;
    const std::vector<std::size_t>* folderTrackCounts = nullptr;
    Renderer* renderer = nullptr;
    std::string highlightQuery;
    // Currently playing track + transport state (set from the
    // playback snapshot); drives the artwork equalizer overlay.
    Track currentTrack;
    bool hasCurrentTrack = false;
    bool currentIsPlaying = false;

    std::function<void(const std::string&)> onOpenArtist;
    std::function<void(const std::string&)> onPlayArtist;
    std::function<void(const std::string&)> onOpenPlaylist;
    std::function<void(const std::string&)> onPlayPlaylist;
    std::function<void(const Track&, int)> onPlayTrack;
    std::function<void(const std::string&)> onOpenFolder;
    std::function<void(const std::string&)> onPlayFolder;
    std::function<std::string(const Track&)> artPathForTrack;
    std::function<void(const Track&)> onNeedsArtworkForTrack;
    std::function<std::string(const std::string&)> artPathForArtist;
    std::function<void(const std::string&)> onNeedsArtistArtwork;
    std::function<bool(const std::string&)> activationGate;
    std::function<std::string(const std::string&, int)> iconPathFor;
    std::function<void(const std::string&, Node*, float, float)> onShowArtistMenu;
    std::function<void(const std::string&, Node*, float, float)> onShowPlaylistMenu;
    std::function<void(const std::string&, Node*, float, float)> onShowFolderMenu;
    std::function<void(const Track&, int, Node*, float, float)> onShowTrackMenu;
    std::optional<std::size_t> pressedIndex;
    std::optional<std::size_t> contextSelectedIndex;
    Node* contextSelectedTile = nullptr;
    std::unordered_map<std::size_t, Node*> boundTiles;
    std::optional<std::size_t> focusIndex;
    bool focusRingVisible = false;

    [[nodiscard]] std::size_t itemCount() const override;
    [[nodiscard]] std::unique_ptr<Node> createTile() override;
    void bindTile(Node& tile, std::size_t index, bool selected, bool hovered) override;
    void onActivate(std::size_t index) override;
    void activateIndex(std::size_t index, bool gated);
    PointerReleaseResult onPointerRelease(std::optional<std::size_t> index) override;
    bool onPointerDrag(std::optional<std::size_t> index, float localX, float localY, float cellWidth,
                       float cellHeight) override;
    void onPointerCancel() override;
    void onSecondaryActivate(std::size_t index, float anchorX, float anchorY) override;
    void releaseTile(Node& tile, Renderer& renderer) override;
    void destroyTile(Node& tile) override;
    bool overlayHitTest(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                        float cellHeight) const override;
    void applyOverlayHover(Node& tile, bool hovered) override;
    bool onPointerPress(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                        float cellHeight) override;
    // True when `index` represents the currently playing entity
    // (credited artist / folder containing the track / the track
    // itself); its tile shows the state-only equalizer instead of
    // the hover Play button. Playlists never match (contents are
    // not loaded per tile).
    [[nodiscard]] bool isCurrentEntityAt(std::size_t index) const;
  };

  enum class TrackListMode : std::uint8_t {
    Tracks,
    Queue,
    AlbumTracks,
    PlaylistTracks,
    Artists,
    Playlists,
    Folders,
    // Artist page: album header rows interleaved with their tracks.
    ArtistGrouped,
    // Albums page in list form (one row per album).
    AlbumsList,
  };

  // One entry of the grouped artist-page list. Header items carry the
  // album plus its (filtered) track URIs; `track` then holds the first
  // of those tracks as the artwork representative.
  struct ArtistGroupedItem {
    bool isHeader = false;
    bool collapsed = false;
    const Album* album = nullptr;
    Track track;
    std::vector<std::string> albumUris;
  };

  // Shared row list for tracks, queue, artists, playlists and folders.
  class TrackListAdapter final : public VirtualListAdapter {
  public:
    TrackListMode mode = TrackListMode::Tracks;
    const std::vector<Track>* tracks = nullptr;
    const std::vector<ArtistInfo>* artists = nullptr;
    const std::vector<PlaylistInfo>* playlists = nullptr;
    const FolderListing* folder = nullptr;
    const std::vector<ArtistGroupedItem>* artistItems = nullptr;
    const std::vector<const Album*>* albums = nullptr;
    const std::vector<TrackColumnDef>* trackColumns = nullptr;
    const std::vector<std::size_t>* folderTrackCounts = nullptr;
    int currentQueuePos = -1;
    // Whether the current queue track is playing (vs paused), for
    // the equalizer indicator animation in queue rows.
    bool currentIsPlaying = false;
    // Currently playing track (set from the playback snapshot);
    // drives current-row equalizers in every list mode.
    Track currentTrack;
    bool hasCurrentTrack = false;

    std::function<void(const Track&, int)> onPlayTrack;
    std::function<void(int)> onPlayQueuePos;
    std::function<void(int)> onDeleteQueuePos;
    std::function<void(int, int)> onMoveQueuePos;
    std::function<void(const std::string&)> onOpenArtist;
    std::function<void(const std::string&)> onPlayArtist;
    std::function<void(const std::string&)> onPlayPlaylist;
    std::function<void(const Track&, int, Node*, float, float)> onShowTrackMenu;
    std::function<void(const Album*, Node*, float, float)> onShowAlbumMenu;
    std::function<void(const std::string&, Node*, float, float)> onShowArtistMenu;
    std::function<void(const std::string&, Node*, float, float)> onShowPlaylistMenu;
    std::function<void(const std::string&, Node*, float, float)> onShowFolderMenu;
    std::function<void(const std::string&)> onOpenPlaylist;
    std::function<void(const std::string&)> onOpenFolder;
    std::function<void(const std::string&)> onPlayFolder;
    std::function<void(const std::vector<std::string>&)> onPlayAlbumUris;
    std::function<void(const std::string&, bool)> onOpenAlbum;
    std::function<void(const std::string&)> onToggleAlbum;
    std::function<std::string(const Track&)> artPathForTrack;
    std::function<void(const Track&)> onNeedsArtworkForTrack;
    std::function<std::string(const std::string&)> artPathForArtist;
    std::function<void(const std::string&)> onNeedsArtistArtwork;
    std::function<bool(const std::string&)> activationGate;
    std::function<std::string(const std::string&, int)> iconPathFor;
    std::string highlightQuery;

    // Stable identity of the entity at `index` ("album:<key>",
    // "artist:<name>", "track:<uri>", …), used for single-click
    // selection tracking and the double-click gate. Empty when the
    // index is out of range.
    [[nodiscard]] std::string keyForIndex(std::size_t index) const;
    // Entity key of the most recently clicked row (single-click
    // selection highlight follows it across rebinds/refilters).
    std::string selectedKey;
    TrackListMode selectedMode = TrackListMode::Tracks;
    std::unordered_map<std::size_t, Node*> boundRows;
    Node* contextSelectedRow = nullptr;
    std::optional<std::size_t> focusIndex;
    bool focusRingVisible = false;
    // Queue drag-reorder (grip handle; see TrackListAdapter::onQueueDrag*).
    // While a queue find/filter is active the adapter indexes a
    // filtered copy, so row actions use Track::pos (the real queue
    // position) and drag-reorder is disabled (queueFiltered).
    bool queueFiltered = false;
    VirtualListView* listView = nullptr;
    Box* queueDropIndicator = nullptr;
    Node* queueDropContainer = nullptr;
    void updateQueueDropIndicator(Node* targetNode, bool pastEnd);
    void hideQueueDropIndicator();
    struct QueueDragState {
      bool active = false;
      bool moved = false;
      std::size_t fromIndex = 0;
      float startSceneX = 0.0F;
      float startSceneY = 0.0F;
      std::optional<std::size_t> insertionIndex;
      Node* dragRowNode = nullptr;
    };
    QueueDragState queueDrag;
    void onQueueDragPress(std::size_t index, Node* rowNode, float sceneX, float sceneY, bool pressed);
    void onQueueDragMotion(std::size_t index, float sceneX, float sceneY);

    [[nodiscard]] std::size_t itemCount() const override;
    [[nodiscard]] std::uint64_t itemKey(std::size_t index) const override;
    [[nodiscard]] bool itemInteractive(std::size_t index) const override;
    float measureItem(Renderer& renderer, std::size_t index, float width) override;
    [[nodiscard]] std::unique_ptr<Node> createItem() override;
    void bindItem(Renderer& renderer, Node& item, std::size_t index, float width, bool hovered) override;
    void onActivate(std::size_t index) override;
    void onSecondaryActivate(std::size_t index, float anchorX, float anchorY) override;
    // Forced activation for keyboard Enter: same dispatch as
    // onActivate but bypassing the double-click gate.
    void activateIndex(std::size_t index, bool gated);
  };

} // namespace mpdplayer
