#include "app/application.hpp"

#include "cursor-shape-v1-client-protocol.h"
#include "render/core/renderer.h"
#include "render/scene/input_area.h"
#include "ui/builders.h"
#include "ui/controls/box.h"
#include "ui/controls/button.h"
#include "ui/controls/flex.h"
#include "render/animation/motion_service.h"
#include "ui/controls/list_drag.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/controls/label.h"
#include "ui/controls/separator.h"
#include "ui/controls/slider.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "wayland/toplevel_surface.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <format>
#include <linux/input-event-codes.h>
#include <utility>

namespace mpdplayer {

  namespace {

    std::string joinParts(std::vector<std::string> parts, const char* separator = " — ") {
      std::string out;
      for (auto& part : parts) {
        if (part.empty()) {
          continue;
        }
        if (!out.empty()) {
          out += separator;
        }
        out += part;
      }
      return out;
    }

    // UI repeat mode: 0 = off, 1 = repeat queue, 2 = repeat current
    // track, 3 = stop after the current track (single oneshot).
    int repeatModeOf(const PlaybackSnapshot& playback) {
      if (playback.single == 2) {
        return 3;
      }
      if (playback.single == 1) {
        return 2;
      }
      return playback.repeat ? 1 : 0;
    }

    std::string escapeMarkup(std::string_view text) {
      std::string out;
      out.reserve(text.size());
      for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out.push_back(c); break;
        }
      }
      return out;
    }

    // Pango markup with the first case-insensitive match in the accent color.
    std::string highlightedMarkup(const std::string& text, const std::string& query) {
      const auto match = findSearchMatch(text, query);
      if (!match.has_value() || match->first == match->second) {
        return escapeMarkup(text);
      }
      const std::string hex = formatRgbHex(colorForRole(ColorRole::Primary));
      return escapeMarkup(std::string_view(text).substr(0, match->first)) + "<span foreground=\"" + hex + "\"><b>" +
          escapeMarkup(std::string_view(text).substr(match->first, match->second - match->first)) + "</b></span>" +
          escapeMarkup(std::string_view(text).substr(match->second));
    }

    struct AudioFormatParts {
      int rate = 0;
      int bits = 0;
      int channels = 0;
    };

    std::optional<AudioFormatParts> parseAudioFormat(const std::string& raw) {
      const std::size_t first = raw.find(':');
      if (first == std::string::npos) {
        return std::nullopt;
      }
      const std::size_t second = raw.find(':', first + 1);
      if (second == std::string::npos) {
        return std::nullopt;
      }
      const auto parsePart = [](std::string_view text, int& value) {
        const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
        return ec == std::errc{} && ptr == text.data() + text.size();
      };
      AudioFormatParts parts;
      if (!parsePart(std::string_view(raw).substr(0, first), parts.rate) ||
          !parsePart(std::string_view(raw).substr(first + 1, second - first - 1), parts.bits) ||
          !parsePart(std::string_view(raw).substr(second + 1), parts.channels)) {
        return std::nullopt;
      }
      return parts;
    }

    std::string fileNameOfUri(const std::string& uri) {
      std::string path = uri;
      if (path.starts_with("mock://")) {
        path = path.substr(7);
      }
      const std::size_t slash = path.find_last_of('/');
      return slash == std::string::npos ? path : path.substr(slash + 1);
    }

    std::string formatFileSize(std::uint64_t bytes) {
      if (bytes < 1024) {
        return std::format("{} B", bytes);
      }
      if (bytes < 1024 * 1024) {
        return std::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
      }
      if (bytes < 1024ULL * 1024 * 1024) {
        return std::format("{:.1f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
      }
      return std::format("{:.1f} GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
    }

    // Local file size when the track file is reachable from this
    // machine (real URI, or the conventional music directory);
    // remote libraries simply report nothing.
    std::optional<std::uint64_t> fileSizeOfTrack(const Track& track) {
      std::filesystem::path file(track.realUri);
      if (file.empty() && !track.uri.empty() && !track.uri.contains("://")) {
        if (const char* env = std::getenv("MPD_MUSIC_DIR"); env != nullptr && env[0] != '\0') {
          file = std::filesystem::path(env) / track.uri;
        } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
          file = std::filesystem::path(home) / "Music" / track.uri;
        }
      }
      if (file.empty()) {
        return std::nullopt;
      }
      std::error_code ec;
      const auto size = std::filesystem::file_size(file, ec);
      return ec ? std::nullopt : std::optional<std::uint64_t>(size);
    }

    std::vector<std::string> urisOf(const Album& album) {
      std::vector<std::string> uris;
      uris.reserve(album.tracks.size());
      for (const auto& track : album.tracks) {
        uris.push_back(track.uri);
      }
      return uris;
    }

    double totalDuration(const std::vector<Track>& tracks) {
      double total = 0.0;
      for (const auto& track : tracks) {
        total += track.durationSeconds;
      }
      return total;
    }

    constexpr float kTileOverhead = 64.0F;
    constexpr float kRowHeight = 54.0F;

    // One pooled album card: artwork box on top, title and artist below.
    // The grid sizes the tile; the tile frames its image to the cell.
    class AlbumTile final : public InputArea {
    public:
      AlbumTile() {
        setAcceptedButtons(buttonMask(BTN_LEFT));
        setCursorShape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
        auto layout = ui::column({
            .out = &m_layout,
            .align = FlexAlign::Stretch,
            .gap = 6.0F,
            .padding = 8.0F,
        });
        addChild(std::move(layout));

        auto host = ui::box({
            .out = &m_artHost,
            .styleRadius = Style::radiusLg,
            .configure = [](Box& box) {
              box.setClipChildren(true);
              box.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
            },
        });
        m_layout->addChild(std::move(host));
        m_artHost->addChild(ui::image({
            .out = &m_image,
            .fit = ImageFit::Cover,
            .styleRadius = Style::radiusLg,
            .visible = false,
            .participatesInLayout = false,
        }));
        m_artHost->addChild(ui::glyph({
            .out = &m_placeholder,
            .glyph = "music",
            .glyphSize = 40.0F,
            .color = colorSpecFromRole(ColorRole::Primary),
            .participatesInLayout = false,
        }));
        // State-only equalizer for the currently playing album: a
        // scrim + animated bars centered on the artwork (manual
        // geometry, no layout participation; see updateEqualizer).
        auto artScrim = ui::box({
            .fill = scaleAlpha(colorSpecFromRole(ColorRole::Scrim), 0.45F),
            .styleRadius = Style::radiusLg,
            .visible = false,
            .participatesInLayout = false,
        });
        m_artScrim = static_cast<Box*>(m_artHost->addChild(std::move(artScrim)));
        auto eqHost = ui::box({
            .fill = clearColorSpec(),
            .width = kEqHostW,
            .height = kEqHostH,
            .visible = false,
            .participatesInLayout = false,
        });
        m_eqHost = static_cast<Box*>(m_artHost->addChild(std::move(eqHost)));
        for (std::size_t i = 0; i < m_eqBars.size(); ++i) {
          auto bar = ui::box({
              .fill = colorSpecFromRole(ColorRole::Primary),
              .styleRadius = 2.0F,
              .participatesInLayout = false,
          });
          Box* barRaw = static_cast<Box*>(m_eqHost->addChild(std::move(bar)));
          m_eqBars[i] = barRaw;
          barRaw->setFrameSize(kEqBarWidth, 8.0F);
          barRaw->setPosition(kEqBarX[i], kEqHostH - 8.0F);
        }
        // Hover-only Play affordance at the artwork's bottom-right.
        m_playButton = static_cast<Button*>(m_artHost->addChild(ui::button({
            .glyph = "player-play-filled",
            .glyphSize = 16.0F,
            .variant = ButtonVariant::Primary,
            .tooltip = "Play this album",
            .minWidth = 32.0F,
            .minHeight = 32.0F,
            .padding = 4.0F,
            .styleRadius = Style::radiusLg,
            .width = 32.0F,
            .height = 32.0F,
            .visible = false,
            .participatesInLayout = false,
            .onClick = [this] {
              if (m_onPlayAlbum && !m_albumUris.empty()) {
                m_onPlayAlbum(m_albumUris, m_isCurrentAlbum, m_isPauseState);
              }
            },
            .configure = [](Button& button) {
              button.setTabStop(false);
              button.setCursorShape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
            },
        })));
        m_layout->addChild(ui::label({
            .out = &m_title,
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 1,
        }));
        m_layout->addChild(ui::label({
            .out = &m_artist,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = 1,
        }));
      }

      void setCellSize(float width, float height) {
        setSize(width, height);
        m_artWidth = std::max(0.0F, width - 16.0F);
        m_artHeight = std::max(0.0F, height - kTileOverhead);
        if (m_layout != nullptr) {
          m_layout->setFrameSize(width, height);
        }
        if (m_artHost != nullptr) {
          m_artHost->setFrameSize(m_artWidth, m_artHeight);
        }
        if (m_image != nullptr) {
          m_image->setPosition(0.0F, 0.0F);
          m_image->setFrameSize(m_artWidth, m_artHeight);
        }
        if (m_placeholder != nullptr) {
          m_placeholder->setGlyphSize(std::min(m_artWidth, m_artHeight) * 0.34F);
        }
        layoutPlayButton();
        layoutEqualizer();
        if (m_title != nullptr) {
          m_title->setMaxWidth(m_artWidth);
        }
        if (m_artist != nullptr) {
          m_artist->setMaxWidth(m_artWidth);
        }
      }

      void setOnPlayAlbum(std::function<void(const std::vector<std::string>&, bool, bool)> onPlay) {
        m_onPlayAlbum = std::move(onPlay);
      }

      // The button is always visible; overlay hover just grows it a
      // little (32px -> 38px), anchored to the artwork's bottom-right.
      void setPlayButtonOverlayHovered(bool hovered) {
        if (m_playButton == nullptr || hovered == m_overlayHovered) {
          return;
        }
        m_overlayHovered = hovered;
        const float size = hovered ? 38.0F : 32.0F;
        m_playButton->setSize(size, size);
        layoutPlayButton();
        // No explicit layout() here: setSize marks layout dirty and the
        // next arrange pass sizes the button's click area — calling
        // layout() re-entrantly from overlay-hover (which the grid can
        // invoke mid-arrange) crashed the app.
      }

      void layoutPlayButton() {
        if (m_playButton != nullptr) {
          const float size = m_playButton->width();
          m_playButton->setPosition(std::max(0.0F, m_artWidth - 8.0F - size),
                                    std::max(0.0F, m_artHeight - 8.0F - size));
        }
      }

      void bind(const Album& album, const std::string& artPath, Renderer* renderer, bool selected, bool hovered,
                bool isCurrentAlbum, bool isPauseState, bool focused) {
        m_renderer = renderer;
        m_isCurrentAlbum = isCurrentAlbum;
        m_isPauseState = isPauseState;
        if (m_playButton != nullptr) {
          // Visible only while the tile itself is hovered (and not
          // replaced by the equalizer while this album is playing);
          // grows when the pointer is over the button.
          m_playButton->setVisible(hovered && !isPauseState);
          m_playButton->setGlyph(isPauseState ? "player-pause-filled" : "player-play-filled");
          m_playButton->setTooltip(isPauseState ? "Pause this album"
                                       : isCurrentAlbum ? "Resume this album"
                                                        : "Play this album");
        }
        m_albumUris.clear();
        m_albumUris.reserve(album.tracks.size());
        for (const Track& track : album.tracks) {
          m_albumUris.push_back(track.uri);
        }
        m_title->setText(album.title);
        m_artist->setText(album.year > 0 ? std::format("{} · {}", album.artist, album.year) : album.artist);
        if (!artPath.empty() && renderer != nullptr) {
          if (m_image->sourcePath() != artPath) {
            m_image->setSourceFile(*renderer, artPath, ImageSourceOptions{.targetSize = 320});
          }
          m_image->setVisible(true);
          m_placeholder->setVisible(false);
        } else {
          if (renderer != nullptr && !m_image->sourcePath().empty()) {
            m_image->clear(*renderer);
          }
          m_image->setVisible(false);
          m_placeholder->setVisible(true);
        }
        m_selectedState = selected;
        m_hoveredState = hovered;
        m_focusedState = focused;
        applyStateColors();
        updateEqualizer();
        layoutPlaceholder(renderer);
      }

      void applyStateColors() {
        const ItemStateColors colors = itemStateColors(
            m_selectedState, m_hoveredState, ItemStateColors{.fill = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnSurface)});
        m_layout->setFill(colors.fill);
        m_title->setColor(colors.label);
        m_artHost->setBorder(itemStateBorder(m_selectedState, m_focusedState, m_hoveredState),
                             m_focusedState ? Style::focusRingWidth : (m_selectedState || m_hoveredState) ? 2.0F : 1.0F);
      }

      void setAnimationManager(AnimationManager* mgr) override {
        Node::setAnimationManager(mgr);
        if (mgr == nullptr) {
          m_eqAnimId = 0;
          return;
        }
        if (m_isPauseState) {
          startEqualizerLoop();
        }
      }

      void layoutEqualizer() {
        if (m_artScrim != nullptr) {
          m_artScrim->setFrameSize(m_artWidth, m_artHeight);
          m_artScrim->setPosition(0.0F, 0.0F);
        }
        if (m_eqHost != nullptr) {
          m_eqHost->setPosition(std::max(0.0F, (m_artWidth - kEqHostW) * 0.5F),
                                std::max(0.0F, m_artHeight - kEqHostH - 12.0F));
        }
      }

      // Current album: animated bars while playing (button hidden),
      // frozen bars while paused (hover button returns).
      void updateEqualizer() {
        const bool animated = m_isPauseState;
        const bool frozen = m_isCurrentAlbum && !m_isPauseState;
        if (m_eqHost != nullptr) {
          m_eqHost->setVisible(animated || frozen);
        }
        if (m_artScrim != nullptr) {
          m_artScrim->setVisible(animated || frozen);
        }
        if (m_placeholder != nullptr && m_image != nullptr) {
          m_placeholder->setVisible(!(animated || frozen) && !m_image->visible());
        }
        if (animated) {
          startEqualizerLoop();
        } else {
          stopEqualizerLoop();
          if (frozen) {
            setEqualizerBars(0.15F);
          }
        }
      }

      void startEqualizerLoop() {
        if (m_eqAnimId != 0 || animationManager() == nullptr) {
          return;
        }
        if (!MotionService::instance().enabled()) {
          setEqualizerBars(0.15F);
          return;
        }
        m_eqAnimId = animationManager()->animate(
            0.0F, 1.0F, kEqCycleMs, Easing::Linear,
            [this](float phase) { setEqualizerBars(phase); },
            [this] {
              m_eqAnimId = 0;
              if (m_isPauseState) {
                startEqualizerLoop();
              }
            },
            this);
      }

      void stopEqualizerLoop() {
        if (m_eqAnimId != 0 && animationManager() != nullptr) {
          animationManager()->cancel(m_eqAnimId);
        }
        m_eqAnimId = 0;
      }

      void setEqualizerBars(float phase) {
        static constexpr std::array<float, 4> kFreq{2.0F, 3.0F, 4.0F, 3.0F};
        static constexpr std::array<float, 4> kPhase{0.0F, 1.3F, 2.1F, 4.0F};
        constexpr float kTwoPi = 6.283185307179586F;
        for (std::size_t i = 0; i < m_eqBars.size(); ++i) {
          Box* bar = m_eqBars[i];
          if (bar == nullptr) {
            continue;
          }
          const float wave = 0.5F + 0.5F * std::sin(phase * kTwoPi * kFreq[i] + kPhase[i]);
          const float shaped = std::pow(wave, 1.5F);
          const float h = 4.0F + (kEqHostH - 8.0F) * shaped;
          bar->setFrameSize(kEqBarWidth, h);
          bar->setPosition(kEqBarX[i], kEqHostH - h);
          bar->markPaintDirty();
        }
      }

      // Right-click selection highlight (immediate, without a rebind).
      void setMenuSelected(bool selected) {
        if (m_selectedState == selected) {
          return;
        }
        m_selectedState = selected;
        applyStateColors();
      }

    private:
      void doLayout(Renderer& renderer) override {
        InputArea::doLayout(renderer);
        if (m_image != nullptr) {
          m_image->setPosition(0.0F, 0.0F);
          m_image->setFrameSize(m_artWidth, m_artHeight);
        }
        layoutPlayButton();
        layoutEqualizer();
        layoutPlaceholder(&renderer);
      }

      void layoutPlaceholder(Renderer* renderer) {
        if (m_placeholder == nullptr || renderer == nullptr || m_artWidth <= 0.0F || m_artHeight <= 0.0F) {
          return;
        }
        m_placeholder->measure(*renderer);
        const float w = m_placeholder->width();
        const float h = m_placeholder->height();
        m_placeholder->setPosition(std::round((m_artWidth - w) * 0.5F), std::round((m_artHeight - h) * 0.5F));
      }

      Flex* m_layout = nullptr;
      Box* m_artHost = nullptr;
      Image* m_image = nullptr;
      Glyph* m_placeholder = nullptr;
      Button* m_playButton = nullptr;
      Label* m_title = nullptr;
      Label* m_artist = nullptr;
      float m_artWidth = 0.0F;
      float m_artHeight = 0.0F;
      std::vector<std::string> m_albumUris;
      Renderer* m_renderer = nullptr;
      bool m_isCurrentAlbum = false;
      bool m_isPauseState = false;
      bool m_selectedState = false;
      bool m_hoveredState = false;
      bool m_focusedState = false;
      bool m_overlayHovered = false;
      static constexpr float kEqHostW = 40.0F;
      static constexpr float kEqHostH = 24.0F;
      static constexpr float kEqBarWidth = 6.0F;
      static constexpr std::array<float, 4> kEqBarX{0.0F, 11.0F, 22.0F, 33.0F};
      static constexpr float kEqCycleMs = 1400.0F;
      Box* m_artScrim = nullptr;
      Box* m_eqHost = nullptr;
      std::array<Box*, 4> m_eqBars{};
      std::uint32_t m_eqAnimId = 0;
      std::function<void(const std::vector<std::string>&, bool, bool)> m_onPlayAlbum;
    };

    // One pooled entity card for the Artists/Playlists/Tracks/Folders
    // grids: same geometry as AlbumTile (so the shared overlay
    // hit-test rect applies), but bound generically — artwork or a
    // placeholder glyph, title, subtitle, and a hover Play button
    // whose action the adapter supplies per bind.
    class EntityTile final : public InputArea {
    public:
      EntityTile() {
        setAcceptedButtons(buttonMask(BTN_LEFT));
        setCursorShape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
        auto layout = ui::column({
            .out = &m_layout,
            .align = FlexAlign::Stretch,
            .gap = 6.0F,
            .padding = 8.0F,
        });
        addChild(std::move(layout));

        auto host = ui::box({
            .out = &m_artHost,
            .styleRadius = Style::radiusLg,
            .configure = [](Box& box) {
              box.setClipChildren(true);
              box.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
            },
        });
        m_layout->addChild(std::move(host));
        m_artHost->addChild(ui::image({
            .out = &m_image,
            .fit = ImageFit::Cover,
            .styleRadius = Style::radiusLg,
            .visible = false,
            .participatesInLayout = false,
        }));
        m_artHost->addChild(ui::glyph({
            .out = &m_placeholder,
            .glyph = "music",
            .glyphSize = 40.0F,
            .color = colorSpecFromRole(ColorRole::Primary),
            .participatesInLayout = false,
        }));
        // State-only equalizer for the currently playing entity:
        // scrim + animated bars centered on the artwork (same
        // contract as AlbumTile; see updateEqualizer).
        auto artScrim = ui::box({
            .fill = scaleAlpha(colorSpecFromRole(ColorRole::Scrim), 0.45F),
            .styleRadius = Style::radiusLg,
            .visible = false,
            .participatesInLayout = false,
        });
        m_artScrim = static_cast<Box*>(m_artHost->addChild(std::move(artScrim)));
        auto eqHost = ui::box({
            .fill = clearColorSpec(),
            .width = kEqHostW,
            .height = kEqHostH,
            .visible = false,
            .participatesInLayout = false,
        });
        m_eqHost = static_cast<Box*>(m_artHost->addChild(std::move(eqHost)));
        for (std::size_t i = 0; i < m_eqBars.size(); ++i) {
          auto bar = ui::box({
              .fill = colorSpecFromRole(ColorRole::Primary),
              .styleRadius = 2.0F,
              .participatesInLayout = false,
          });
          Box* barRaw = static_cast<Box*>(m_eqHost->addChild(std::move(bar)));
          m_eqBars[i] = barRaw;
          barRaw->setFrameSize(kEqBarWidth, 8.0F);
          barRaw->setPosition(kEqBarX[i], kEqHostH - 8.0F);
        }
        // Hover-only Play affordance at the artwork's bottom-right
        // (presses are routed by coordinates via the adapter).
        m_playButton = static_cast<Button*>(m_artHost->addChild(ui::button({
            .glyph = "player-play-filled",
            .glyphSize = 16.0F,
            .variant = ButtonVariant::Primary,
            .tooltip = "Play",
            .minWidth = 32.0F,
            .minHeight = 32.0F,
            .padding = 4.0F,
            .styleRadius = Style::radiusLg,
            .width = 32.0F,
            .height = 32.0F,
            .visible = false,
            .participatesInLayout = false,
            .onClick = [this] {
              if (m_onPlay) {
                m_onPlay();
              }
            },
            .configure = [](Button& button) {
              button.setTabStop(false);
              button.setCursorShape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER);
            },
        })));
        m_layout->addChild(ui::label({
            .out = &m_title,
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 1,
        }));
        m_layout->addChild(ui::label({
            .out = &m_subtitle,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = 1,
        }));
      }

      void setCellSize(float width, float height) {
        setSize(width, height);
        m_artWidth = std::max(0.0F, width - 16.0F);
        m_artHeight = std::max(0.0F, height - kTileOverhead);
        if (m_layout != nullptr) {
          m_layout->setFrameSize(width, height);
        }
        if (m_artHost != nullptr) {
          m_artHost->setFrameSize(m_artWidth, m_artHeight);
        }
        if (m_image != nullptr) {
          m_image->setPosition(0.0F, 0.0F);
          m_image->setFrameSize(m_artWidth, m_artHeight);
        }
        if (m_placeholder != nullptr) {
          m_placeholder->setGlyphSize(std::min(m_artWidth, m_artHeight) * 0.34F);
        }
        layoutPlayButton();
        layoutEqualizer();
        if (m_title != nullptr) {
          m_title->setMaxWidth(m_artWidth);
        }
        if (m_subtitle != nullptr) {
          m_subtitle->setMaxWidth(m_artWidth);
        }
      }

      void setOnPlay(std::function<void()> onPlay) { m_onPlay = std::move(onPlay); }

      // See AlbumTile: overlay hover grows the button; never call
      // layout() re-entrantly from here.
      void setPlayButtonOverlayHovered(bool hovered) {
        if (m_playButton == nullptr || hovered == m_overlayHovered) {
          return;
        }
        m_overlayHovered = hovered;
        const float size = hovered ? 38.0F : 32.0F;
        m_playButton->setSize(size, size);
        layoutPlayButton();
      }

      void bind(const std::string& title, const std::string& subtitle, const std::string& artPath,
                const char* placeholderGlyph, Renderer* renderer, bool selected, bool hovered,
                const std::string& highlightQuery, const char* playTooltip, bool focused,
                const std::string& placeholderIconPath = {}, bool isCurrentEntity = false,
                bool isCurrentPlaying = false) {
        m_renderer = renderer;
        m_isCurrentEntity = isCurrentEntity;
        m_isCurrentPlaying = isCurrentPlaying;
        if (m_playButton != nullptr) {
          m_playButton->setVisible(hovered && !(isCurrentEntity && isCurrentPlaying));
          m_playButton->setTooltip(playTooltip);
        }
        if (!highlightQuery.empty()) {
          m_title->setUseMarkup(true);
          m_title->setText(highlightedMarkup(title, highlightQuery));
        } else {
          if (m_title->useMarkup()) {
            m_title->setUseMarkup(false);
          }
          m_title->setText(title);
        }
        m_subtitle->setText(subtitle);
        if (m_placeholder != nullptr && placeholderGlyph != nullptr) {
          m_placeholder->setGlyph(placeholderGlyph);
        }
        // Theme icon (e.g. folder) stands in for artwork when there is none.
        const std::string& effectivePath = !artPath.empty() ? artPath : placeholderIconPath;
        if (!effectivePath.empty() && renderer != nullptr) {
          if (m_image->sourcePath() != effectivePath) {
            m_image->setSourceFile(*renderer, effectivePath,
                                   ImageSourceOptions{.targetSize = artPath.empty() ? 256 : 320});
          }
          m_image->setVisible(true);
          m_placeholder->setVisible(false);
        } else {
          if (renderer != nullptr && !m_image->sourcePath().empty()) {
            m_image->clear(*renderer);
          }
          m_image->setVisible(false);
          m_placeholder->setVisible(true);
        }
        m_selectedState = selected;
        m_hoveredState = hovered;
        m_focusedState = focused;
        applyStateColors();
        updateEqualizer();
        layoutPlaceholder(renderer);
      }

      void applyStateColors() {
        const ItemStateColors colors = itemStateColors(
            m_selectedState, m_hoveredState, ItemStateColors{.fill = clearColorSpec(), .label = colorSpecFromRole(ColorRole::OnSurface)});
        m_layout->setFill(colors.fill);
        m_title->setColor(colors.label);
        m_artHost->setBorder(itemStateBorder(m_selectedState, m_focusedState, m_hoveredState),
                             m_focusedState ? Style::focusRingWidth : (m_selectedState || m_hoveredState) ? 2.0F : 1.0F);
      }

      void setAnimationManager(AnimationManager* mgr) override {
        Node::setAnimationManager(mgr);
        if (mgr == nullptr) {
          m_eqAnimId = 0;
          return;
        }
        if (m_isCurrentEntity && m_isCurrentPlaying) {
          startEqualizerLoop();
        }
      }

      void layoutEqualizer() {
        if (m_artScrim != nullptr) {
          m_artScrim->setFrameSize(m_artWidth, m_artHeight);
          m_artScrim->setPosition(0.0F, 0.0F);
        }
        if (m_eqHost != nullptr) {
          m_eqHost->setPosition(std::max(0.0F, (m_artWidth - kEqHostW) * 0.5F),
                                std::max(0.0F, m_artHeight - kEqHostH - 12.0F));
        }
      }

      // Current entity: animated bars while playing (button hidden),
      // frozen bars while paused (hover button returns).
      void updateEqualizer() {
        const bool animated = m_isCurrentEntity && m_isCurrentPlaying;
        const bool frozen = m_isCurrentEntity && !m_isCurrentPlaying;
        if (m_eqHost != nullptr) {
          m_eqHost->setVisible(animated || frozen);
        }
        if (m_artScrim != nullptr) {
          m_artScrim->setVisible(animated || frozen);
        }
        if (m_placeholder != nullptr && m_image != nullptr) {
          m_placeholder->setVisible(!(animated || frozen) && !m_image->visible());
        }
        if (animated) {
          startEqualizerLoop();
        } else {
          stopEqualizerLoop();
          if (frozen) {
            setEqualizerBars(0.15F);
          }
        }
      }

      void startEqualizerLoop() {
        if (m_eqAnimId != 0 || animationManager() == nullptr) {
          return;
        }
        if (!MotionService::instance().enabled()) {
          setEqualizerBars(0.15F);
          return;
        }
        m_eqAnimId = animationManager()->animate(
            0.0F, 1.0F, kEqCycleMs, Easing::Linear,
            [this](float phase) { setEqualizerBars(phase); },
            [this] {
              m_eqAnimId = 0;
              if (m_isCurrentEntity && m_isCurrentPlaying) {
                startEqualizerLoop();
              }
            },
            this);
      }

      void stopEqualizerLoop() {
        if (m_eqAnimId != 0 && animationManager() != nullptr) {
          animationManager()->cancel(m_eqAnimId);
        }
        m_eqAnimId = 0;
      }

      void setEqualizerBars(float phase) {
        static constexpr std::array<float, 4> kFreq{2.0F, 3.0F, 4.0F, 3.0F};
        static constexpr std::array<float, 4> kPhase{0.0F, 1.3F, 2.1F, 4.0F};
        constexpr float kTwoPi = 6.283185307179586F;
        for (std::size_t i = 0; i < m_eqBars.size(); ++i) {
          Box* bar = m_eqBars[i];
          if (bar == nullptr) {
            continue;
          }
          const float wave = 0.5F + 0.5F * std::sin(phase * kTwoPi * kFreq[i] + kPhase[i]);
          const float shaped = std::pow(wave, 1.5F);
          const float h = 4.0F + (kEqHostH - 8.0F) * shaped;
          bar->setFrameSize(kEqBarWidth, h);
          bar->setPosition(kEqBarX[i], kEqHostH - h);
          bar->markPaintDirty();
        }
      }

      // Right-click selection highlight (immediate, without a rebind).
      void setMenuSelected(bool selected) {
        if (m_selectedState == selected) {
          return;
        }
        m_selectedState = selected;
        applyStateColors();
      }

    private:
      void doLayout(Renderer& renderer) override {
        InputArea::doLayout(renderer);
        if (m_image != nullptr) {
          m_image->setPosition(0.0F, 0.0F);
          m_image->setFrameSize(m_artWidth, m_artHeight);
        }
        layoutPlayButton();
        layoutEqualizer();
        layoutPlaceholder(&renderer);
      }

      void layoutPlayButton() {
        if (m_playButton != nullptr) {
          const float size = m_playButton->width();
          m_playButton->setPosition(std::max(0.0F, m_artWidth - 8.0F - size),
                                    std::max(0.0F, m_artHeight - 8.0F - size));
        }
      }

      void layoutPlaceholder(Renderer* renderer) {
        if (m_placeholder == nullptr || renderer == nullptr || m_artWidth <= 0.0F || m_artHeight <= 0.0F) {
          return;
        }
        m_placeholder->measure(*renderer);
        const float w = m_placeholder->width();
        const float h = m_placeholder->height();
        m_placeholder->setPosition(std::round((m_artWidth - w) * 0.5F), std::round((m_artHeight - h) * 0.5F));
      }

      Flex* m_layout = nullptr;
      Box* m_artHost = nullptr;
      Image* m_image = nullptr;
      Glyph* m_placeholder = nullptr;
      Button* m_playButton = nullptr;
      Label* m_title = nullptr;
      Label* m_subtitle = nullptr;
      float m_artWidth = 0.0F;
      float m_artHeight = 0.0F;
      Renderer* m_renderer = nullptr;
      bool m_selectedState = false;
      bool m_hoveredState = false;
      bool m_focusedState = false;
      bool m_overlayHovered = false;
      bool m_isCurrentEntity = false;
      bool m_isCurrentPlaying = false;
      static constexpr float kEqHostW = 40.0F;
      static constexpr float kEqHostH = 24.0F;
      static constexpr float kEqBarWidth = 6.0F;
      static constexpr std::array<float, 4> kEqBarX{0.0F, 11.0F, 22.0F, 33.0F};
      static constexpr float kEqCycleMs = 1400.0F;
      Box* m_artScrim = nullptr;
      Box* m_eqHost = nullptr;
      std::array<Box*, 4> m_eqBars{};
      std::uint32_t m_eqAnimId = 0;
      std::function<void()> m_onPlay;
    };

    // One pooled list row with the buttons a page needs. The adapter rebinds
    // the text and callbacks; the buttons read the bound track.
    class TrackRow final : public Flex {
    public:
      TrackRow() {
        setDirection(FlexDirection::Horizontal);
        setAlign(FlexAlign::Center);
        setGap(12.0F);
        setPadding(6.0F, 12.0F);
        setRadius(Style::radiusMd);

        // Queue drag-reorder grip (canonical Noctalia pattern): only
        // queue rows show it (setShowDragHandle). Callbacks forward
        // scene coordinates; the adapter owns the drag state machine.
        m_dragHandle = static_cast<Button*>(addChild(ui::button({
            .glyph = "menu-2",
            .glyphSize = 15.0F,
            .variant = ButtonVariant::Ghost,
            .tooltip = "Drag to reorder in the queue",
            .minWidth = 28.0F,
            .minHeight = 32.0F,
            .padding = 4.0F,
            .styleRadius = Style::radiusSm,
            .visible = false,
            .participatesInLayout = false,
            .onPress = [this](float localX, float localY, bool pressed) {
              float sceneX = 0.0F;
              float sceneY = 0.0F;
              Node::absolutePosition(m_dragHandle, sceneX, sceneY);
              if (m_onDragPress) {
                m_onDragPress(sceneX + localX, sceneY + localY, pressed);
              }
            },
            .onPointerMotion = [this](float localX, float localY) {
              float sceneX = 0.0F;
              float sceneY = 0.0F;
              Node::absolutePosition(m_dragHandle, sceneX, sceneY);
              if (m_onDragMotion) {
                m_onDragMotion(sceneX + localX, sceneY + localY);
              }
            },
            .configure = [](Button& button) {
              button.setTabStop(false);
              button.setCursorShape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE);
            },
        })));

        auto artHost = ui::box({
            .styleRadius = Style::radiusSm,
            .width = 36.0F,
            .height = 36.0F,
            .configure = [](Box& box) {
              box.setClipChildren(true);
              box.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
            },
        });
        m_artHost = static_cast<Box*>(addChild(std::move(artHost)));
        auto artImage = ui::image({
            .out = &m_artImage,
            .fit = ImageFit::Cover,
            .styleRadius = Style::radiusSm,
            .visible = false,
            .participatesInLayout = false,
        });
        Image* artImageRaw = static_cast<Image*>(m_artHost->addChild(std::move(artImage)));
        artImageRaw->setFrameSize(36.0F, 36.0F);
        auto artGlyph = ui::glyph({
            .out = &m_artGlyph,
            .glyph = "music",
            .glyphSize = 18.0F,
            .color = colorSpecFromRole(ColorRole::Primary),
            .participatesInLayout = false,
        });
        Glyph* artGlyphRaw = static_cast<Glyph*>(m_artHost->addChild(std::move(artGlyph)));
        artGlyphRaw->setPosition(9.0F, 9.0F);
        // Artwork overlays (visual only, never buttons): a scrim
        // under the hover/focus Play affordance and under the
        // equalizer of the currently playing track (see
        // updateArtworkOverlay for the state rules).
        auto artScrim = ui::box({
            .fill = scaleAlpha(colorSpecFromRole(ColorRole::Scrim), 0.45F),
            .styleRadius = Style::radiusSm,
            .visible = false,
            .participatesInLayout = false,
        });
        m_artScrim = static_cast<Box*>(m_artHost->addChild(std::move(artScrim)));
        m_artScrim->setFrameSize(36.0F, 36.0F);
        auto playGlyph = ui::glyph({
            .out = &m_playGlyph,
            .glyph = "player-play-filled",
            .glyphSize = 16.0F,
            .color = colorSpecFromRole(ColorRole::OnPrimary),
            .visible = false,
            .participatesInLayout = false,
        });
        Glyph* playGlyphRaw = static_cast<Glyph*>(m_artHost->addChild(std::move(playGlyph)));
        playGlyphRaw->setPosition(10.0F, 10.0F);
        auto eqHost = ui::box({
            .fill = clearColorSpec(),
            .width = kEqHostW,
            .height = kEqHostH,
            .visible = false,
            .participatesInLayout = false,
        });
        m_eqHost = static_cast<Box*>(m_artHost->addChild(std::move(eqHost)));
        m_eqHost->setPosition((36.0F - kEqHostW) * 0.5F, (36.0F - kEqHostH) * 0.5F);
        for (std::size_t i = 0; i < m_eqBars.size(); ++i) {
          auto bar = ui::box({
              .fill = colorSpecFromRole(ColorRole::Primary),
              .styleRadius = 1.0F,
              .participatesInLayout = false,
          });
          Box* barRaw = static_cast<Box*>(m_eqHost->addChild(std::move(bar)));
          m_eqBars[i] = barRaw;
          barRaw->setFrameSize(kEqBarWidth, 6.0F);
          barRaw->setPosition(kEqBarX[i], kEqHostH - 6.0F);
        }

        auto leadGlyph = ui::glyph({
            .out = &m_leadGlyph,
            .glyph = "folder",
            .glyphSize = 20.0F,
            .color = colorSpecFromRole(ColorRole::Primary),
            .visible = false,
            .participatesInLayout = false,
        });
        addChild(std::move(leadGlyph));
        // System-theme lead icon (folder rows), mutually exclusive with
        // the glyph above; falls back to the glyph when no theme icon.
        addChild(ui::image({
            .out = &m_leadImage,
            .fit = ImageFit::Contain,
            .visible = false,
            .participatesInLayout = false,
            .configure = [](Image& image) { image.setSize(20.0F, 20.0F); },
        }));

        m_index = static_cast<Label*>(addChild(ui::label({
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .minWidth = 32.0F,
            .maxLines = 1,
        })));

        auto textColumn = ui::column({
            .align = FlexAlign::Start,
            .gap = 2.0F,
            .flexGrow = 1.0F,
        });
        m_textColumn = static_cast<Flex*>(addChild(std::move(textColumn)));
        m_title = static_cast<Label*>(m_textColumn->addChild(ui::label({
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 1,
        })));
        m_subtitle = static_cast<Label*>(m_textColumn->addChild(ui::label({
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = 1,
        })));

        // Details-columns row (Tracks page): positional cells whose
        // content/widths follow the current column order at bind time.
        // Hidden unless setColumnsMode(true) is called by the adapter.
        auto columnsFlex = ui::row({
            .out = &m_columnsFlex,
            .align = FlexAlign::Center,
            .gap = 12.0F,
            .flexGrow = 1.0F,
            .configure = [](Flex& flex) {
              flex.setVisible(false);
              flex.setParticipatesInLayout(false);
            },
        });
        addChild(std::move(columnsFlex));
        for (Label*& cell : m_columnLabels) {
          cell = static_cast<Label*>(m_columnsFlex->addChild(ui::label({
              .fontSize = Style::fontSizeBody,
              .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
              .maxLines = 1,
          })));
        }

        m_duration = static_cast<Label*>(addChild(ui::label({
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .minWidth = 44.0F,
            .maxLines = 1,
            .textAlign = TextAlign::End,
        })));

        const auto smallButton = [](const char* glyph, const char* tooltip, std::function<void()> onClick) {
          return ui::button({
              .glyph = glyph,
              .variant = ButtonVariant::Ghost,
              .tooltip = tooltip,
              .minWidth = 32.0F,
              .minHeight = 32.0F,
              .padding = 4.0F,
              .onClick = std::move(onClick),
              .configure = [](Button& button) { button.setTabStop(false); },
          });
        };
        m_playButton = static_cast<Button*>(addChild(smallButton("player-play-filled", "Play — replace the queue with this context and start playing", [this] {
          if (!m_albumHeaderUris.empty() && m_onPlayAlbum) {
            m_onPlayAlbum(m_albumHeaderUris);
            return;
          }
          if (m_isFolder) {
            if (m_onPlayFolder) {
              m_onPlayFolder(m_folderPath);
            }
            return;
          }
          if (m_isQueueRow) {
            if (m_onPlayQueuePos) {
              m_onPlayQueuePos(m_position);
            }
          } else if (!m_artistName.empty() && m_onPlayArtist) {
            m_onPlayArtist(m_artistName);
          } else if (!m_playlistName.empty() && m_onPlayPlaylist) {
            m_onPlayPlaylist(m_playlistName);
          } else if (m_onPlay) {
            m_onPlay(m_track, m_position);
          }
        })));
        // Three-dot entity menu (secondary actions); shown per bind by
        // the adapter/manual rows via setShowMenu.
        m_menuButton = static_cast<Button*>(addChild(smallButton("dots-vertical", "More actions", [this] {
          if (m_onShowMenu) {
            m_onShowMenu(this, width(), height());
          }
        })));
        // Album-header expand/collapse toggle (grouped artist page only;
        // hidden for ordinary track rows).
        m_extraButton = static_cast<Button*>(addChild(smallButton("chevron-up", "Collapse album", [this] {
          if (m_onToggleAlbum && !m_headerAlbumKey.empty()) {
            m_onToggleAlbum(m_headerAlbumKey);
          }
        })));
        m_deleteButton = static_cast<Button*>(addChild(smallButton("trash", "Remove this track from the queue", [this] {
          if (m_onDelete) {
            m_onDelete(m_position);
          }
        })));
      }

      void bindText(const std::string& indexText, const std::string& title, const std::string& subtitle,
                    const std::string& duration, const std::string& highlightQuery = {}) {
        m_title->setFontWeight(FontWeight::Normal);
        m_index->setText(indexText);
        if (!highlightQuery.empty()) {
          m_title->setUseMarkup(true);
          m_title->setText(highlightedMarkup(title, highlightQuery));
        } else {
          if (m_title->useMarkup()) {
            m_title->setUseMarkup(false);
          }
          m_title->setText(title);
        }
        m_subtitle->setText(subtitle);
        m_subtitle->setVisible(!subtitle.empty());
        m_duration->setText(duration);
      }

      // Details-columns mode (Tracks page): swaps the title/subtitle
      // text column for the column cells.
      void setColumnsMode(bool on) {
        m_columnsFlex->setVisible(on);
        m_columnsFlex->setParticipatesInLayout(on);
        m_textColumn->setVisible(!on);
        m_textColumn->setParticipatesInLayout(!on);
        m_duration->setVisible(!on);
        m_duration->setParticipatesInLayout(!on);
        m_index->setVisible(!on);
        m_index->setParticipatesInLayout(!on);
      }

      void bindColumns(const Track& track, const std::vector<TrackColumnDef>& defs, const std::string& highlightQuery) {
        for (std::size_t i = 0; i < m_columnLabels.size(); ++i) {
          Label* label = m_columnLabels[i];
          if (label == nullptr) {
            continue;
          }
          if (i >= defs.size()) {
            label->setText("");
            label->setFlexGrow(0.0F);
            label->setMinWidth(0.0F);
            label->setMaxWidth(0.0F);
            continue;
          }
          const TrackColumnDef& def = defs[i];
          std::string text;
          if (def.id == "artist") {
            text = track.displayArtist();
          } else if (def.id == "album") {
            text = track.album;
          } else if (def.id == "year") {
            const int year = parseYear(track.date);
            text = year > 0 ? std::to_string(year) : "";
          } else if (def.id == "genre") {
            text = track.genre;
          } else if (def.id == "duration") {
            text = formatTime(track.durationSeconds);
          } else {
            text = track.displayTitle();
          }
          const bool isTitle = def.id == "title";
          if (isTitle && !highlightQuery.empty()) {
            label->setUseMarkup(true);
            label->setText(highlightedMarkup(text, highlightQuery));
          } else {
            if (label->useMarkup()) {
              label->setUseMarkup(false);
            }
            label->setText(text);
          }
          label->setFontWeight(isTitle ? FontWeight::Medium : FontWeight::Normal);
          label->setColor(colorSpecFromRole(isTitle ? ColorRole::OnSurface : ColorRole::OnSurfaceVariant));
          label->setTextAlign(def.id == "duration" ? TextAlign::End : TextAlign::Start);
          if (def.width > 0.0F) {
            label->setFlexGrow(0.0F);
            label->setMinWidth(def.width);
            label->setMaxWidth(def.width);
          } else {
            label->setFlexGrow(1.0F);
            label->setMinWidth(80.0F);
            label->setMaxWidth(std::numeric_limits<float>::max());
          }
        }
      }

      void bindTrack(const Track& track, int position) {
        m_track = track;
        m_position = position;
        m_artistName.clear();
        m_playlistName.clear();
        m_albumHeaderUris.clear();
        m_headerAlbumKey.clear();
        m_isFolder = false;
        m_folderPath.clear();
        m_isQueueRow = false;
        m_onDragPress = nullptr;
        m_onDragMotion = nullptr;
      }

      void bindFolder(const std::string& path) {
        m_isFolder = true;
        m_folderPath = path;
      }

      void bindArtwork(Renderer& renderer, const std::string& path) {
        if (!path.empty()) {
          if (m_artImage->sourcePath() != path) {
            m_artImage->setSourceFile(renderer, path, ImageSourceOptions{.targetSize = 96});
          }
          m_artImage->setVisible(true);
          m_artGlyph->setVisible(false);
        } else {
          if (!m_artImage->sourcePath().empty()) {
            m_artImage->clear(renderer);
          }
          m_artImage->setVisible(false);
          m_artGlyph->setVisible(true);
          m_artGlyph->measure(renderer);
          m_artGlyph->setPosition(std::round((36.0F - m_artGlyph->width()) * 0.5F),
                                  std::round((36.0F - m_artGlyph->height()) * 0.5F));
        }
      }

      void showArtwork(bool show) {
        if (m_artHost != nullptr) {
          m_artHost->setVisible(show);
          m_artHost->setParticipatesInLayout(show);
        }
      }

      void showLeadGlyph(const char* glyphName) {
        const bool show = glyphName != nullptr;
        if (show) {
          m_leadGlyph->setGlyph(glyphName);
        }
        m_leadGlyph->setVisible(show);
        m_leadGlyph->setParticipatesInLayout(show);
        m_leadImage->setVisible(false);
        m_leadImage->setParticipatesInLayout(false);
      }

      void showLeadIcon(Renderer& renderer, const std::string& path, const char* fallbackGlyph) {
        if (path.empty()) {
          showLeadGlyph(fallbackGlyph);
          return;
        }
        m_leadGlyph->setVisible(false);
        m_leadGlyph->setParticipatesInLayout(false);
        if (m_leadImage->sourcePath() != path) {
          m_leadImage->setSourceFile(renderer, path, ImageSourceOptions{.targetSize = 48});
        }
        m_leadImage->setVisible(true);
        m_leadImage->setParticipatesInLayout(true);
      }

      void setShowPlay(bool show) { setButtonVisible(m_playButton, show); }
      void setShowExtra(bool show) { setButtonVisible(m_extraButton, show); }
      void setShowMenu(bool show) { setButtonVisible(m_menuButton, show); }
      void setExtraCollapsed(bool collapsed) {
        if (m_extraButton != nullptr) {
          m_extraButton->setGlyph(collapsed ? "chevron-down" : "chevron-up");
          m_extraButton->setTooltip(collapsed ? "Expand album" : "Collapse album");
        }
      }
      void setQueueRow(bool queue) { m_isQueueRow = queue; }
      void setShowQueueButtons(bool show, int, int) { setButtonVisible(m_deleteButton, show); }
      void setShowDragHandle(bool show) { setButtonVisible(m_dragHandle, show); }
      void setHovered(bool hovered) { setStateColors(m_currentState, hovered, m_selectedState); }
      void setSelected(bool selected) { setStateColors(m_currentState, m_hoveredState, selected); }
      void setFocused(bool focused) {
        m_focusedState = focused;
        setStateColors(m_currentState, m_hoveredState, m_selectedState);
      }

      // Precedence: single-click selection > hover. The currently
      // playing track is deliberately NOT filled/highlighted and
      // keeps the row's own lead glyph; its artwork overlay (see
      // updateArtworkOverlay) carries the playback state instead.
      void setStateColors(bool current, bool hovered, bool selected = false) {
        m_currentState = current;
        m_hoveredState = hovered;
        m_selectedState = selected;
        if (selected) {
          setFill(colorSpecFromRole(ColorRole::PrimaryContainer));
          m_title->setColor(colorSpecFromRole(ColorRole::OnPrimaryContainer));
        } else if (hovered) {
          setFill(colorSpecFromRole(ColorRole::Hover));
          m_title->setColor(colorSpecFromRole(ColorRole::OnHover));
        } else {
          clearFill();
          m_title->setColor(colorSpecFromRole(ColorRole::OnSurface));
        }
        // Keyboard focus ring, drawn over every fill (Luciole model).
        if (m_focusedState) {
          setBorder(colorSpecFromRole(ColorRole::Secondary), Style::focusRingWidth);
        } else {
          setBorder(clearColorSpec(), 0.0F);
        }
        updateArtworkOverlay();
      }

      void setCurrentPlaying(bool playing) {
        m_currentPlaying = playing;
        updateArtworkOverlay();
      }

      void setAnimationManager(AnimationManager* mgr) override {
        Node::setAnimationManager(mgr);
        if (mgr == nullptr) {
          m_eqAnimId = 0; // old manager no longer drives us (Spinner pattern)
          return;
        }
        if (m_currentState && m_currentPlaying) {
          startEqualizerLoop();
        }
      }

    private:
      // Artwork overlay rules: the animated equalizer wins while
      // the current track is playing (hover/focus irrelevant); the
      // paused current track shows the same bars frozen (unless
      // hovered/focused, where the Play glyph takes over); any
      // other hovered/focused row shows the Play glyph. Everything
      // sits on a scrim over the artwork. Equalizer bars use manual
      // geometry inside a fixed-size host that does not participate
      // in layout, so animation updates only repaint (no Flex
      // re-arrange per frame).
      void updateArtworkOverlay() {
        if (m_eqHost == nullptr) {
          return;
        }
        const bool showEq = m_currentState && m_currentPlaying;
        const bool showStaticEq =
            m_currentState && !m_currentPlaying && !m_hoveredState && !m_focusedState;
        const bool showPlay = !showEq && !showStaticEq && (m_hoveredState || m_focusedState);
        m_eqHost->setVisible(showEq || showStaticEq);
        if (m_artScrim != nullptr) {
          m_artScrim->setVisible(showEq || showStaticEq || showPlay);
        }
        if (m_playGlyph != nullptr) {
          m_playGlyph->setVisible(showPlay);
        }
        if (showEq) {
          startEqualizerLoop();
        } else {
          stopEqualizerLoop();
          if (showStaticEq) {
            setEqualizerBars(0.15F); // paused: frozen bars stay
          }
        }
      }

      void startEqualizerLoop() {
        if (m_eqAnimId != 0 || animationManager() == nullptr) {
          return;
        }
        if (!MotionService::instance().enabled()) {
          setEqualizerBars(0.15F);
          return;
        }
        m_eqAnimId = animationManager()->animate(
            0.0F, 1.0F, kEqCycleMs, Easing::Linear,
            [this](float phase) { setEqualizerBars(phase); },
            [this] {
              m_eqAnimId = 0;
              if (m_currentState && m_currentPlaying) {
                startEqualizerLoop();
              }
            },
            this);
      }

      void stopEqualizerLoop() {
        if (m_eqAnimId != 0 && animationManager() != nullptr) {
          animationManager()->cancel(m_eqAnimId);
        }
        m_eqAnimId = 0;
      }

      void setEqualizerBars(float phase) {
        static constexpr std::array<float, 4> kFreq{2.0F, 3.0F, 4.0F, 3.0F};
        static constexpr std::array<float, 4> kPhase{0.0F, 1.3F, 2.1F, 4.0F};
        constexpr float kTwoPi = 6.283185307179586F;
        for (std::size_t i = 0; i < m_eqBars.size(); ++i) {
          Box* bar = m_eqBars[i];
          if (bar == nullptr) {
            continue;
          }
          const float wave = 0.5F + 0.5F * std::sin(phase * kTwoPi * kFreq[i] + kPhase[i]);
          const float shaped = std::pow(wave, 1.5F);
          const float h = 3.0F + (kEqHostH - 5.0F) * shaped;
          bar->setFrameSize(kEqBarWidth, h);
          bar->setPosition(kEqBarX[i], kEqHostH - h);
          bar->markPaintDirty();
        }
      }

      static constexpr float kEqHostW = 20.0F;
      static constexpr float kEqHostH = 16.0F;
      static constexpr float kEqBarWidth = 3.0F;
      static constexpr std::array<float, 4> kEqBarX{0.0F, 5.0F, 10.0F, 15.0F};
      static constexpr float kEqCycleMs = 1400.0F;
      Box* m_artScrim = nullptr;
      Glyph* m_playGlyph = nullptr;
      Box* m_eqHost = nullptr;
      std::array<Box*, 4> m_eqBars{};
      bool m_currentPlaying = false;
      std::uint32_t m_eqAnimId = 0;

    public:

      void setTitleBold(bool bold) { m_title->setFontWeight(bold ? FontWeight::Bold : FontWeight::Normal); }

      std::function<void(const Track&, int)> m_onPlay;
      std::function<void(const std::string&)> m_onPlayArtist;
      std::function<void(const std::string&)> m_onPlayPlaylist;
      std::function<void(Node*, float, float)> m_onShowMenu;
      std::string m_playlistName;
      std::function<void(const std::vector<std::string>&)> m_onPlayAlbum;
      std::function<void(const std::string&)> m_onToggleAlbum;
      std::vector<std::string> m_albumHeaderUris;
      std::string m_headerAlbumKey;
      std::string m_artistName;
      std::function<void(int)> m_onPlayQueuePos;
      std::function<void(float, float, bool)> m_onDragPress;
      std::function<void(float, float)> m_onDragMotion;
      std::function<void(const std::string&)> m_onPlayFolder;
      std::function<void(int)> m_onDelete;
      std::function<void(int, int)> m_onMove;

    private:
      static void setButtonVisible(Button* button, bool visible) {
        if (button != nullptr) {
          button->setVisible(visible);
          button->setParticipatesInLayout(visible);
        }
      }

      Box* m_artHost = nullptr;
      Image* m_artImage = nullptr;
      Glyph* m_artGlyph = nullptr;
      Glyph* m_leadGlyph = nullptr;
      Image* m_leadImage = nullptr;
      Label* m_index = nullptr;
      Flex* m_textColumn = nullptr;
      Flex* m_columnsFlex = nullptr;
      std::array<Label*, 6> m_columnLabels{};
      Label* m_title = nullptr;
      Label* m_subtitle = nullptr;
      Label* m_duration = nullptr;
      Button* m_playButton = nullptr;
      Button* m_dragHandle = nullptr;
      Button* m_menuButton = nullptr;
      Button* m_extraButton = nullptr;
      Button* m_deleteButton = nullptr;
      Track m_track;
      int m_position = -1;
      bool m_isFolder = false;
      bool m_currentState = false;
      bool m_hoveredState = false;
      bool m_selectedState = false;
      bool m_focusedState = false;
      bool m_isQueueRow = false;
      std::string m_folderPath;
    };

  } // namespace

  // -- AlbumGridAdapter -------------------------------------------------------

  std::size_t AlbumGridAdapter::itemCount() const {
    return visibleAlbums != nullptr ? visibleAlbums->size() : 0;
  }

  std::unique_ptr<Node> AlbumGridAdapter::createTile() { return std::make_unique<AlbumTile>(); }

  void AlbumGridAdapter::bindTile(Node& tile, std::size_t index, bool selected, bool hovered) {
    if (visibleAlbums == nullptr || index >= visibleAlbums->size()) {
      return;
    }
    auto& albumTile = static_cast<AlbumTile&>(tile);
    albumTile.setCellSize(albumTile.width(), albumTile.height());
    const Album& album = *(*visibleAlbums)[index];
    std::string artPath;
    if (artPathFor) {
      artPath = artPathFor(album);
    }
    if (artPath.empty() && onNeedsArtwork) {
      onNeedsArtwork(album);
    }
    albumTile.setOnPlayAlbum(onPlayAlbum);
    bool isCurrentAlbum = false;
    if (!currentTrackUri.empty()) {
      for (const Track& track : album.tracks) {
        if (track.uri == currentTrackUri) {
          isCurrentAlbum = true;
          break;
        }
      }
    }
    boundTiles[index] = &tile;
    const bool tileSelected = selected || (contextSelectedIndex && *contextSelectedIndex == index);
    albumTile.bind(album, artPath, renderer, tileSelected, hovered, isCurrentAlbum, isCurrentAlbum && currentIsPlaying,
                   focusRingVisible && focusIndex && *focusIndex == index);
  }

  void AlbumGridAdapter::onActivate(std::size_t index) { activateIndex(index, true); }

  void AlbumGridAdapter::activateIndex(std::size_t index, bool gated) {
    if (visibleAlbums == nullptr || index >= visibleAlbums->size()) {
      return;
    }
    if (gated && activationGate && !activationGate("album:" + (*visibleAlbums)[index]->key)) {
      return;
    }
    if (onActivateAlbum) {
      onActivateAlbum(index);
    }
  }

  namespace {

    // Rect (cell-local) of the tile's hover Play button: 32px button inset
    // 8px from the artwork's bottom-right (artwork inset 8px in the cell,
    // kTileOverhead below it).
    bool inTilePlayButton(float x, float y, float cellW, float cellH) {
      return x >= cellW - 48.0F && x < cellW - 16.0F && y >= cellH - kTileOverhead - 32.0F &&
          y < cellH - kTileOverhead;
    }

  } // namespace

  bool AlbumGridAdapter::isCurrentAlbumPlayingAt(std::size_t index) const {
    if (!currentIsPlaying || currentTrackUri.empty() || visibleAlbums == nullptr ||
        index >= visibleAlbums->size()) {
      return false;
    }
    for (const Track& track : (*visibleAlbums)[index]->tracks) {
      if (track.uri == currentTrackUri) {
        return true;
      }
    }
    return false;
  }

  bool AlbumGridAdapter::overlayHitTest(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                                        float cellHeight) const {
    // While the album is playing, its tile shows the state-only
    // equalizer instead of the Play/Pause button: no overlay press.
    return index < (visibleAlbums != nullptr ? visibleAlbums->size() : 0) && !isCurrentAlbumPlayingAt(index) &&
        inTilePlayButton(cellLocalX, cellLocalY, cellWidth, cellHeight);
  }

  void AlbumGridAdapter::applyOverlayHover(Node& tile, bool hovered) {
    static_cast<AlbumTile&>(tile).setPlayButtonOverlayHovered(hovered);
  }

  bool AlbumGridAdapter::onPointerPress(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                                        float cellHeight) {
    if (visibleAlbums == nullptr || index >= visibleAlbums->size()) {
      return false;
    }
    if (!inTilePlayButton(cellLocalX, cellLocalY, cellWidth, cellHeight) || !onPlayAlbum ||
        isCurrentAlbumPlayingAt(index)) {
      // Body press: capture it; activation is decided on release.
      pressedIndex = index;
      return true;
    }
    const Album& album = *(*visibleAlbums)[index];
    std::vector<std::string> uris;
    uris.reserve(album.tracks.size());
    bool isCurrentAlbum = false;
    for (const Track& track : album.tracks) {
      uris.push_back(track.uri);
      if (!currentTrackUri.empty() && track.uri == currentTrackUri) {
        isCurrentAlbum = true;
      }
    }
    onPlayAlbum(uris, isCurrentAlbum, isCurrentAlbum && currentIsPlaying);
    return true;
  }

  VirtualGridAdapter::PointerReleaseResult AlbumGridAdapter::onPointerRelease(std::optional<std::size_t> index) {
    const auto pressed = pressedIndex;
    pressedIndex.reset();
    if (pressed && index && *index == *pressed) {
      return {.rebind = false, .activateIndex = index};
    }
    return {};
  }

  bool AlbumGridAdapter::onPointerDrag(std::optional<std::size_t>, float, float, float, float) {
    // Only reported past the drag threshold: this press is a drag, not a click.
    pressedIndex.reset();
    return false;
  }

  void AlbumGridAdapter::onPointerCancel() { pressedIndex.reset(); }

  void AlbumGridAdapter::onSecondaryActivate(std::size_t index, float anchorX, float anchorY) {
    if (visibleAlbums == nullptr || index >= visibleAlbums->size() || !onShowAlbumMenu) {
      return;
    }
    const auto it = boundTiles.find(index);
    if (it == boundTiles.end()) {
      return;
    }
    Node* tileNode = it->second;
    if (contextSelectedTile != nullptr && contextSelectedTile != tileNode) {
      static_cast<AlbumTile*>(contextSelectedTile)->setMenuSelected(false);
    }
    contextSelectedIndex = index;
    contextSelectedTile = tileNode;
    static_cast<AlbumTile*>(tileNode)->setMenuSelected(true);
    float tileX = 0.0F;
    float tileY = 0.0F;
    Node::absolutePosition(tileNode, tileX, tileY);
    onShowAlbumMenu((*visibleAlbums)[index], tileNode, anchorX - tileX, anchorY - tileY);
  }

  void AlbumGridAdapter::releaseTile(Node& tile, Renderer&) {
    for (auto it = boundTiles.begin(); it != boundTiles.end();) {
      if (it->second == &tile) {
        it = boundTiles.erase(it);
      } else {
        ++it;
      }
    }
    if (contextSelectedTile == &tile) {
      contextSelectedTile = nullptr;
    }
  }

  void AlbumGridAdapter::destroyTile(Node& tile) {
    for (auto it = boundTiles.begin(); it != boundTiles.end();) {
      if (it->second == &tile) {
        it = boundTiles.erase(it);
      } else {
        ++it;
      }
    }
    if (contextSelectedTile == &tile) {
      contextSelectedTile = nullptr;
    }
  }

  // -- EntityGridAdapter ------------------------------------------------------

  std::size_t EntityGridAdapter::itemCount() const {
    switch (mode) {
    case EntityGridMode::Artists:
      return artists != nullptr ? artists->size() : 0;
    case EntityGridMode::Playlists:
      return playlists != nullptr ? playlists->size() : 0;
    case EntityGridMode::Folders:
      return folder != nullptr ? folder->subfolders.size() + folder->tracks.size() : 0;
    }
    return 0;
  }

  std::unique_ptr<Node> EntityGridAdapter::createTile() { return std::make_unique<EntityTile>(); }

  void EntityGridAdapter::bindTile(Node& tileNode, std::size_t index, bool selected, bool hovered) {
    auto& tile = static_cast<EntityTile&>(tileNode);
    tile.setCellSize(tile.width(), tile.height());
    boundTiles[index] = &tileNode;
    const bool tileSelected = selected || (contextSelectedIndex && *contextSelectedIndex == index);
    const bool isCurrent = isCurrentEntityAt(index);

    const auto bindTrackArtwork = [&](const Track& track) {
      std::string artPath;
      if (artPathForTrack) {
        artPath = artPathForTrack(track);
      }
      if (artPath.empty() && onNeedsArtworkForTrack) {
        onNeedsArtworkForTrack(track);
      }
      return artPath;
    };

    switch (mode) {
    case EntityGridMode::Artists: {
      if (artists == nullptr || index >= artists->size()) {
        return;
      }
      const auto& artist = (*artists)[index];
      std::string artPath;
      if (artPathForArtist) {
        artPath = artPathForArtist(artist.name);
      }
      if (artPath.empty() && onNeedsArtistArtwork) {
        onNeedsArtistArtwork(artist.name);
      }
      tile.setOnPlay([this, name = artist.name] {
        if (onPlayArtist) {
          onPlayArtist(name);
        }
      });
      tile.bind(artist.name, std::format("{} albums · {} tracks", artist.albumCount, artist.trackCount), artPath,
                "microphone", renderer, tileSelected, hovered, highlightQuery, "Play this artist", focusRingVisible && focusIndex && *focusIndex == index,
                {}, isCurrent, isCurrent && currentIsPlaying);
      break;
    }
    case EntityGridMode::Playlists: {
      if (playlists == nullptr || index >= playlists->size()) {
        return;
      }
      const std::string& name = (*playlists)[index].name;
      tile.setOnPlay([this, name] {
        if (onPlayPlaylist) {
          onPlayPlaylist(name);
        }
      });
      tile.bind(name, "", "", "playlist", renderer, tileSelected, hovered, highlightQuery, "Play this playlist", focusRingVisible && focusIndex && *focusIndex == index,
                {}, isCurrent, isCurrent && currentIsPlaying);
      break;
    }
    case EntityGridMode::Folders: {
      if (folder == nullptr) {
        return;
      }
      if (index < folder->subfolders.size()) {
        const std::string& path = folder->subfolders[index];
        const std::size_t count =
            folderTrackCounts != nullptr && index < folderTrackCounts->size() ? (*folderTrackCounts)[index] : 0;
        tile.setOnPlay([this, path] {
          if (onPlayFolder) {
            onPlayFolder(path);
          }
        });
        tile.bind(folderDisplayName(path), count > 0 ? std::format("{} tracks", count) : "", "", "folder", renderer,
                  tileSelected, hovered, highlightQuery, "Play this folder", focusRingVisible && focusIndex && *focusIndex == index,
                  iconPathFor ? iconPathFor("folder", 256) : std::string{}, isCurrent, isCurrent && currentIsPlaying);
      } else {
        const std::size_t trackIndex = index - folder->subfolders.size();
        if (trackIndex >= folder->tracks.size()) {
          return;
        }
        const Track& track = folder->tracks[trackIndex];
        tile.setOnPlay([this, track, trackIndex] {
          if (onPlayTrack) {
            onPlayTrack(track, static_cast<int>(trackIndex));
          }
        });
        tile.bind(track.displayTitle(), joinParts({track.displayArtist(), track.album}), bindTrackArtwork(track),
                  "music", renderer, tileSelected, hovered, highlightQuery, "Play this track", focusRingVisible && focusIndex && *focusIndex == index,
                  {}, isCurrent, isCurrent && currentIsPlaying);
      }
      break;
    }
    }
  }

  void EntityGridAdapter::onActivate(std::size_t index) { activateIndex(index, true); }

  void EntityGridAdapter::activateIndex(std::size_t index, bool gated) {
    const auto allowed = [&](const std::string& key) {
      return !gated || !activationGate || activationGate(key);
    };
    switch (mode) {
    case EntityGridMode::Artists:
      if (artists != nullptr && index < artists->size() && onOpenArtist &&
          allowed("artist:" + (*artists)[index].name)) {
        onOpenArtist((*artists)[index].name);
      }
      break;
    case EntityGridMode::Playlists:
      if (playlists != nullptr && index < playlists->size() && onOpenPlaylist &&
          allowed("playlist:" + (*playlists)[index].name)) {
        onOpenPlaylist((*playlists)[index].name);
      }
      break;
    case EntityGridMode::Folders:
      // Folder tiles open their folder on double click; track tiles
      // play their track (in folder context) on double click.
      if (folder != nullptr && index < folder->subfolders.size() && onOpenFolder &&
          allowed("folder:" + folder->subfolders[index])) {
        onOpenFolder(folder->subfolders[index]);
      } else if (folder != nullptr && index >= folder->subfolders.size()) {
        const std::size_t trackIndex = index - folder->subfolders.size();
        if (trackIndex < folder->tracks.size() && onPlayTrack &&
            allowed("track:" + folder->tracks[trackIndex].uri)) {
          onPlayTrack(folder->tracks[trackIndex], static_cast<int>(trackIndex));
        }
      }
      break;
    }
  }

  bool EntityGridAdapter::isCurrentEntityAt(std::size_t index) const {
    if (!hasCurrentTrack) {
      return false;
    }
    switch (mode) {
    case EntityGridMode::Artists:
      return artists != nullptr && index < artists->size() &&
          trackCreditsArtist(currentTrack, (*artists)[index].name);
    case EntityGridMode::Playlists:
      return false; // contents not loaded per tile
    case EntityGridMode::Folders: {
      if (folder == nullptr) {
        return false;
      }
      if (index < folder->subfolders.size()) {
        const std::string& path = folder->subfolders[index];
        const std::string dir = folderPathOfUri(currentTrack.uri);
        return dir == path || dir.starts_with(path + "/");
      }
      const std::size_t trackIndex = index - folder->subfolders.size();
      return trackIndex < folder->tracks.size() && folder->tracks[trackIndex].uri == currentTrack.uri;
    }
    }
    return false;
  }

  bool EntityGridAdapter::overlayHitTest(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                                         float cellHeight) const {
    // While the entity is playing, its tile shows the state-only
    // equalizer instead of the hover Play button: no overlay press.
    return index < itemCount() && !(isCurrentEntityAt(index) && currentIsPlaying) &&
        inTilePlayButton(cellLocalX, cellLocalY, cellWidth, cellHeight);
  }

  void EntityGridAdapter::applyOverlayHover(Node& tile, bool hovered) {
    static_cast<EntityTile&>(tile).setPlayButtonOverlayHovered(hovered);
  }

  bool EntityGridAdapter::onPointerPress(std::size_t index, float cellLocalX, float cellLocalY, float cellWidth,
                                         float cellHeight) {
    if (!inTilePlayButton(cellLocalX, cellLocalY, cellWidth, cellHeight) ||
        (isCurrentEntityAt(index) && currentIsPlaying)) {
      // Body press: capture it; activation is decided on release.
      pressedIndex = index;
      return true;
    }
    switch (mode) {
    case EntityGridMode::Artists:
      if (artists != nullptr && index < artists->size() && onPlayArtist) {
        onPlayArtist((*artists)[index].name);
        return true;
      }
      break;
    case EntityGridMode::Playlists:
      if (playlists != nullptr && index < playlists->size() && onPlayPlaylist) {
        onPlayPlaylist((*playlists)[index].name);
        return true;
      }
      break;
    case EntityGridMode::Folders:
      if (folder != nullptr) {
        if (index < folder->subfolders.size()) {
          if (onPlayFolder) {
            onPlayFolder(folder->subfolders[index]);
            return true;
          }
        } else {
          const std::size_t trackIndex = index - folder->subfolders.size();
          if (trackIndex < folder->tracks.size() && onPlayTrack) {
            onPlayTrack(folder->tracks[trackIndex], static_cast<int>(trackIndex));
            return true;
          }
        }
      }
      break;
    }
    return false;
  }

  VirtualGridAdapter::PointerReleaseResult EntityGridAdapter::onPointerRelease(std::optional<std::size_t> index) {
    const auto pressed = pressedIndex;
    pressedIndex.reset();
    if (pressed && index && *index == *pressed) {
      return {.rebind = false, .activateIndex = index};
    }
    return {};
  }

  bool EntityGridAdapter::onPointerDrag(std::optional<std::size_t>, float, float, float, float) {
    pressedIndex.reset();
    return false;
  }

  void EntityGridAdapter::onPointerCancel() { pressedIndex.reset(); }

  void EntityGridAdapter::onSecondaryActivate(std::size_t index, float anchorX, float anchorY) {
    const auto it = boundTiles.find(index);
    if (it == boundTiles.end()) {
      return;
    }
    Node* tileNode = it->second;
    float tileX = 0.0F;
    float tileY = 0.0F;
    Node::absolutePosition(tileNode, tileX, tileY);
    const float offX = anchorX - tileX;
    const float offY = anchorY - tileY;
    const auto selectTile = [this, tileNode, index] {
      if (contextSelectedTile != nullptr && contextSelectedTile != tileNode) {
        static_cast<EntityTile*>(contextSelectedTile)->setMenuSelected(false);
      }
      contextSelectedIndex = index;
      contextSelectedTile = tileNode;
      static_cast<EntityTile*>(tileNode)->setMenuSelected(true);
    };
    switch (mode) {
    case EntityGridMode::Artists:
      if (artists != nullptr && index < artists->size() && onShowArtistMenu) {
        selectTile();
        onShowArtistMenu((*artists)[index].name, tileNode, offX, offY);
      }
      break;
    case EntityGridMode::Playlists:
      if (playlists != nullptr && index < playlists->size() && onShowPlaylistMenu) {
        selectTile();
        onShowPlaylistMenu((*playlists)[index].name, tileNode, offX, offY);
      }
      break;
    case EntityGridMode::Folders:
      if (folder != nullptr && index < folder->subfolders.size() && onShowFolderMenu) {
        selectTile();
        onShowFolderMenu(folder->subfolders[index], tileNode, offX, offY);
      } else if (folder != nullptr && onShowTrackMenu) {
        const std::size_t trackIndex = index - folder->subfolders.size();
        if (trackIndex < folder->tracks.size()) {
          selectTile();
          onShowTrackMenu(folder->tracks[trackIndex], -1, tileNode, offX, offY);
        }
      }
      break;
    }
  }

  void EntityGridAdapter::releaseTile(Node& tile, Renderer&) {
    for (auto it = boundTiles.begin(); it != boundTiles.end();) {
      if (it->second == &tile) {
        it = boundTiles.erase(it);
      } else {
        ++it;
      }
    }
    if (contextSelectedTile == &tile) {
      contextSelectedTile = nullptr;
    }
  }

  void EntityGridAdapter::destroyTile(Node& tile) {
    for (auto it = boundTiles.begin(); it != boundTiles.end();) {
      if (it->second == &tile) {
        it = boundTiles.erase(it);
      } else {
        ++it;
      }
    }
    if (contextSelectedTile == &tile) {
      contextSelectedTile = nullptr;
    }
  }

  // -- TrackListAdapter -------------------------------------------------------

  std::string TrackListAdapter::keyForIndex(std::size_t index) const {
    switch (mode) {
    case TrackListMode::Artists:
      if (artists != nullptr && index < artists->size()) {
        return "artist:" + (*artists)[index].name;
      }
      break;
    case TrackListMode::Playlists:
      if (playlists != nullptr && index < playlists->size()) {
        return "playlist:" + (*playlists)[index].name;
      }
      break;
    case TrackListMode::Queue:
      if (tracks != nullptr && index < tracks->size()) {
        const Track& track = (*tracks)[index];
        return "queuepos:" + std::to_string(track.pos >= 0 ? track.pos : static_cast<int>(index));
      }
      break;
    case TrackListMode::AlbumsList:
      if (albums != nullptr && index < albums->size()) {
        return "album:" + (*albums)[index]->key;
      }
      break;
    case TrackListMode::ArtistGrouped:
      if (artistItems != nullptr && index < artistItems->size()) {
        const auto& item = (*artistItems)[index];
        if (item.isHeader && item.album != nullptr) {
          return "album:" + item.album->key;
        }
        return "track:" + item.track.uri;
      }
      break;
    case TrackListMode::Folders:
      if (folder != nullptr) {
        if (index < folder->subfolders.size()) {
          return "folder:" + folder->subfolders[index];
        }
        const std::size_t trackIndex = index - folder->subfolders.size();
        if (trackIndex < folder->tracks.size()) {
          return "track:" + folder->tracks[trackIndex].uri;
        }
      }
      break;
    default:
      if (tracks != nullptr && index < tracks->size()) {
        return "track:" + (*tracks)[index].uri;
      }
      break;
    }
    return {};
  }

  std::size_t TrackListAdapter::itemCount() const {
    switch (mode) {
    case TrackListMode::Artists:
      return artists != nullptr ? artists->size() : 0;
    case TrackListMode::Playlists:
      return playlists != nullptr ? playlists->size() : 0;
    case TrackListMode::Folders:
      return folder != nullptr ? folder->subfolders.size() + folder->tracks.size() : 0;
    case TrackListMode::ArtistGrouped:
      return artistItems != nullptr ? artistItems->size() : 0;
    case TrackListMode::AlbumsList:
      return albums != nullptr ? albums->size() : 0;
    default:
      return tracks != nullptr ? tracks->size() : 0;
    }
  }

  std::uint64_t TrackListAdapter::itemKey(std::size_t index) const {
    return static_cast<std::uint64_t>(index + 1);
  }

  // Every mode activates on row click (play / open artist, playlist or
  // folder). Without this the VirtualListView disables its slots and the
  // dispatcher never delivers clicks to onActivate.
  bool TrackListAdapter::itemInteractive(std::size_t) const { return true; }

  float TrackListAdapter::measureItem(Renderer&, std::size_t index, float) {
    if (mode == TrackListMode::ArtistGrouped && artistItems != nullptr && index < artistItems->size() &&
        (*artistItems)[index].isHeader) {
      return 80.0F;
    }
    return kRowHeight;
  }

  std::unique_ptr<Node> TrackListAdapter::createItem() { return std::make_unique<TrackRow>(); }

  void TrackListAdapter::bindItem(Renderer& renderer, Node& item, std::size_t index, float, bool hovered) {
    auto& row = static_cast<TrackRow&>(item);
    for (auto it = boundRows.begin(); it != boundRows.end();) {
      if (it->second == &item) {
        it = boundRows.erase(it);
      } else {
        ++it;
      }
    }
    boundRows[index] = &item;
    if (contextSelectedRow == &item) {
      contextSelectedRow = nullptr;
    }
    row.m_onPlay = onPlayTrack;
    row.m_onPlayArtist = onPlayArtist;
    row.m_onPlayPlaylist = onPlayPlaylist;
    row.m_onPlayAlbum = onPlayAlbumUris;
    row.m_onToggleAlbum = onToggleAlbum;
    row.m_onPlayQueuePos = onPlayQueuePos;
    row.m_onPlayFolder = onPlayFolder;
    row.m_onDelete = onDeleteQueuePos;
    row.m_onMove = onMoveQueuePos;
    row.setShowQueueButtons(false, -1, 0);
    row.setShowPlay(false);
    row.setShowExtra(false);
    row.setShowMenu(false);
    row.m_onShowMenu = nullptr;
    row.bindTrack(Track{}, -1);
    row.setColumnsMode(false);
    row.setFocused(false);
    row.setShowDragHandle(false);
    row.setOpacity(1.0F);
    if (mode != selectedMode) {
      selectedMode = mode;
      selectedKey.clear();
    }

    const auto bindTrackArtwork = [&](const Track& track) {
      std::string artPath;
      if (artPathForTrack) {
        artPath = artPathForTrack(track);
      }
      if (artPath.empty() && onNeedsArtworkForTrack) {
        onNeedsArtworkForTrack(track);
      }
      row.bindArtwork(renderer, artPath);
    };

    bool current = false;
    switch (mode) {
    case TrackListMode::Artists: {
      if (artists == nullptr || index >= artists->size()) {
        return;
      }
      const auto& artist = (*artists)[index];
      row.m_artistName = artist.name;
      current = hasCurrentTrack && trackCreditsArtist(currentTrack, artist.name);
      row.setShowPlay(!(current && currentIsPlaying));
      row.setShowMenu(true);
      row.m_onShowMenu = [this, name = artist.name](Node* anchor, float offX, float offY) {
        if (onShowArtistMenu) {
          onShowArtistMenu(name, anchor, offX, offY);
        }
      };
      row.bindText("", artist.name,
                   std::format("{} albums · {} tracks", artist.albumCount, artist.trackCount), "", highlightQuery);
      std::string artPath;
      if (artPathForArtist) {
        artPath = artPathForArtist(artist.name);
      }
      if (artPath.empty() && onNeedsArtistArtwork) {
        onNeedsArtistArtwork(artist.name);
      }
      row.bindArtwork(renderer, artPath);
      row.showArtwork(true);
      row.showLeadGlyph(nullptr);
      break;
    }
    case TrackListMode::Playlists: {
      if (playlists == nullptr || index >= playlists->size()) {
        return;
      }
      row.m_playlistName = (*playlists)[index].name;
      row.setShowPlay(true);
      row.setShowMenu(true);
      row.m_onShowMenu = [this, name = (*playlists)[index].name](Node* anchor, float offX, float offY) {
        if (onShowPlaylistMenu) {
          onShowPlaylistMenu(name, anchor, offX, offY);
        }
      };
      row.bindText("", (*playlists)[index].name, "", "", highlightQuery);
      row.showArtwork(false);
      row.showLeadGlyph("playlist");
      break;
    }
    case TrackListMode::Queue: {
      if (tracks == nullptr || index >= tracks->size()) {
        return;
      }
      const auto& track = (*tracks)[index];
      // Real queue position (filtered copies keep it in Track::pos);
      // play/delete/menu actions must use it, not the list index.
      const int queuePos = track.pos >= 0 ? track.pos : static_cast<int>(index);
      row.bindTrack(track, queuePos);
      row.setQueueRow(true);
      row.bindText(std::to_string(queuePos + 1), track.displayTitle(),
                   joinParts({track.displayArtist(), track.album}), formatTime(track.durationSeconds), highlightQuery);
      row.showLeadGlyph(nullptr);
      row.showArtwork(true);
      bindTrackArtwork(track);
      // Queue rows carry no Play or trash buttons: activation is
      // double-click/Enter (artwork Play glyph is hover/focus-only
      // affordance), removal lives in the three-dot menu.
      row.setShowPlay(false);
      row.setShowMenu(true);
      row.m_onShowMenu = [this, track, queuePos](Node* anchor, float offX, float offY) {
        if (onShowTrackMenu) {
          onShowTrackMenu(track, queuePos, anchor, offX, offY);
        }
      };
      row.setShowQueueButtons(false, queuePos, static_cast<int>(tracks->size()));
      row.setShowDragHandle(!queueFiltered);
      if (!queueFiltered) {
        Node* rowNode = &item;
        row.m_onDragPress = [this, index, rowNode](float sceneX, float sceneY, bool pressed) {
          onQueueDragPress(index, rowNode, sceneX, sceneY, pressed);
        };
        row.m_onDragMotion = [this, index](float sceneX, float sceneY) { onQueueDragMotion(index, sceneX, sceneY); };
      }
      current = queuePos == currentQueuePos;
      break;
    }
    case TrackListMode::AlbumsList: {
      if (albums == nullptr || index >= albums->size()) {
        return;
      }
      const Album* album = (*albums)[index];
      row.m_albumHeaderUris.reserve(album->tracks.size());
      for (const Track& track : album->tracks) {
        row.m_albumHeaderUris.push_back(track.uri);
      }
      if (hasCurrentTrack) {
        for (const Track& track : album->tracks) {
          if (track.uri == currentTrack.uri) {
            current = true;
            break;
          }
        }
      }
      row.setShowPlay(!(current && currentIsPlaying));
      row.setShowMenu(true);
      row.m_onShowMenu = [this, album](Node* anchor, float offX, float offY) {
        if (onShowAlbumMenu) {
          onShowAlbumMenu(album, anchor, offX, offY);
        }
      };
      row.bindText("",
                   album->title,
                   joinParts({album->artist,
                              album->year > 0 ? std::to_string(album->year) : std::string{},
                              std::format("{} tracks", album->tracks.size())}),
                   "",
                   highlightQuery);
      row.showLeadGlyph(nullptr);
      row.showArtwork(true);
      if (!album->tracks.empty()) {
        bindTrackArtwork(album->tracks.front());
      }
      break;
    }
    case TrackListMode::ArtistGrouped: {
      if (artistItems == nullptr || index >= artistItems->size()) {
        return;
      }
      const auto& item = (*artistItems)[index];
      if (item.isHeader && item.album != nullptr) {
        if (hasCurrentTrack) {
          for (const Track& track : item.album->tracks) {
            if (track.uri == currentTrack.uri) {
              current = true;
              break;
            }
          }
        }
        row.m_albumHeaderUris = item.albumUris;
        row.m_headerAlbumKey = item.album->key;
        row.setExtraCollapsed(item.collapsed);
        row.setShowExtra(true);
        row.bindText("",
                     item.album->title,
                     joinParts({item.album->year > 0 ? std::to_string(item.album->year) : std::string{},
                                std::format("{} Song{}", item.albumUris.size(),
                                            item.albumUris.size() == 1 ? "" : "s")}),
                     "",
                     highlightQuery);
        row.setTitleBold(true);
        row.setShowMenu(true);
        row.m_onShowMenu = [this, album = item.album](Node* anchor, float offX, float offY) {
          if (onShowAlbumMenu) {
            onShowAlbumMenu(album, anchor, offX, offY);
          }
        };
        row.showLeadGlyph(nullptr);
        row.showArtwork(true);
        bindTrackArtwork(item.track);
        row.setShowPlay(!(current && currentIsPlaying));
      } else {
        current = hasCurrentTrack && item.track.uri == currentTrack.uri;
        row.bindTrack(item.track, static_cast<int>(index));
        row.setShowMenu(true);
        row.m_onShowMenu = [this, track = item.track](Node* anchor, float offX, float offY) {
          if (onShowTrackMenu) {
            onShowTrackMenu(track, -1, anchor, offX, offY);
          }
        };
        const std::string indexText = item.track.trackNumber > 0 ? std::to_string(item.track.trackNumber) : "";
        row.bindText(indexText,
                     item.track.displayTitle(),
                     joinParts({item.track.displayArtist(), item.track.album}),
                     formatTime(item.track.durationSeconds),
                     highlightQuery);
        row.showLeadGlyph(nullptr);
        row.showArtwork(true);
        bindTrackArtwork(item.track);
        row.setShowPlay(false);
      }
      break;
    }
    default: {
      if (tracks == nullptr || index >= tracks->size()) {
        return;
      }
      const auto& track = (*tracks)[index];
      current = hasCurrentTrack && track.uri == currentTrack.uri;
      row.bindTrack(track, static_cast<int>(index));
      if (mode == TrackListMode::Tracks && trackColumns != nullptr) {
        row.setColumnsMode(true);
        row.bindColumns(track, *trackColumns, highlightQuery);
      } else {
        const std::string indexText =
            mode == TrackListMode::AlbumTracks && track.trackNumber > 0 ? std::to_string(track.trackNumber) : "";
        row.bindText(indexText, track.displayTitle(), joinParts({track.displayArtist(), track.album}),
                     formatTime(track.durationSeconds), highlightQuery);
      }
      row.showLeadGlyph(nullptr);
      row.showArtwork(true);
      bindTrackArtwork(track);
      row.setShowPlay(false);
      row.setShowMenu(true);
      row.m_onShowMenu = [this, track](Node* anchor, float offX, float offY) {
        if (onShowTrackMenu) {
          onShowTrackMenu(track, -1, anchor, offX, offY);
        }
      };
      break;
    }
    case TrackListMode::Folders: {
      if (folder == nullptr) {
        return;
      }
      if (index < folder->subfolders.size()) {
        const std::string& path = folder->subfolders[index];
        if (hasCurrentTrack) {
          const std::string dir = folderPathOfUri(currentTrack.uri);
          current = dir == path || dir.starts_with(path + "/");
        }
        row.bindFolder(path);
        const std::size_t count =
            folderTrackCounts != nullptr && index < folderTrackCounts->size() ? (*folderTrackCounts)[index] : 0;
        row.bindText("", folderDisplayName(path), count > 0 ? std::format("{} tracks", count) : "", "", highlightQuery);
        row.showArtwork(false);
        if (iconPathFor) {
          row.showLeadIcon(renderer, iconPathFor("folder", 48), "folder");
        } else {
          row.showLeadGlyph("folder");
        }
        row.setShowMenu(true);
        row.m_onShowMenu = [this, path](Node* anchor, float offX, float offY) {
          if (onShowFolderMenu) {
            onShowFolderMenu(path, anchor, offX, offY);
          }
        };
        row.setShowPlay(true);
      } else {
        const std::size_t trackIndex = index - folder->subfolders.size();
        if (trackIndex >= folder->tracks.size()) {
          return;
        }
        const auto& track = folder->tracks[trackIndex];
        current = hasCurrentTrack && track.uri == currentTrack.uri;
        row.bindTrack(track, static_cast<int>(trackIndex));
        row.bindText("", track.displayTitle(), joinParts({track.displayArtist(), track.album}),
                     formatTime(track.durationSeconds), highlightQuery);
        row.showLeadGlyph(nullptr);
        row.showArtwork(true);
        bindTrackArtwork(track);
        row.setShowPlay(false);
        row.setShowMenu(true);
        row.m_onShowMenu = [this, track](Node* anchor, float offX, float offY) {
          if (onShowTrackMenu) {
            onShowTrackMenu(track, -1, anchor, offX, offY);
          }
        };
      }
      break;
    }
    }
    const std::string rowKey = keyForIndex(index);
    row.setFocused(focusRingVisible && focusIndex && *focusIndex == index);
    row.setCurrentPlaying(currentIsPlaying);
    row.setStateColors(current, hovered, !selectedKey.empty() && selectedKey == rowKey);
    if (queueDrag.active && queueDrag.insertionIndex && index == *queueDrag.insertionIndex) {
      updateQueueDropIndicator(&item, false);
    }
  }

  void TrackListAdapter::onActivate(std::size_t index) { activateIndex(index, true); }

  void TrackListAdapter::activateIndex(std::size_t index, bool gated) {
    // Luciole file-view model: a single click only selects the row
    // (highlight follows selectedKey in bindItem); a double click on
    // the same entity activates it — opens albums/artists/playlists/
    // folders, plays tracks in the current page's context. Explicit
    // Play buttons inside rows are not gated.
    const std::string key = keyForIndex(index);
    if (!key.empty()) {
      selectedKey = key;
    }
    const auto allowed = [this, &key, gated] { return key.empty() || !gated || !activationGate || activationGate(key); };
    switch (mode) {
    case TrackListMode::Artists:
      if (artists != nullptr && index < artists->size() && onOpenArtist && allowed()) {
        onOpenArtist((*artists)[index].name);
      }
      break;
    case TrackListMode::Playlists:
      if (playlists != nullptr && index < playlists->size() && onOpenPlaylist && allowed()) {
        onOpenPlaylist((*playlists)[index].name);
      }
      break;
    case TrackListMode::Queue:
      if (tracks != nullptr && index < tracks->size() && onPlayQueuePos && allowed()) {
        const Track& track = (*tracks)[index];
        onPlayQueuePos(track.pos >= 0 ? track.pos : static_cast<int>(index));
      }
      break;
    case TrackListMode::AlbumsList:
      if (albums != nullptr && index < albums->size() && onOpenAlbum && allowed()) {
        onOpenAlbum((*albums)[index]->key, false);
      }
      break;
    case TrackListMode::ArtistGrouped:
      if (artistItems != nullptr && index < artistItems->size()) {
        const auto& item = (*artistItems)[index];
        if (item.isHeader && item.album != nullptr) {
          if (onOpenAlbum && allowed()) {
            onOpenAlbum(item.album->key, true);
          }
        } else if (onPlayTrack && allowed()) {
          onPlayTrack(item.track, static_cast<int>(index));
        }
      }
      break;
    case TrackListMode::Folders:
      if (folder != nullptr) {
        if (index < folder->subfolders.size()) {
          if (onOpenFolder && allowed()) {
            onOpenFolder(folder->subfolders[index]);
          }
        } else {
          const std::size_t trackIndex = index - folder->subfolders.size();
          if (trackIndex < folder->tracks.size() && onPlayTrack && allowed()) {
            onPlayTrack(folder->tracks[trackIndex], static_cast<int>(trackIndex));
          }
        }
      }
      break;
    default:
      // Tracks / AlbumTracks / PlaylistTracks: double-click plays the
      // track in this page's context (see playTrackInContext).
      if (tracks != nullptr && index < tracks->size() && onPlayTrack && allowed()) {
        onPlayTrack((*tracks)[index], static_cast<int>(index));
      }
      break;
    }
  }

  void TrackListAdapter::onSecondaryActivate(std::size_t index, float anchorX, float anchorY) {
    // Right-click: select the row (Luciole model), then open its menu
    // anchored at the click point.
    const std::string key = keyForIndex(index);
    if (key.empty()) {
      return;
    }
    selectedKey = key;
    const auto it = boundRows.find(index);
    if (it == boundRows.end()) {
      return;
    }
    Node* rowNode = it->second;
    auto& row = static_cast<TrackRow&>(*rowNode);
    if (contextSelectedRow != nullptr && contextSelectedRow != rowNode) {
      static_cast<TrackRow*>(contextSelectedRow)->setSelected(false);
    }
    contextSelectedRow = rowNode;
    row.setSelected(true);
    float rowX = 0.0F;
    float rowY = 0.0F;
    Node::absolutePosition(rowNode, rowX, rowY);
    const float offX = anchorX - rowX;
    const float offY = anchorY - rowY;
    switch (mode) {
    case TrackListMode::Artists:
      if (artists != nullptr && index < artists->size() && onShowArtistMenu) {
        onShowArtistMenu((*artists)[index].name, rowNode, offX, offY);
      }
      break;
    case TrackListMode::Playlists:
      if (playlists != nullptr && index < playlists->size() && onShowPlaylistMenu) {
        onShowPlaylistMenu((*playlists)[index].name, rowNode, offX, offY);
      }
      break;
    case TrackListMode::AlbumsList:
      if (albums != nullptr && index < albums->size() && onShowAlbumMenu) {
        onShowAlbumMenu((*albums)[index], rowNode, offX, offY);
      }
      break;
    case TrackListMode::ArtistGrouped:
      if (artistItems != nullptr && index < artistItems->size()) {
        const auto& item = (*artistItems)[index];
        if (item.isHeader && item.album != nullptr && onShowAlbumMenu) {
          onShowAlbumMenu(item.album, rowNode, offX, offY);
        } else if (!item.isHeader && onShowTrackMenu) {
          onShowTrackMenu(item.track, -1, rowNode, offX, offY);
        }
      }
      break;
    case TrackListMode::Folders:
      if (folder != nullptr) {
        if (index < folder->subfolders.size()) {
          if (onShowFolderMenu) {
            onShowFolderMenu(folder->subfolders[index], rowNode, offX, offY);
          }
        } else {
          const std::size_t trackIndex = index - folder->subfolders.size();
          if (trackIndex < folder->tracks.size() && onShowTrackMenu) {
            onShowTrackMenu(folder->tracks[trackIndex], -1, rowNode, offX, offY);
          }
        }
      }
      break;
    default:
      if (tracks != nullptr && index < tracks->size() && onShowTrackMenu) {
        const Track& track = (*tracks)[index];
        const int queuePos = mode == TrackListMode::Queue
                                 ? (track.pos >= 0 ? track.pos : static_cast<int>(index))
                                 : -1;
        onShowTrackMenu(track, queuePos, rowNode, offX, offY);
      }
      break;
    }
  }

  void TrackListAdapter::onQueueDragPress(std::size_t index, Node* rowNode, float sceneX, float sceneY, bool pressed) {
    if (queueFiltered) {
      return; // filtered indices are not queue positions; no dragging
    }
    if (pressed) {
      queueDrag = QueueDragState{};
      queueDrag.active = true;
      queueDrag.fromIndex = index;
      queueDrag.startSceneX = sceneX;
      queueDrag.startSceneY = sceneY;
      queueDrag.dragRowNode = rowNode;
      return;
    }
    if (!queueDrag.active) {
      return;
    }
    const QueueDragState drag = queueDrag;
    queueDrag = QueueDragState{};
    if (drag.dragRowNode != nullptr) {
      drag.dragRowNode->setOpacity(1.0F);
    }
    hideQueueDropIndicator();
    if (!drag.moved || !drag.insertionIndex || !onMoveQueuePos) {
      return;
    }
    std::size_t insertion = *drag.insertionIndex;
    if (insertion > drag.fromIndex) {
      --insertion; // moveListItem semantics -> MPD move target index
    }
    if (insertion != drag.fromIndex) {
      onMoveQueuePos(static_cast<int>(drag.fromIndex), static_cast<int>(insertion));
    }
  }

  void TrackListAdapter::onQueueDragMotion(std::size_t index, float sceneX, float sceneY) {
    QueueDragState& drag = queueDrag;
    if (!drag.active || drag.fromIndex != index) {
      return;
    }
    if (!drag.moved) {
      if (std::hypot(sceneX - drag.startSceneX, sceneY - drag.startSceneY) < 8.0F) {
        return;
      }
      drag.moved = true;
      if (drag.dragRowNode != nullptr) {
        drag.dragRowNode->setOpacity(0.72F);
      }
    }
    // Insertion index from the midpoints of currently bound rows.
    std::vector<std::size_t> keys;
    keys.reserve(boundRows.size());
    for (const auto& [idx, node] : boundRows) {
      (void)node;
      keys.push_back(idx);
    }
    std::sort(keys.begin(), keys.end());
    std::optional<std::size_t> insertion;
    std::size_t lastBound = drag.fromIndex;
    for (const std::size_t idx : keys) {
      Node* node = boundRows[idx];
      lastBound = idx;
      float ignoredX = 0.0F;
      float itemY = 0.0F;
      Node::absolutePosition(node, ignoredX, itemY);
      if (sceneY < itemY + node->height() * 0.5F) {
        insertion = idx;
        break;
      }
    }
    if (!insertion) {
      insertion = lastBound + 1;
    }
    // Auto-scroll while holding near the viewport edges.
    if (listView != nullptr) {
      float viewX = 0.0F;
      float viewY = 0.0F;
      Node::absolutePosition(listView, viewX, viewY);
      constexpr float kEdge = 48.0F;
      if (sceneY < viewY + kEdge) {
        listView->scrollView().scrollBy(-6.0F);
      } else if (sceneY > viewY + listView->height() - kEdge) {
        listView->scrollView().scrollBy(6.0F);
      }
    }
    const bool valid = *insertion != drag.fromIndex && *insertion != drag.fromIndex + 1;
    drag.insertionIndex = valid ? insertion : std::nullopt;
    if (drag.insertionIndex) {
      Node* targetNode = nullptr;
      bool pastEnd = false;
      if (boundRows.contains(*drag.insertionIndex)) {
        targetNode = boundRows[*drag.insertionIndex];
      } else {
        targetNode = boundRows[lastBound];
        pastEnd = true;
      }
      updateQueueDropIndicator(targetNode, pastEnd);
    } else {
      hideQueueDropIndicator();
    }
  }

  void TrackListAdapter::updateQueueDropIndicator(Node* targetNode, bool pastEnd) {
    if (queueDropIndicator == nullptr || queueDropContainer == nullptr || targetNode == nullptr) {
      return;
    }
    float containerX = 0.0F;
    float containerY = 0.0F;
    float targetX = 0.0F;
    float targetY = 0.0F;
    Node::absolutePosition(queueDropContainer, containerX, containerY);
    Node::absolutePosition(targetNode, targetX, targetY);
    constexpr float kGapHalf = 2.0F; // list itemGap (4) / 2, as in lib list_drag at scale 1
    const float y =
        pastEnd ? (targetY + targetNode->height() + kGapHalf - containerY) : (targetY - kGapHalf - containerY);
    queueDropIndicator->setPosition(Style::spaceXs, y);
    queueDropIndicator->setFrameSize(std::max(1.0F, queueDropContainer->width() - 2.0F * Style::spaceXs), 3.0F);
    queueDropIndicator->setVisible(true);
  }

  void TrackListAdapter::hideQueueDropIndicator() {
    if (queueDropIndicator != nullptr) {
      queueDropIndicator->setVisible(false);
    }
  }

  // -- Scene construction -----------------------------------------------------

  namespace {

    std::unique_ptr<Flex> pageHeader(const std::string& title, const std::string& subtitle) {
      auto header = ui::row({
          .align = FlexAlign::Center,
          .gap = 12.0F,
      });
      auto texts = ui::column({
          .align = FlexAlign::Start,
          .gap = 2.0F,
          .flexGrow = 1.0F,
      });
      texts->addChild(ui::label({
          .text = title,
          .fontSize = Style::fontSizeHeader,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 1,
      }));
      if (!subtitle.empty()) {
        texts->addChild(ui::label({
            .text = subtitle,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = 1,
        }));
      }
      header->addChild(std::move(texts));
      return header;
    }

    std::unique_ptr<Button> ghostButton(const char* glyph, std::string text, const char* tooltip,
                                        std::function<void()> onClick) {
      return ui::button({
          .text = std::move(text),
          .glyph = glyph,
          .variant = ButtonVariant::Ghost,
          .tooltip = tooltip,
          .minHeight = Style::controlHeightSm,
          .styleRadius = Style::radiusMd,
          .onClick = std::move(onClick),
          .configure = [](Button& button) { button.setTabStop(false); },
      });
    }

  } // namespace

  void Application::registerSettingsRow(Node* node, int card, int page, const std::string& text) {
    std::string lowered = text;
    for (char& c : lowered) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    m_settingsSearchRows.push_back({node, card, page, std::move(lowered)});
  }

  void Application::applySettingsSearch() {
    const auto show = [](Node* node, bool shown) {
      if (node != nullptr) {
        node->setVisible(shown);
        node->setParticipatesInLayout(shown);
      }
    };
    std::string query = m_settingsQuery;
    for (char& c : query) {
      c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (query.empty()) {
      for (std::size_t i = 0; i < m_settingsPages.size(); ++i) {
        show(m_settingsPages[i], static_cast<int>(i) == m_settingsSection);
      }
      for (Flex* heading : m_settingsHeadings) {
        show(heading, false);
      }
      for (const auto& card : m_settingsCards) {
        show(card.node, true);
      }
      for (const auto& row : m_settingsSearchRows) {
        show(row.node, true);
      }
      show(m_settingsNoResults, false);
      for (std::size_t i = 0; i < m_settingsNavButtons.size(); ++i) {
        if (m_settingsNavButtons[i] != nullptr) {
          m_settingsNavButtons[i]->setSelected(static_cast<int>(i) == m_settingsSection);
        }
      }
      return;
    }
    std::vector<char> cardShown(m_settingsCards.size(), 0);
    std::vector<char> pageShown(m_settingsPages.size(), 0);
    for (const auto& row : m_settingsSearchRows) {
      const bool hit = row.text.find(query) != std::string::npos;
      show(row.node, hit);
      if (hit) {
        if (row.card >= 0 && row.card < static_cast<int>(cardShown.size())) {
          cardShown[static_cast<std::size_t>(row.card)] = 1;
        }
        if (row.page >= 0 && row.page < static_cast<int>(pageShown.size())) {
          pageShown[static_cast<std::size_t>(row.page)] = 1;
        }
      }
    }
    bool anyShown = false;
    for (std::size_t i = 0; i < m_settingsCards.size(); ++i) {
      show(m_settingsCards[i].node, cardShown[i] != 0);
      anyShown = anyShown || cardShown[i] != 0;
    }
    for (std::size_t i = 0; i < m_settingsPages.size(); ++i) {
      show(m_settingsPages[i], pageShown[i] != 0);
    }
    for (std::size_t i = 0; i < m_settingsHeadings.size(); ++i) {
      show(m_settingsHeadings[i], i < pageShown.size() && pageShown[i] != 0);
    }
    if (m_settingsNoResults != nullptr) {
      if (!anyShown) {
        m_settingsNoResults->setText(std::format("No results for \"{}\".", m_settingsQuery));
      }
      show(m_settingsNoResults, !anyShown);
    }
    for (Button* button : m_settingsNavButtons) {
      if (button != nullptr) {
        button->setSelected(false);
      }
    }
  }

  void Application::clearSettingsSearch() {
    m_settingsQuery.clear();
    if (m_settingsSearchInput != nullptr) {
      m_settingsSearchInput->setValue("");
    }
  }

  void Application::selectSettingsSection(int index) {
    if (index < 0 || index >= static_cast<int>(m_settingsPages.size())) {
      return;
    }
    m_settingsSection = index;
    clearSettingsSearch();
    applySettingsSearch();
    if (m_settingsBodyScroll != nullptr) {
      m_settingsBodyScroll->requestScrollToOffset(0.0F);
    }
    if (m_surface != nullptr) {
      m_surface->requestLayout();
    }
  }

  void Application::buildScene(std::uint32_t width, std::uint32_t height) {
    // The tooltip popup lives in the outgoing scene; drop it (hover
    // state is reset by setSceneRoot below and re-arms on next motion).
    dismissTooltipPopup();
    hideVolumePopup();
    hideEntityMenu();
    // Detach the persistent playback bar from the outgoing scene so
    // it survives this rebuild untouched (no re-measure, no shift).
    if (m_playbackBarNode != nullptr && m_playbackBarNode->parent() != nullptr) {
      m_playbackBarWidget = m_playbackBarNode->parent()->removeChild(m_playbackBarNode);
      m_playbackBarNode = nullptr;
    }
    const bool reuseBar = m_playbackBarWidget != nullptr;
    m_statusLabel = nullptr;
    m_errorLabel = nullptr;
    m_statsLabel = nullptr;
    if (!reuseBar) {
      m_nowTitle = nullptr;
      m_barArtistButton = nullptr;
      m_barAlbumButton = nullptr;
      m_barSeparatorLabel = nullptr;
      m_timeLabel = nullptr;
      m_durationLabel = nullptr;
      m_playPauseButton = nullptr;
      m_shuffleButton = nullptr;
      m_repeatButton = nullptr;
      m_consumeButton = nullptr;
      m_queueButton = nullptr;
      m_volumeButton = nullptr;
      m_progressBar = nullptr;
      m_nowArtwork = nullptr;
      m_nowArtworkPlaceholder = nullptr;
      m_barArtKey.clear();
      m_barArtPath.clear();
    }
    m_albumGrid = nullptr;
    m_entityGrid = nullptr;
    m_listView = nullptr;
    m_millerListViews.fill(nullptr);
    m_searchCountLabel = nullptr;
    m_searchInput = nullptr;
    m_searchIconButton = nullptr;
    m_searchSpacer = nullptr;
    m_activeSearchQuery = nullptr;
    m_globalSearchInput = nullptr;
    m_searchResultsBox = nullptr;
    m_npArtwork = nullptr;
    m_npArtPlaceholder = nullptr;
    m_npArtKey.clear();
    m_npArtPath.clear();
    m_npUri.clear();
    m_background = nullptr;
    m_mainColumn = nullptr;
    m_sidebarNode = nullptr;
    m_sidebarHandle = nullptr;
    m_sidebarDragging = false;
    m_searchFieldFocused = false;

    if (m_albumAdapter != nullptr) {
      m_albumAdapter->visibleAlbums = &m_visibleAlbums;
      m_albumAdapter->renderer = m_renderer;
      m_albumAdapter->contextSelectedIndex.reset();
      m_albumAdapter->contextSelectedTile = nullptr;
      m_albumAdapter->pressedIndex.reset();
    }
    if (m_entityGridAdapter != nullptr) {
      m_entityGridAdapter->renderer = m_renderer;
      m_entityGridAdapter->contextSelectedIndex.reset();
      m_entityGridAdapter->contextSelectedTile = nullptr;
      m_entityGridAdapter->pressedIndex.reset();
    }
    if (m_listAdapter != nullptr) {
      m_listAdapter->contextSelectedRow = nullptr;
      m_listAdapter->boundRows.clear();
      m_listAdapter->queueDropIndicator = nullptr;
      m_listAdapter->queueDropContainer = nullptr;
    }

    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);

    m_inputDispatcher.setSceneRoot(nullptr);
    auto root = ui::node({});
    root->setSize(w, h);
    root->setAnimationManager(&m_animations);
    m_sceneRoot = std::move(root);

    auto background = ui::box({
        .width = w,
        .height = h,
        .configure = [](Box& box) {
          box.setRadius(0.0F);
          box.setFill(colorSpecFromRole(ColorRole::Surface));
          box.setBorder(clearColor(), 0.0F);
          box.setPosition(0.0F, 0.0F);
        },
    });
    m_background = m_sceneRoot->addChild(std::move(background));

    auto main = ui::column({
        .out = &m_mainColumn,
        .align = FlexAlign::Stretch,
        .width = w,
        .height = h,
    });

    // Body: sidebar + content.
    auto body = ui::row({
        .align = FlexAlign::Stretch,
        .flexGrow = 1.0F,
    });

    // Sidebar: a single icon-only rail (see build below). NavDefs and
    // helpers are shared by the rail; width persists, handle on right.
    struct NavDef {
      const char* glyph;
      const char* label;
      const char* hint;
      Page page;
    };
    const NavDef navDefs[] = {
        {"album", "Albums", "Browse your music library by album", Page::Albums},
        {"microphone", "Artists", "Browse your music library by artist", Page::Artists},
        {"music", "Tracks", "Browse all tracks in your library", Page::Tracks},
        {"folder", "Folders", "Browse the music folders on the server", Page::Folders},
        {"playlist", "Playlists", "Browse playlists stored on the server (experimental)", Page::Playlists},
        {"settings", "Settings", "Connection, keybindings, network and audio output settings", Page::Settings},
    };
    const auto navSelected = [this](Page defPage) {
      // Queue and Now Playing are toggle views over the current
      // section: highlight the section underneath while open.
      const Page effectivePage =
          (m_page == Page::Queue || m_page == Page::NowPlaying) ? m_pageBeforeOverlay : m_page;
      return (defPage == Page::Settings && m_settingsDialogOpen) || (defPage == effectivePage) ||
          (defPage == Page::Albums && effectivePage == Page::AlbumDetail && !m_albumOpenedFromArtist) ||
          (defPage == Page::Artists &&
           (effectivePage == Page::ArtistDetail ||
            (effectivePage == Page::AlbumDetail && m_albumOpenedFromArtist))) ||
          (defPage == Page::Playlists && effectivePage == Page::PlaylistDetail);
    };
    const auto addSidebarHandle = [this](Flex* parent, float sidebarWidth) {
      auto handle = ui::inputArea({
          .cursorShape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COL_RESIZE,
          // Rect hit shape is essential: the default circle would make a
          // tall thin handle hittable only near its vertical center.
          .hitShape = InputArea::HitShape::Rect,
          .tooltip = "Drag to resize sidebar",
          .x = sidebarWidth - 5.0F,
          .y = 0.0F,
          .width = 10.0F,
          .height = 10.0F,
          .zIndex = 10,
          .participatesInLayout = false,
          .onMotion = [this](const InputArea::PointerData& data) {
            // Motion events carry only local coords (sceneX/pressed are
            // unset there), so gate on the area's own pressed state —
            // like Slider does — and reconstruct the scene X.
            if (m_sidebarHandle != nullptr && m_sidebarHandle->pressed()) {
              float sceneX = 0.0F;
              float sceneY = 0.0F;
              Node::mapToScene(m_sidebarHandle, data.localX, data.localY, sceneX, sceneY);
              sidebarHandleMoved(sceneX);
            }
          },
          .onPress = [this](const InputArea::PointerData& data) { sidebarHandlePressed(data.sceneX); },
          .onClick = [this](const InputArea::PointerData&) { m_sidebarDragging = false; },
          .configure = [](InputArea& area) { area.setTabStop(false); },
      });
      m_sidebarHandle = static_cast<InputArea*>(parent->addChild(std::move(handle)));
    };

    // The sidebar is a single icon-only rail (drag its right edge to
    // resize between 48px and 160px; width persists).
    {
      auto rail = ui::column({
          .out = &m_sidebarNode,
          .align = FlexAlign::Center,
          .gap = 10.0F,
          .padding = 8.0F,
          .fill = colorSpecFromRole(ColorRole::SurfaceContainerLow),
          .minWidth = 48.0F,
          .maxWidth = 160.0F,
          .width = m_sidebarWidth,
      });
      rail->addChild(ui::glyph({
          .glyph = "music",
          .glyphSize = 22.0F,
          .color = colorSpecFromRole(ColorRole::Primary),
      }));
      for (const auto& def : navDefs) {
        if (m_hiddenNavPages.contains(def.page)) {
          continue;
        }
        const Page target = def.page;
        rail->addChild(ui::button({
            .glyph = def.glyph,
            .glyphSize = 17.0F,
            .selected = navSelected(def.page),
            .variant = ButtonVariant::Tab,
            .tooltip = def.hint,
            .minWidth = 36.0F,
            .minHeight = 36.0F,
            .styleRadius = Style::radiusMd,
            .onClick = [this, target] { goToPage(target); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
      }
      rail->addChild(ui::flex(FlexDirection::Vertical, {.flexGrow = 1.0F}));
      rail->addChild(ui::button({
          .glyph = "refresh",
          .variant = ButtonVariant::Ghost,
          .tooltip = "Reconnect to the MPD server and reload the library",
          .minWidth = 36.0F,
          .minHeight = 36.0F,
          .onClick = [this] { m_worker.requestLoad(); },
          .configure = [](Button& button) { button.setTabStop(false); },
      }));
      addSidebarHandle(rail.get(), m_sidebarWidth);
      body->addChild(std::move(rail));
    }
    body->addChild(ui::separator({.orientation = SeparatorOrientation::VerticalRule}));

    // Content.
    auto content = ui::column({
        .align = FlexAlign::Stretch,
        .gap = 16.0F,
        .padding = 20.0F,
        .flexGrow = 1.0F,
    });

    const auto makeList = [&](ScrollViewState& state) {
      auto view = ui::virtualListView({
          .out = &m_listView,
          .state = &state,
          .itemGap = 4.0F,
          .adapter = m_listAdapter.get(),
          .flexGrow = 1.0F,
      });
      m_listAdapter->listView = m_listView;
      return view;
    };
    const auto makeEntityGrid = [&](ScrollViewState& state) {
      return ui::virtualGridView({
          .out = &m_entityGrid,
          .state = &state,
          .minCellWidth = gridCellWidth(),
          .cellHeight = gridCellWidth() + 64.0F, // + tile text overhead (kTileOverhead)
          .squareCells = false,
          .columnGap = 14.0F,
          .rowGap = 14.0F,
          .adapter = m_entityGridAdapter.get(),
          .flexGrow = 1.0F,
      });
    };
    // Header view switch (Luciole-style segmented control): glyph-only
    // segments on a SurfaceContainerHigh track. Grid is index 0 and
    // List index 1 everywhere; Folders adds Columns (Miller) at 2.
    const auto makeViewSwitch = [](bool miller, std::size_t selected,
                                   const std::function<void(std::size_t)>& onChange) {
      std::vector<ui::SegmentedOption> options{
          {.label = "", .glyph = "layout-grid", .tooltip = "Grid view (Ctrl+1)"},
          {.label = "", .glyph = "list", .tooltip = "List view (Ctrl+2)"},
      };
      if (miller) {
        options.push_back({.label = "", .glyph = "columns-3", .tooltip = "Columns view (Ctrl+3)"});
      }
      return ui::segmented({
          .options = std::move(options),
          .selectedIndex = selected,
          .fontSize = Style::baseGlyphSize,
          .compact = true,
          .surfaceRole = ColorRole::SurfaceContainerHigh,
          .onChange = onChange,
      });
    };
    // Header sort button (Luciole-style): opens the per-page sort menu
    // anchored to the header's right edge; tooltip names the choice.
    const auto sortButton = [this](Page page, Node* anchor) {
      return ui::button({
          .glyph = "arrows-sort",
          .variant = ButtonVariant::Ghost,
          .tooltip = sortSummary(page),
          .minWidth = 36.0F,
          .minHeight = 36.0F,
          .onClick = [this, page, anchor] { showSortMenu(page, anchor, anchor->width(), anchor->height()); },
          .configure = [](Button& button) { button.setTabStop(false); },
      });
    };
    // Tracks details header (Luciole-style columns): click a cell to
    // sort, drag a cell to reorder, drag its right-edge handle to
    // resize. Widths/order persist in columns.tracks.
    const auto makeTracksHeader = [this, w]() {
      m_tracksHeaderCells = {};
      auto header = ui::row({.align = FlexAlign::Center, .gap = 12.0F, .paddingV = 6.0F, .paddingH = 12.0F});
      const auto clearSpacer = [](Box& box) { box.setFill(clearColorSpec()); };
      header->addChild(ui::box({.width = 36.0F, .height = 36.0F, .configure = clearSpacer}));
      // InputArea children measure as zero without explicit sizes, so
      // every header cell gets a computed width up front (the flex
      // column absorbs whatever the fixed columns leave).
      float fixedSum = 0.0F;
      int flexCount = 0;
      for (const auto& def : m_trackColumns) {
        if (def.width > 0.0F) {
          fixedSum += def.width;
        } else {
          ++flexCount;
        }
      }
      const float cellGaps = m_trackColumns.size() > 1 ? 12.0F * static_cast<float>(m_trackColumns.size() - 1) : 0.0F;
      const float columnsWidth = std::max(200.0F, w - m_sidebarWidth - 200.0F);
      const float flexWidth =
          flexCount > 0 ? std::max(90.0F, (columnsWidth - fixedSum - cellGaps) / static_cast<float>(flexCount)) : 0.0F;
      auto columns = ui::row({.align = FlexAlign::Center, .gap = 12.0F, .flexGrow = 1.0F});
      Flex* columnsRaw = static_cast<Flex*>(header->addChild(std::move(columns)));
      for (std::size_t i = 0; i < m_trackColumns.size() && i < m_tracksHeaderCells.size(); ++i) {
        const TrackColumnDef& def = m_trackColumns[i];
        const bool flex = def.width <= 0.0F;
        const float cellW = flex ? flexWidth : def.width;
        ui::FlexProps cellProps{
            .out = &m_tracksHeaderCells[i].root,
            .align = FlexAlign::Center,
            .gap = 2.0F,
            .minWidth = flex ? 90.0F : def.width,
            .maxWidth = cellW,
            .width = cellW,
            .height = 28.0F,
        };
        auto cellRoot = ui::row(cellProps);
        Flex* cellRaw = cellRoot.get();
        cellRaw->addChild(ui::label({
            .out = &m_tracksHeaderCells[i].label,
            .text = trackColumnTitle(def.id),
            .fontSize = Style::fontSizeCaption,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = 1,
            .flexGrow = 1.0F,
        }));
        auto handle = ui::inputArea({
            .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
            .cursorShape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE,
            .hitShape = InputArea::HitShape::Rect,
            .width = 10.0F,
            .height = 28.0F,
            .onMotion = [this, i](const InputArea::PointerData& data) { tracksHeaderMoved(static_cast<int>(i), data.sceneX); },
            .onPress = [this, i](const InputArea::PointerData& data) { tracksHeaderPressed(static_cast<int>(i), true, data.sceneX); },
            .onClick = [this, i](const InputArea::PointerData&) { tracksHeaderClicked(static_cast<int>(i)); },
            .configure = [](InputArea& inputArea) { inputArea.setTabStop(false); },
        });
        handle->addChild(ui::box({
            .width = 2.0F,
            .height = 18.0F,
            .configure = [](Box& box) {
              box.setFill(colorSpecFromRole(ColorRole::OutlineVariant));
              box.setRadius(1.0F);
              box.setPosition(4.0F, 5.0F);
            },
        }));
        cellRaw->addChild(std::move(handle));
        auto cellArea = ui::inputArea({
            .out = &m_tracksHeaderCells[i].area,
            .acceptedButtons = InputArea::buttonMask(BTN_LEFT),
            .cursorShape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER,
            .hitShape = InputArea::HitShape::Rect,
            .width = cellW,
            .height = 28.0F,
            .onMotion = [this, i](const InputArea::PointerData& data) { tracksHeaderMoved(static_cast<int>(i), data.sceneX); },
            .onPress = [this, i](const InputArea::PointerData& data) { tracksHeaderPressed(static_cast<int>(i), false, data.sceneX); },
            .onClick = [this, i](const InputArea::PointerData&) { tracksHeaderClicked(static_cast<int>(i)); },
            .configure = [](InputArea& inputArea) { inputArea.setTabStop(false); },
        });
        cellArea->addChild(std::move(cellRoot));
        columnsRaw->addChild(std::move(cellArea));
      }
      // Trailing reserve matches the row's trailing menu button
      // (32px); track rows no longer carry a Play button.
      header->addChild(ui::box({.width = 32.0F, .height = 36.0F, .configure = clearSpacer}));
      refreshTracksHeaderCells();
      return header;
    };
    // Miller (columns) view for Folders: one list column per folder
    // level; double-clicking a folder pushes/truncates the path,
    // double-clicking a track plays it in that column's folder.
    const auto makeMillerView = [this]() {
      refreshMillerLevels();
      m_millerListViews.fill(nullptr);
      auto row = ui::row({.align = FlexAlign::Stretch, .flexGrow = 1.0F});
      Flex* rowRaw = static_cast<Flex*>(row.get());
      const std::size_t levelCount = std::min(m_millerLevels.size(), m_millerListAdapters.size());
      for (std::size_t i = 0; i < levelCount; ++i) {
        MillerLevel& level = m_millerLevels[i];
        auto* adapter = m_millerListAdapters[i].get();
        adapter->mode = TrackListMode::Folders;
        adapter->folder = &level.filtered;
        adapter->folderTrackCounts = &level.filteredCounts;
        adapter->highlightQuery = m_foldersQuery;
        adapter->currentQueuePos = -1;
        if (i > 0) {
          rowRaw->addChild(ui::separator({.orientation = SeparatorOrientation::VerticalRule}));
        }
        auto column = ui::column({.align = FlexAlign::Stretch, .gap = 6.0F, .paddingH = 8.0F, .flexGrow = 1.0F});
        Flex* columnRaw = static_cast<Flex*>(column.get());
        columnRaw->addChild(ui::label({
            .text = folderDisplayName(level.path),
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 1,
            .textAlign = TextAlign::Start,
        }));
        if (!level.loaded) {
          auto notice = ui::column({.align = FlexAlign::Center, .gap = 6.0F, .paddingV = 24.0F});
          notice->addChild(ui::glyph({
              .glyph = "hourglass-empty",
              .glyphSize = 32.0F,
              .color = colorSpecFromRole(ColorRole::Primary),
          }));
          notice->addChild(ui::label({
              .text = "Loading…",
              .fontSize = Style::fontSizeCaption,
              .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          }));
          columnRaw->addChild(std::move(notice));
        } else if (level.filtered.subfolders.empty() && level.filtered.tracks.empty()) {
          auto notice = ui::column({.align = FlexAlign::Center, .gap = 6.0F, .paddingV = 24.0F});
          notice->addChild(ui::glyph({
              .glyph = "folder-open",
              .glyphSize = 32.0F,
              .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          }));
          notice->addChild(ui::label({
              .text = "Empty",
              .fontSize = Style::fontSizeCaption,
              .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          }));
          columnRaw->addChild(std::move(notice));
        } else {
          columnRaw->addChild(ui::virtualListView({
              .out = &m_millerListViews[i],
              .state = &m_millerScrollStates[i],
              .itemGap = 4.0F,
              .adapter = adapter,
              .flexGrow = 1.0F,
          }));
        }
        rowRaw->addChild(std::move(column));
      }
      return row;
    };
    // Centered empty/loading notice (Luciole-style): large glyph,
    // title, optional detail. Replaces the list area entirely.
    const auto emptyLabel = [&](const char* glyph, const char* title, const char* detail = "") {
      auto notice = ui::column({.align = FlexAlign::Center, .gap = 8.0F, .paddingV = 56.0F, .paddingH = 16.0F});
      if (glyph != nullptr) {
        notice->addChild(ui::glyph({
            .glyph = glyph,
            .glyphSize = 48.0F,
            .color = colorSpecFromRole(ColorRole::Primary),
        }));
      }
      notice->addChild(ui::label({
          .text = title,
          .fontSize = Style::fontSizeBody,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 2,
      }));
      if (detail != nullptr && detail[0] != '\0') {
        notice->addChild(ui::label({
            .text = detail,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .maxLines = 2,
        }));
      }
      return notice;
    };
    // Contextual search: a magnifier icon until expanded (by clicking
    // it or by starting to type — see type-to-focus), then the input +
    // live result count. Visibility toggles in place (no rebuild), so
    // focus and the first keystroke survive; blur with an empty query
    // or Esc collapses back to the icon (setSearchExpanded).
    const auto searchRow = [this](const std::string& query, const char* placeholder,
                                  std::function<void(const std::string&)> onChange) {
      m_activeSearchQuery = &query;
      const bool expanded = m_searchExpanded || !query.empty();
      m_searchExpanded = expanded;
      auto row = ui::row({.align = FlexAlign::Center, .gap = 10.0F, .width = 300.0F});
      // Spacer keeps the collapsed icon at the row's right edge.
      m_searchSpacer = static_cast<Flex*>(row->addChild(ui::flex(FlexDirection::Horizontal, {
          .flexGrow = 1.0F,
          .visible = !expanded,
      })));
      row->addChild(ui::button({
          .out = &m_searchIconButton,
          .glyph = "search",
          .variant = ButtonVariant::Ghost,
          .tooltip = placeholder,
          .minWidth = 36.0F,
          .minHeight = 36.0F,
          .visible = !expanded,
          .onClick = [this] { setSearchExpanded(true); },
          .configure = [](Button& button) { button.setTabStop(false); },
      }));
      row->addChild(ui::input({
          .out = &m_searchInput,
          .value = query,
          .placeholder = placeholder,
          .clearButtonEnabled = true,
          .flexGrow = 1.0F,
          .visible = expanded,
          .onChange = [this, onChange = std::move(onChange)](const std::string& text) {
            onChange(text);
            queueSearchApply();
          },
          .onFocusLoss = [this] {
            m_searchFieldFocused = false;
            if (m_activeSearchQuery != nullptr && m_activeSearchQuery->empty()) {
              setSearchExpanded(false);
            }
          },
          .configure = [this](Input& input) {
            input.setOnFocusGain([this] { m_searchFieldFocused = true; });
          },
      }));
      row->addChild(ui::label({
          .out = &m_searchCountLabel,
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .minWidth = 90.0F,
          .maxLines = 1,
          .visible = expanded,
      }));
      return row;
    };

    switch (m_page) {
    case Page::Albums: {
      const std::string title = m_artistFilter.empty() ? "Albums" : m_artistFilter;
      const std::string subtitle = m_artistFilter.empty()
          ? std::format("{} albums · {} tracks", m_library.albums.size(), m_library.allTracks.size())
          : "Artist library";
      auto header = pageHeader(title, subtitle);
      if (!m_artistFilter.empty()) {
        header->addChild(ghostButton("x", "Clear filter", "Clear the artist filter and show all albums", [this] { goToPage(Page::Albums); }));
      }
      header->addChild(searchRow(m_albumsQuery, "Search albums…",
                                 [this](const std::string& text) { m_albumsQuery = text; }));
      header->addChild(makeViewSwitch(false, m_albumsListView ? 1 : 0, [this](std::size_t index) {
        setAlbumsListView(index == 1);
      }));
      header->addChild(sortButton(Page::Albums, header.get()));
      content->addChild(std::move(header));
      if (m_visibleAlbums.empty()) {
        if (m_library.albums.empty()) {
          content->addChild(emptyLabel("hourglass-empty", "Loading library…"));
        } else if (!m_albumsQuery.empty()) {
          content->addChild(emptyLabel("search", "No results",
                                       std::format("No albums matching \"{}\".", m_albumsQuery).c_str()));
        } else {
          content->addChild(emptyLabel("album", "No albums for this artist"));
        }
      } else if (m_albumsListView) {
        m_listAdapter->mode = TrackListMode::AlbumsList;
        m_listAdapter->highlightQuery = m_albumsQuery;
        m_listAdapter->albums = &m_visibleAlbums;
        m_listAdapter->currentQueuePos = -1;
        content->addChild(makeList(m_albumScrollState));
      } else {
        content->addChild(ui::virtualGridView({
            .out = &m_albumGrid,
            .state = &m_albumScrollState,
            .minCellWidth = gridCellWidth(),
            .cellHeight = gridCellWidth() + 64.0F, // + tile text overhead (kTileOverhead)
            .squareCells = false,
            .columnGap = 14.0F,
            .rowGap = 14.0F,
            .adapter = m_albumAdapter.get(),
            .flexGrow = 1.0F,
        }));
      }
      break;
    }
    case Page::AlbumDetail: {
      const Album* album = findAlbum(m_selectedAlbumKey);
      auto header = ui::row({.align = FlexAlign::Start, .gap = 12.0F});
      header->addChild(ghostButton("chevron-left", "", m_albumOpenedFromArtist ? "Back to the artist page" : "Back to the albums list",
                                   [this] {
                                     m_page = m_albumOpenedFromArtist ? Page::ArtistDetail : Page::Albums;
                                     m_albumOpenedFromArtist = false;
                                     requestRebuild();
                                   }));
      content->addChild(std::move(header));
      if (album == nullptr) {
        content->addChild(emptyLabel("disc", "Album not found"));
        break;
      }
      auto hero = ui::row({.align = FlexAlign::Start, .gap = 20.0F});
      auto artBox = ui::box({
          .styleRadius = Style::radiusLg,
          .width = 148.0F,
          .height = 148.0F,
          .configure = [](Box& box) {
            box.setClipChildren(true);
            box.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
          },
      });
      Box* artBoxRaw = static_cast<Box*>(hero->addChild(std::move(artBox)));
      (void)artBoxRaw;
      // The artwork image is framed directly; the placeholder glyph is kept
      // centered by the fixed 148px box.
      requestArtworkFor(*album);
      const std::string artPath = artPathFor(*album);
      auto artImage = ui::image({
          .fit = ImageFit::Cover,
          .styleRadius = Style::radiusLg,
          .width = 148.0F,
          .height = 148.0F,
          .visible = !artPath.empty(),
          .participatesInLayout = false,
      });
      Image* artImageRaw = static_cast<Image*>(artBoxRaw->addChild(std::move(artImage)));
      if (!artPath.empty() && m_renderer != nullptr) {
        artImageRaw->setSourceFile(*m_renderer, artPath, ImageSourceOptions{.targetSize = 320});
      }
      auto placeholder = ui::glyph({
          .glyph = "music",
          .glyphSize = 44.0F,
          .color = colorSpecFromRole(ColorRole::Primary),
          .visible = artPath.empty(),
          .participatesInLayout = false,
      });
      Glyph* placeholderRaw = static_cast<Glyph*>(artBoxRaw->addChild(std::move(placeholder)));
      placeholderRaw->setPosition(52.0F, 52.0F);

      auto info = ui::column({.align = FlexAlign::Start, .gap = 6.0F, .flexGrow = 1.0F});
      info->addChild(ui::label({
          .text = album->title,
          .fontSize = 22.0F,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 2,
      }));
      info->addChild(ui::label({
          .text = album->artist,
          .fontSize = Style::fontSizeBody,
          .color = colorSpecFromRole(ColorRole::Primary),
          .maxLines = 1,
      }));
      const std::string meta = joinParts(
          {album->year > 0 ? std::to_string(album->year) : std::string{},
           std::format("{} tracks", album->tracks.size()), formatTime(totalDuration(album->tracks))});
      info->addChild(ui::label({
          .text = meta,
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .maxLines = 1,
      }));
      auto actions = ui::row({.gap = 10.0F});
      const std::vector<std::string> uris = urisOf(*album);
      actions->addChild(ui::button({
          .text = "Play",
          .glyph = "player-play-filled",
          .variant = ButtonVariant::Primary,
          .tooltip = "Play this album now, starting from the first track",
          .minHeight = Style::controlHeight,
          .styleRadius = Style::radiusMd,
          .onClick = [this, uris] { clearQueueUndo(); m_worker.playContext(uris, 0); },
      }));
      info->addChild(std::move(actions));
      hero->addChild(std::move(info));
      content->addChild(std::move(hero));

      m_listAdapter->mode = TrackListMode::AlbumTracks;
      m_listAdapter->highlightQuery.clear();
      m_listAdapter->tracks = &album->tracks;
      m_listAdapter->currentQueuePos = -1;
      content->addChild(makeList(m_albumDetailScrollState));
      break;
    }
    case Page::Artists: {
      m_listAdapter->mode = TrackListMode::Artists;
      m_listAdapter->highlightQuery = m_artistsQuery;
      m_listAdapter->artists = &m_visibleArtists;
      auto header = pageHeader("Artists", std::format("{} artists", m_artists.size()));
      header->addChild(searchRow(m_artistsQuery, "Search artists…",
                                 [this](const std::string& text) { m_artistsQuery = text; }));
      header->addChild(makeViewSwitch(false, m_artistsGridView ? 0 : 1, [this](std::size_t index) {
        setPageGridView(Page::Artists, index == 0);
      }));
      header->addChild(sortButton(Page::Artists, header.get()));
      content->addChild(std::move(header));
      if (m_artists.empty()) {
        content->addChild(emptyLabel("hourglass-empty", "Loading library…"));
      } else if (m_visibleArtists.empty()) {
        content->addChild(emptyLabel("search", "No results", std::format("No artists matching \"{}\".", m_artistsQuery).c_str()));
      } else if (m_artistsGridView) {
        m_entityGridAdapter->mode = EntityGridMode::Artists;
        m_entityGridAdapter->highlightQuery = m_artistsQuery;
        m_entityGridAdapter->artists = &m_visibleArtists;
        content->addChild(makeEntityGrid(m_artistsGridScrollState));
      } else {
        content->addChild(makeList(m_listScrollState));
      }
      break;
    }
    case Page::Tracks: {
      m_listAdapter->mode = TrackListMode::Tracks;
      m_listAdapter->highlightQuery = m_tracksQuery;
      m_listAdapter->tracks = &m_visibleTracks;
      m_listAdapter->currentQueuePos = -1;
      auto header = pageHeader("Tracks", std::format("{} tracks", m_library.allTracks.size()));
      header->addChild(searchRow(m_tracksQuery, "Search tracks…",
                                 [this](const std::string& text) { m_tracksQuery = text; }));
      header->addChild(sortButton(Page::Tracks, header.get()));
      {
        const std::vector<Track>& playTracks = m_visibleTracks;
        std::vector<std::string> playUris;
        playUris.reserve(playTracks.size());
        for (const Track& track : playTracks) {
          playUris.push_back(track.uri);
        }
        header->addChild(ui::button({
            .text = "Play",
            .glyph = "player-play-filled",
            .enabled = !playUris.empty(),
            .variant = ButtonVariant::Primary,
            .tooltip = m_tracksQuery.empty() ? "Play the entire library"
                                             : "Play the filtered tracks",
            .minHeight = Style::controlHeightSm,
            .styleRadius = Style::radiusMd,
            .onClick = [this, uris = std::move(playUris)] {
              if (!uris.empty()) {
                clearQueueUndo();
                m_worker.playContext(uris, 0);
              }
            },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
      }
      content->addChild(std::move(header));
      if (m_library.allTracks.empty()) {
        content->addChild(emptyLabel("hourglass-empty", "Loading library…"));
      } else if (m_visibleTracks.empty()) {
        content->addChild(emptyLabel("search", "No results", std::format("No tracks matching \"{}\".", m_tracksQuery).c_str()));
      } else {
        content->addChild(makeTracksHeader());
        content->addChild(makeList(m_listScrollState));
      }
      break;
    }
    case Page::Folders: {
      m_listAdapter->mode = TrackListMode::Folders;
      m_listAdapter->highlightQuery = m_foldersQuery;
      m_listAdapter->folder = &m_filteredFolderListing;
      m_listAdapter->folderTrackCounts = &m_filteredFolderCounts;
      m_listAdapter->currentQueuePos = -1;
      auto header = ui::row({.align = FlexAlign::Center, .gap = 12.0F});
      auto upButton = ghostButton("arrow-up", "Up", "Go to the parent folder", [this] { navigateUpFolder(); });
      upButton->setEnabled(!m_folderPath.empty());
      header->addChild(std::move(upButton));
      auto texts = ui::column({.align = FlexAlign::Start, .gap = 2.0F, .flexGrow = 1.0F});
      texts->addChild(ui::label({
          .text = m_folderPath.empty() ? "Folders" : folderDisplayName(m_folderPath),
          .fontSize = Style::fontSizeHeader,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 1,
      }));
      texts->addChild(ui::label({
          .text = m_folderLoaded ? std::format("{} folders · {} tracks here", m_folderListing.subfolders.size(),
                                               m_folderListing.tracks.size())
                                 : (!m_folderError.empty() ? m_folderError
                                                            : (!m_folderPath.empty() ? m_folderPath : "Loading…")),
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .maxLines = 1,
      }));
      header->addChild(std::move(texts));
      header->addChild(searchRow(m_foldersQuery, "Search in folder…",
                                 [this](const std::string& text) { m_foldersQuery = text; }));
      header->addChild(makeViewSwitch(true, static_cast<std::size_t>(m_foldersViewMode), [this](std::size_t index) {
        setFoldersViewMode(static_cast<int>(index));
      }));
      header->addChild(sortButton(Page::Folders, header.get()));
      header->addChild(ui::button({
          .text = "Play",
          .glyph = "player-play-filled",
          .enabled = m_folderLoaded,
          .variant = ButtonVariant::Primary,
          .tooltip = "Play all tracks in this folder now",
          .minHeight = Style::controlHeightSm,
          .styleRadius = Style::radiusMd,
          .onClick = [this] { clearQueueUndo(); m_worker.playFolder(m_folderPath); },
      }));
      content->addChild(std::move(header));
      if (m_foldersViewMode == 2) {
        content->addChild(makeMillerView());
      } else if (!m_folderLoaded) {
        content->addChild(m_folderError.empty()
                              ? emptyLabel("hourglass-empty", "Loading folder…")
                              : emptyLabel("alert-triangle", "Could not load folder", m_folderError.c_str()));
      } else if (m_filteredFolderListing.subfolders.empty() && m_filteredFolderListing.tracks.empty()) {
        content->addChild(!m_foldersQuery.empty()
                              ? emptyLabel("search", "No results",
                                           std::format("Nothing in this folder matching \"{}\".", m_foldersQuery).c_str())
                              : emptyLabel("folder-open", "This folder is empty"));
      } else if (m_foldersViewMode == 0) {
        m_entityGridAdapter->mode = EntityGridMode::Folders;
        m_entityGridAdapter->highlightQuery = m_foldersQuery;
        m_entityGridAdapter->folder = &m_filteredFolderListing;
        m_entityGridAdapter->folderTrackCounts = &m_filteredFolderCounts;
        content->addChild(makeEntityGrid(m_foldersGridScrollState));
      } else {
        content->addChild(makeList(m_detailScrollState));
      }
      break;
    }
    case Page::ArtistDetail: {
      auto header = ui::row({.align = FlexAlign::Center, .gap = 12.0F});
      header->addChild(ghostButton("chevron-left", "", "Back to the artists list", [this] {
        m_page = Page::Artists;
        requestRebuild();
      }));
      auto avatar = ui::box({
          .styleRadius = Style::radiusLg,
          .width = 56.0F,
          .height = 56.0F,
          .configure = [](Box& box) {
            box.setClipChildren(true);
            box.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
          },
      });
      Box* avatarRaw = static_cast<Box*>(header->addChild(std::move(avatar)));
      auto avatarGlyph = ui::glyph({
          .glyph = "microphone",
          .glyphSize = 26.0F,
          .color = colorSpecFromRole(ColorRole::Primary),
          .participatesInLayout = false,
      });
      Glyph* avatarGlyphRaw = static_cast<Glyph*>(avatarRaw->addChild(std::move(avatarGlyph)));
      avatarGlyphRaw->setPosition(15.0F, 15.0F);
      requestArtistArtwork(m_selectedArtist);
      const std::string artistArtPath = artPathForArtist(m_selectedArtist);
      auto avatarImage = ui::image({
          .fit = ImageFit::Cover,
          .styleRadius = Style::radiusLg,
          .width = 56.0F,
          .height = 56.0F,
          .visible = !artistArtPath.empty(),
          .participatesInLayout = false,
      });
      Image* avatarImageRaw = static_cast<Image*>(avatarRaw->addChild(std::move(avatarImage)));
      if (!artistArtPath.empty() && m_renderer != nullptr) {
        avatarImageRaw->setSourceFile(*m_renderer, artistArtPath, ImageSourceOptions{.targetSize = 160});
      }
      avatarGlyphRaw->setVisible(artistArtPath.empty());

      auto texts = ui::column({.align = FlexAlign::Start, .gap = 2.0F, .flexGrow = 1.0F});
      texts->addChild(ui::label({
          .text = m_selectedArtist.empty() ? "Artist" : m_selectedArtist,
          .fontSize = Style::fontSizeHeader,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 1,
      }));
      texts->addChild(ui::label({
          .text = std::format("{} albums · {} tracks", m_artistAlbums.size(), m_artistTracks.size()),
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .maxLines = 1,
      }));
      header->addChild(std::move(texts));

      std::vector<std::string> artistUris;
      artistUris.reserve(m_artistTracks.size());
      for (const auto& track : m_artistTracks) {
        artistUris.push_back(track.uri);
      }
      header->addChild(ui::button({
          .text = "Play",
          .glyph = "player-play-filled",
          .enabled = !m_artistTracks.empty(),
          .variant = ButtonVariant::Primary,
          .tooltip = "Play all tracks by this artist now",
          .minHeight = Style::controlHeightSm,
          .styleRadius = Style::radiusMd,
          .onClick = [this, uris = artistUris] { clearQueueUndo(); m_worker.playContext(uris, 0); },
      }));
      content->addChild(std::move(header));

      if (m_artistAlbums.empty() && m_artistTracks.empty()) {
        content->addChild(emptyLabel("hourglass-empty", "Loading library…"));
        break;
      }

      // Tracks grouped by album into bordered cards: each album's
      // header row (cover, bold title, year/count, its own Play and
      // collapse chevron) sits on top of its indented track list, so
      // the album -> tracks hierarchy reads at a glance. Rows are the
      // same TrackRow widgets/callbacks the adapter used; only the
      // container layout is new. Clicking a header opens the album.
      auto artistScroll = ui::scrollView({.state = &m_artistScrollState, .flexGrow = 1.0F});
      // Explicit content width (window minus rail and page padding) so
      // the album cards span the viewport instead of shrink-wrapping
      // to their widest row.
      const float artistContentWidth = std::max(200.0F, w - m_sidebarWidth - 40.0F);
      Flex* sections = static_cast<Flex*>(artistScroll->content()->addChild(ui::column({
          .align = FlexAlign::Stretch,
          .gap = 14.0F,
          .width = artistContentWidth,
      })));
      content->addChild(std::move(artistScroll));

      // All manual rows of this page, for single-click selection
      // (wrappers capture it by shared_ptr so it outlives buildScene
      // exactly as long as the wrappers do).
      auto artistRows = std::make_shared<std::vector<TrackRow*>>();
      const auto makeRow = [this, &artistRows](const std::function<void(TrackRow&)>& configure) {
        auto row = std::make_unique<TrackRow>();
        artistRows->push_back(row.get());
        row->m_onPlay = m_listAdapter->onPlayTrack;
        row->m_onPlayArtist = m_listAdapter->onPlayArtist;
        row->m_onPlayAlbum = m_listAdapter->onPlayAlbumUris;
        row->m_onToggleAlbum = m_listAdapter->onToggleAlbum;
        row->m_onPlayQueuePos = m_listAdapter->onPlayQueuePos;
        row->m_onDelete = m_listAdapter->onDeleteQueuePos;
        row->m_onMove = m_listAdapter->onMoveQueuePos;
        row->setShowQueueButtons(false, -1, 0);
        row->setShowExtra(false);
        row->setShowMenu(false);
        configure(*row);
        return row;
      };
      // VirtualListView slots gave rows hover state via a wrapping
      // InputArea; manual container rows need the same: wrap each row
      // in a hover area sized to the row (measured first), driving
      // setStateColors on enter/leave. Header wrappers also activate
      // (open the album) on click, like list activation did.
      const auto wrapHoveredRow = [this, artistContentWidth, artistRows](std::unique_ptr<TrackRow> row, float indent,
                                         const std::function<void()>& onActivate, bool hoverVisual = true,
                                         bool current = false) {
        TrackRow* rowRaw = row.get();
        rowRaw->setCurrentPlaying(m_playback.state == PlayState::Play);
        rowRaw->setStateColors(current, false);
        float rowW = artistContentWidth - 12.0F - indent;
        float rowH = 54.0F;
        if (m_renderer != nullptr) {
          const LayoutSize natural = row->measure(*m_renderer, LayoutConstraints::unconstrained());
          rowH = natural.height;
          row->setSize(rowW, rowH);
        }
        auto area = ui::inputArea({
            .acceptedButtons = InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}),
            .cursorShape = WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER,
            .hitShape = InputArea::HitShape::Rect,
            .width = rowW,
            .height = rowH,
            .onEnter = [rowRaw, hoverVisual](const InputArea::PointerData&) {
              if (hoverVisual) {
                rowRaw->setHovered(true);
              }
            },
            .onLeave = [rowRaw, hoverVisual]() {
              if (hoverVisual) {
                rowRaw->setHovered(false);
              }
            },
            .onClick = [rowRaw, artistRows, onActivate](const InputArea::PointerData& data) {
              // Single click selects (highlights) this row; the
              // activate lambda holds the double-click gate.
              for (TrackRow* other : *artistRows) {
                if (other != rowRaw) {
                  other->setSelected(false);
                }
              }
              rowRaw->setSelected(true);
              if (data.button == BTN_RIGHT) {
                if (rowRaw->m_onShowMenu) {
                  rowRaw->m_onShowMenu(rowRaw, data.localX, data.localY);
                }
                return;
              }
              if (onActivate) {
                onActivate();
              }
            },
            .configure = [](InputArea& inputArea) { inputArea.setTabStop(false); },
        });
        area->addChild(std::move(row));
        return area;
      };
      const auto bindRowArtwork = [this](TrackRow& row, const Track& track) {
        if (m_renderer == nullptr) {
          return;
        }
        std::string artPath;
        if (m_listAdapter->artPathForTrack) {
          artPath = m_listAdapter->artPathForTrack(track);
        }
        if (artPath.empty() && m_listAdapter->onNeedsArtworkForTrack) {
          m_listAdapter->onNeedsArtworkForTrack(track);
        }
        row.bindArtwork(*m_renderer, artPath);
      };

      const Track* nowTrack = nullptr;
      if (m_playback.current.has_value()) {
        nowTrack = &*m_playback.current;
      } else if (m_playback.songPos >= 0 && m_playback.songPos < static_cast<int>(m_playback.queue.size())) {
        nowTrack = &m_playback.queue[static_cast<std::size_t>(m_playback.songPos)];
      }
      const bool nowPlaying = m_playback.state == PlayState::Play;
      const auto albumIsCurrent = [nowTrack](const Album* album) {
        if (nowTrack == nullptr || album == nullptr) {
          return false;
        }
        for (const Track& track : album->tracks) {
          if (track.uri == nowTrack->uri) {
            return true;
          }
        }
        return false;
      };

      Flex* currentTracks = nullptr;
      for (const ArtistGroupedItem& item : m_artistGroupedItems) {
        if (item.isHeader && item.album != nullptr) {
          auto container = ui::column({
              .align = FlexAlign::Stretch,
              .gap = 4.0F,
              .paddingV = 8.0F,
              .paddingH = 6.0F,
              .fill = colorSpecFromRole(ColorRole::SurfaceContainerLow),
              .styleRadius = Style::radiusMd,
              .border = colorSpecFromRole(ColorRole::OutlineVariant),
              .fillWidth = true,
          });
          Flex* containerRaw = container.get();
          auto headerRow = makeRow([&](TrackRow& row) {
            row.m_albumHeaderUris = item.albumUris;
            row.m_headerAlbumKey = item.album->key;
            row.setExtraCollapsed(item.collapsed);
            row.setShowExtra(true);
            row.bindText("",
                         item.album->title,
                         joinParts({item.album->year > 0 ? std::to_string(item.album->year) : std::string{},
                                    std::format("{} Song{}", item.albumUris.size(),
                                                item.albumUris.size() == 1 ? "" : "s")}),
                         "",
                         "");
            row.setTitleBold(true);
            row.setShowMenu(true);
            row.m_onShowMenu = [this, album = item.album](Node* anchor, float offX, float offY) {
              if (m_listAdapter->onShowAlbumMenu) {
                m_listAdapter->onShowAlbumMenu(album, anchor, offX, offY);
              }
            };
            row.showLeadGlyph(nullptr);
            row.showArtwork(true);
            bindRowArtwork(row, item.track);
            row.setShowPlay(!(albumIsCurrent(item.album) && nowPlaying));
          });
          containerRaw->addChild(wrapHoveredRow(std::move(headerRow),
                                                0.0F,
                                                [this, albumKey = item.album->key]() {
                                                  if (!activationAllowed("album:" + albumKey)) {
                                                    return;
                                                  }
                                                  if (m_listAdapter->onOpenAlbum) {
                                                    m_listAdapter->onOpenAlbum(albumKey, true);
                                                  }
                                                },
                                                false, albumIsCurrent(item.album)));
          if (!item.collapsed) {
            auto tracksColumn = ui::column({
                .align = FlexAlign::Stretch,
                .gap = 2.0F,
                .configure = [](Flex& flex) { flex.setPadding(0.0F, 8.0F, 0.0F, 28.0F); },
            });
            currentTracks = static_cast<Flex*>(containerRaw->addChild(std::move(tracksColumn)));
          } else {
            currentTracks = nullptr;
          }
          sections->addChild(std::move(container));
        } else if (currentTracks != nullptr) {
          auto trackRow = makeRow([&](TrackRow& row) {
            row.bindTrack(item.track, -1);
            const std::string indexText = item.track.trackNumber > 0 ? std::to_string(item.track.trackNumber) : "";
            row.bindText(indexText,
                         item.track.displayTitle(),
                         joinParts({item.track.displayArtist(), item.track.album}),
                         formatTime(item.track.durationSeconds),
                         "");
            row.showLeadGlyph(nullptr);
            row.showArtwork(true);
            bindRowArtwork(row, item.track);
            row.setShowPlay(false);
            row.setShowMenu(true);
            row.m_onShowMenu = [this, track = item.track](Node* anchor, float offX, float offY) {
              if (m_listAdapter->onShowTrackMenu) {
                m_listAdapter->onShowTrackMenu(track, -1, anchor, offX, offY);
              }
            };
          });
          currentTracks->addChild(wrapHoveredRow(std::move(trackRow), 36.0F, [this, track = item.track]() {
            if (!activationAllowed("track:" + track.uri)) {
              return;
            }
            if (m_listAdapter->onPlayTrack) {
              m_listAdapter->onPlayTrack(track, -1);
            }
          }, true, nowTrack != nullptr && item.track.uri == nowTrack->uri));
        }
      }
      break;
    }
    case Page::Playlists: {
      m_listAdapter->mode = TrackListMode::Playlists;
      m_listAdapter->highlightQuery = m_playlistsQuery;
      m_listAdapter->playlists = &m_visiblePlaylists;
      auto header = pageHeader("Playlists", std::format("{} playlists (experimental)", m_library.playlists.size()));
      header->addChild(searchRow(m_playlistsQuery, "Search playlists…",
                                 [this](const std::string& text) { m_playlistsQuery = text; }));
      header->addChild(makeViewSwitch(false, m_playlistsGridView ? 0 : 1, [this](std::size_t index) {
        setPageGridView(Page::Playlists, index == 0);
      }));
      header->addChild(sortButton(Page::Playlists, header.get()));
      content->addChild(std::move(header));
      if (m_library.playlists.empty()) {
        content->addChild(emptyLabel("playlist", "No playlists on the server"));
      } else if (m_visiblePlaylists.empty()) {
        content->addChild(emptyLabel("search", "No results", std::format("No playlists matching \"{}\".", m_playlistsQuery).c_str()));
      } else if (m_playlistsGridView) {
        m_entityGridAdapter->mode = EntityGridMode::Playlists;
        m_entityGridAdapter->highlightQuery = m_playlistsQuery;
        m_entityGridAdapter->playlists = &m_visiblePlaylists;
        content->addChild(makeEntityGrid(m_playlistsGridScrollState));
      } else {
        content->addChild(makeList(m_listScrollState));
      }
      break;
    }
    case Page::PlaylistDetail: {
      auto header = ui::row({.align = FlexAlign::Center, .gap = 12.0F});
      header->addChild(ghostButton("chevron-left", "", "Back to the playlists list", [this] {
        m_page = Page::Playlists;
        requestRebuild();
      }));
      auto texts = ui::column({.align = FlexAlign::Start, .gap = 2.0F, .flexGrow = 1.0F});
      texts->addChild(ui::label({
          .text = m_selectedPlaylist,
          .fontSize = Style::fontSizeHeader,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 1,
      }));
      texts->addChild(ui::label({
          .text = m_playlistTracksLoaded ? std::format("{} tracks", m_playlistTracks.size()) : "Loading…",
          .fontSize = Style::fontSizeCaption,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .maxLines = 1,
      }));
      header->addChild(std::move(texts));
      header->addChild(ui::button({
          .text = "Play",
          .glyph = "player-play-filled",
          .variant = ButtonVariant::Primary,
          .tooltip = "Play this playlist now",
          .minHeight = Style::controlHeightSm,
          .styleRadius = Style::radiusMd,
          .onClick = [this] { clearQueueUndo(); m_worker.playPlaylist(m_selectedPlaylist); },
      }));
      content->addChild(std::move(header));
      if (!m_playlistTracksLoaded) {
        content->addChild(emptyLabel("hourglass-empty", "Loading playlist…"));
      } else if (m_playlistTracks.empty()) {
        content->addChild(emptyLabel("playlist", "This playlist is empty"));
      } else {
        m_listAdapter->mode = TrackListMode::PlaylistTracks;
        m_listAdapter->highlightQuery.clear();
        m_listAdapter->tracks = &m_playlistTracks;
        m_listAdapter->currentQueuePos = -1;
        content->addChild(makeList(m_detailScrollState));
      }
      break;
    }
    case Page::Queue: {
      rebuildVisibleQueue();
      m_listAdapter->mode = TrackListMode::Queue;
      m_listAdapter->highlightQuery = m_queueQuery;
      // The adapter always reads the visible copy (full queue when
      // unfiltered); filtered rows map back via Track::pos.
      m_listAdapter->tracks = &m_visibleQueue;
      m_listAdapter->queueFiltered = !m_queueQuery.empty();
      m_listAdapter->currentQueuePos = m_playback.songPos;
      m_listAdapter->currentIsPlaying = m_playback.state == PlayState::Play;
      double totalSeconds = 0.0;
      for (const auto& track : m_playback.queue) {
        if (track.durationSeconds > 0.0) {
          totalSeconds += track.durationSeconds;
        }
      }
      std::string subtitle = std::format("{} tracks", m_playback.queue.size());
      if (totalSeconds > 0.0) {
        const long long total = static_cast<long long>(totalSeconds);
        const long long hours = total / 3600;
        const long long minutes = (total % 3600) / 60;
        const std::string duration =
            hours > 0 ? std::format("{}h {:02}m", hours, minutes) : formatTime(totalSeconds);
        subtitle = std::format("{} tracks · {}", m_playback.queue.size(), duration);
      }
      auto header = pageHeader("Queue", subtitle);
      header->addChild(searchRow(m_queueQuery, "Find in queue…",
                                 [this](const std::string& text) { m_queueQuery = text; }));
      header->addChild(ui::button({
          .glyph = "crosshair",
          .enabled = m_playback.songPos >= 0,
          .variant = ButtonVariant::Ghost,
          .tooltip = "Jump to the currently playing track",
          .minWidth = 36.0F,
          .minHeight = 36.0F,
          .styleRadius = Style::radiusMd,
          .onClick = [this] { jumpToCurrentQueueTrack(); },
          .configure = [](Button& button) { button.setTabStop(false); },
      }));
      // Two-step guard: clearing also stops playback, so the first
      // click only arms the button for a few seconds.
      const bool clearArmed = m_clearArmed && std::chrono::steady_clock::now() < m_clearArmDeadline;
      header->addChild(ui::button({
          .text = clearArmed ? "Click again to clear" : "Clear",
          .glyph = "trash",
          .variant = ButtonVariant::Destructive,
          .tooltip = clearArmed ? "Click again to remove every queued track and stop playback"
                                : "Clear the queue — remove every queued track",
          .minHeight = Style::controlHeightSm,
          .styleRadius = Style::radiusMd,
          .onClick = [this] {
            if (m_clearArmed && std::chrono::steady_clock::now() < m_clearArmDeadline) {
              m_clearArmed = false;
              clearQueue();
            } else {
              m_clearArmed = true;
              m_clearArmDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
              requestRebuild();
            }
          },
      }));
      content->addChild(std::move(header));
      if (m_playback.queue.empty()) {
        content->addChild(emptyLabel("playlist", "Queue is empty", "Add tracks from the library."));
      } else if (m_visibleQueue.empty()) {
        content->addChild(emptyLabel("search", "No results",
                                     std::format("No tracks matching \"{}\".", m_queueQuery).c_str()));
      } else {
        // Native-style drop-line overlay over the virtualized list: the
        // lib's indicator widget, positioned by the adapter from bound
        // row geometry during grip drags (Luciole sidebar pattern).
        auto queueWrap = ui::flex(FlexDirection::Vertical, {.flexGrow = 1.0F});
        Flex* wrapRaw = queueWrap.get();
        wrapRaw->addChild(makeList(m_listScrollState));
        Box* indicatorPtr = nullptr;
        wrapRaw->addChild(makeListDropIndicator(1.0F, &indicatorPtr));
        m_listAdapter->queueDropIndicator = indicatorPtr;
        m_listAdapter->queueDropContainer = wrapRaw;
        content->addChild(std::move(queueWrap));
      }
      break;
    }
    case Page::NowPlaying: {
      // Track details view: artwork left, metadata right. Playback
      // controls live exclusively in the persistent bar below.
      const auto currentTrack = [this]() -> std::optional<Track> {
        if (m_npOverrideTrack.has_value()) {
          return *m_npOverrideTrack;
        }
        if (m_playback.current.has_value()) {
          return *m_playback.current;
        }
        if (m_playback.songPos >= 0 && m_playback.songPos < static_cast<int>(m_playback.queue.size())) {
          return m_playback.queue[static_cast<std::size_t>(m_playback.songPos)];
        }
        return std::nullopt;
      };
      auto header = ui::row({.align = FlexAlign::Start, .gap = 12.0F});
      header->addChild(ghostButton("chevron-left", "", "Close track details and go back", [this] { closeNowPlayingView(); }));
      content->addChild(std::move(header));

      const auto current = currentTrack();
      if (!current.has_value()) {
        m_npUri.clear();
        content->addChild(emptyLabel("music", "Nothing playing"));
        break;
      }
      m_npUri = current->uri;

      const bool wide = w >= 760.0F;
      const float artSize = std::min({wide ? w * 0.38F : w * 0.55F, h * 0.62F, 520.0F});
      std::unique_ptr<Flex> hero = wide ? ui::row({.align = FlexAlign::Start, .gap = 24.0F})
                                        : ui::column({.align = FlexAlign::Start, .gap = 20.0F});
      auto artBox = ui::box({
          .styleRadius = Style::radiusLg,
          .width = artSize,
          .height = artSize,
          .configure = [](Box& box) {
            box.setClipChildren(true);
            box.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
          },
      });
      Box* artBoxRaw = static_cast<Box*>(hero->addChild(std::move(artBox)));
      auto npImage = ui::image({
          .out = &m_npArtwork,
          .fit = ImageFit::Cover,
          .styleRadius = Style::radiusLg,
          .visible = false,
          .participatesInLayout = false,
      });
      Image* npImageRaw = static_cast<Image*>(artBoxRaw->addChild(std::move(npImage)));
      npImageRaw->setFrameSize(artSize, artSize);
      auto npGlyph = ui::glyph({
          .out = &m_npArtPlaceholder,
          .glyph = "music",
          .glyphSize = 72.0F,
          .color = colorSpecFromRole(ColorRole::Primary),
          .participatesInLayout = false,
      });
      Glyph* npGlyphRaw = static_cast<Glyph*>(artBoxRaw->addChild(std::move(npGlyph)));
      const float glyphOffset = std::max(0.0F, (artSize - 72.0F) * 0.5F);
      npGlyphRaw->setPosition(glyphOffset, glyphOffset);

      const auto metaRow = [](const char* name, const std::string& value) {
        auto row = ui::row({.align = FlexAlign::Start, .gap = 20.0F});
        auto nameCell = ui::box({.width = 190.0F});
        nameCell->addChild(ui::label({
            .text = name,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
        }));
        row->addChild(std::move(nameCell));
        row->addChild(ui::label({
            .text = value,
            .fontSize = Style::fontSizeBody,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 2,
            .flexGrow = 1.0F,
        }));
        return row;
      };
      const auto linkRow = [](const char* name, const std::string& value, const char* tooltip,
                              std::function<void()> onClick) {
        auto row = ui::row({.align = FlexAlign::Center, .gap = 20.0F});
        auto nameCell = ui::box({.width = 190.0F});
        nameCell->addChild(ui::label({
            .text = name,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
        }));
        row->addChild(std::move(nameCell));
        row->addChild(ui::button({
            .text = value,
            .fontSize = Style::fontSizeBody,
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .tooltip = tooltip,
            .minHeight = 28.0F,
            .paddingH = 6.0F,
            .flexGrow = 1.0F,
            .onClick = std::move(onClick),
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        return row;
      };
      const auto sectionHeading = [](const char* text) {
        return ui::label({
            .text = text,
            .fontSize = Style::fontSizeCaption,
            .fontWeight = FontWeight::Bold,
            .color = colorSpecFromRole(ColorRole::Primary),
            .maxLines = 1,
        });
      };

      auto info = ui::column({
          .align = FlexAlign::Stretch,
          .gap = 18.0F,
          .minWidth = 280.0F,
          .flexGrow = 1.0F,
      });

      auto trackInfo = ui::column({.align = FlexAlign::Stretch, .gap = 8.0F});
      trackInfo->addChild(sectionHeading("TRACK INFORMATION"));
      if (!current->displayTitle().empty()) {
        trackInfo->addChild(metaRow("Title", current->displayTitle()));
      }
      const bool showAlbumArtist = !current->albumArtist.empty() && !current->artist.empty() &&
          current->albumArtist != current->artist;
      const std::string artistValue = showAlbumArtist ? current->artist : current->displayArtist();
      if (!artistValue.empty()) {
        trackInfo->addChild(linkRow("Artist", artistValue, "Open the artist page for this track", [this, currentTrack] {
          if (const auto track = currentTrack()) {
            openArtist(track->displayArtist());
          }
        }));
      }
      if (!current->album.empty()) {
        trackInfo->addChild(linkRow("Album", current->album, "Open the album page for this track", [this, currentTrack] {
          if (const auto track = currentTrack()) {
            m_selectedAlbumKey = albumKeyForTrack(*track);
            m_albumOpenedFromArtist = false;
            m_albumDetailScrollState = ScrollViewState{};
            m_page = Page::AlbumDetail;
            requestRebuild();
          }
        }));
      }
      if (showAlbumArtist) {
        trackInfo->addChild(metaRow("Album Artist", current->albumArtist));
      }
      if (!current->genre.empty()) {
        trackInfo->addChild(metaRow("Genre", current->genre));
      }
      if (const int year = parseYear(current->date); year > 0) {
        trackInfo->addChild(metaRow("Release Year", std::to_string(year)));
      }
      if (current->trackNumber > 0) {
        trackInfo->addChild(metaRow("Track Number", std::to_string(current->trackNumber)));
      }
      if (current->discNumber > 0) {
        trackInfo->addChild(metaRow("Disc Number", std::to_string(current->discNumber)));
      }
      if (!current->composer.empty()) {
        trackInfo->addChild(metaRow("Composer", current->composer));
      }
      info->addChild(std::move(trackInfo));

      std::vector<std::pair<const char*, std::string>> fileRows;
      const std::string fileName = fileNameOfUri(current->uri);
      if (!fileName.empty()) {
        fileRows.emplace_back("Filename", fileName);
        const std::size_t dot = fileName.find_last_of('.');
        if (dot != std::string::npos && dot + 1 < fileName.size() && fileName.size() - dot <= 6) {
          std::string ext = fileName.substr(dot + 1);
          for (auto& c : ext) {
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
          }
          fileRows.emplace_back("Format", ext);
        }
      }
      if (current->durationSeconds > 0.0) {
        fileRows.emplace_back("Duration", formatTime(current->durationSeconds));
      }
      if (const auto audio = parseAudioFormat(m_playback.audioFormat); audio.has_value()) {
        if (audio->rate > 0) {
          fileRows.emplace_back("Sample Rate", std::format("{:.1f} kHz", static_cast<double>(audio->rate) / 1000.0));
        }
        if (audio->bits > 0) {
          fileRows.emplace_back("Bit Depth", std::format("{} bit", audio->bits));
        }
        if (audio->channels == 1) {
          fileRows.emplace_back("Channels", "Mono");
        } else if (audio->channels == 2) {
          fileRows.emplace_back("Channels", "Stereo");
        } else if (audio->channels > 2) {
          fileRows.emplace_back("Channels", std::format("{} channels", audio->channels));
        }
      }
      if (const auto size = fileSizeOfTrack(*current); size.has_value()) {
        fileRows.emplace_back("File Size", formatFileSize(*size));
      }
      if (!fileRows.empty()) {
        auto fileDetails = ui::column({.align = FlexAlign::Stretch, .gap = 8.0F});
        fileDetails->addChild(sectionHeading("FILE DETAILS"));
        for (const auto& [name, value] : fileRows) {
          fileDetails->addChild(metaRow(name, value));
        }
        info->addChild(ui::separator({.orientation = SeparatorOrientation::HorizontalRule}));
        info->addChild(std::move(fileDetails));
      }

      hero->addChild(std::move(info));
      content->addChild(std::move(hero));
      break;
    }
    case Page::Settings: {
      // Settings is a modal dialog (see overlay below); this page is
      // never entered — goToPage(Page::Settings) opens the dialog.
      break;
    }
    }

    body->addChild(std::move(content));
    main->addChild(std::move(body));

    if (m_playbackBarWidget != nullptr) {
      m_playbackBarNode = static_cast<Node*>(main->addChild(std::move(m_playbackBarWidget)));
    } else {
        // Playback bar: three zones (track info / transport+progress /
        // secondary controls). Left and right zones flex equally so the
        // center group stays centered relative to the whole bar.
        auto playbackWrap = ui::column({.align = FlexAlign::Stretch, .gap = 0.0F});
        playbackWrap->addChild(ui::separator({.orientation = SeparatorOrientation::HorizontalRule}));
        auto bar = ui::row({
            .align = FlexAlign::Center,
            .gap = 16.0F,
            .paddingV = 12.0F,
            .paddingH = 16.0F,
            .fill = colorSpecFromRole(ColorRole::SurfaceContainerLow),
            .height = 88.0F,
        });

        const auto barCurrentTrack = [this]() -> std::optional<Track> {
          if (m_playback.current.has_value()) {
            return *m_playback.current;
          }
          if (m_playback.songPos >= 0 && m_playback.songPos < static_cast<int>(m_playback.queue.size())) {
            return m_playback.queue[static_cast<std::size_t>(m_playback.songPos)];
          }
          return std::nullopt;
        };

        // Left zone: clickable artwork + title + navigable artist/album.
        auto leftZone = ui::row({.align = FlexAlign::Center, .gap = 12.0F, .flexGrow = 1.0F});
        auto artButton = ui::button({
            .variant = ButtonVariant::Ghost,
            .tooltip = "Track details — show details of the currently playing track",
            .minWidth = 56.0F,
            .minHeight = 56.0F,
            .padding = 0.0F,
            .styleRadius = Style::radiusMd,
            .width = 56.0F,
            .height = 56.0F,
            .onClick = [this] { toggleNowPlayingView(); },
            .configure = [](Button& button) {
              button.setTabStop(false);
              button.setClipChildren(true);
            },
        });
        Button* artButtonRaw = static_cast<Button*>(leftZone->addChild(std::move(artButton)));
        auto nowImage = ui::image({
            .out = &m_nowArtwork,
            .fit = ImageFit::Cover,
            .styleRadius = Style::radiusMd,
            .visible = false,
            .participatesInLayout = false,
        });
        Image* nowImageRaw = static_cast<Image*>(artButtonRaw->addChild(std::move(nowImage)));
        nowImageRaw->setFrameSize(56.0F, 56.0F);
        auto nowGlyph = ui::glyph({
            .out = &m_nowArtworkPlaceholder,
            .glyph = "music",
            .glyphSize = 24.0F,
            .color = colorSpecFromRole(ColorRole::Primary),
            .participatesInLayout = false,
        });
        Glyph* nowGlyphRaw = static_cast<Glyph*>(artButtonRaw->addChild(std::move(nowGlyph)));
        nowGlyphRaw->setPosition(16.0F, 16.0F);

        auto nowInfo = ui::column({
            .align = FlexAlign::Start,
            .gap = 2.0F,
            .maxWidth = 300.0F,
            .flexGrow = 1.0F,
        });
        nowInfo->addChild(ui::label({
            .out = &m_nowTitle,
            .text = barCurrentTrack().has_value() ? barCurrentTrack()->displayTitle() : std::string{"Nothing playing"},
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 1,
            .flexGrow = 1.0F,
        }));
        const auto barInitial = barCurrentTrack();
        const std::string initialArtist = barInitial.has_value() ? barInitial->displayArtist() : std::string{};
        const std::string initialAlbum = barInitial.has_value() ? barInitial->album : std::string{};
        auto artistRow = ui::row({.align = FlexAlign::Center, .gap = 4.0F});
        artistRow->addChild(ui::button({
            .out = &m_barArtistButton,
            .text = initialArtist,
            .fontSize = Style::fontSizeCaption,
            .enabled = !initialArtist.empty(),
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .tooltip = "Open the artist page for the current track",
            .minHeight = 24.0F,
            .paddingH = 6.0F,
            .onClick = [this, barCurrentTrack] {
              if (const auto track = barCurrentTrack()) {
                openArtist(track->displayArtist());
              }
            },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        artistRow->addChild(ui::label({
            .out = &m_barSeparatorLabel,
            .text = "—",
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .visible = !initialArtist.empty() && !initialAlbum.empty(),
        }));
        artistRow->addChild(ui::button({
            .out = &m_barAlbumButton,
            .text = initialAlbum,
            .fontSize = Style::fontSizeCaption,
            .enabled = !initialAlbum.empty(),
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .tooltip = "Open the album page for the current track",
            .minHeight = 24.0F,
            .paddingH = 6.0F,
            .onClick = [this, barCurrentTrack] {
              if (const auto track = barCurrentTrack()) {
                m_selectedAlbumKey = albumKeyForTrack(*track);
                m_albumOpenedFromArtist = false;
                m_albumDetailScrollState = ScrollViewState{};
                m_page = Page::AlbumDetail;
                requestRebuild();
              }
            },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        nowInfo->addChild(std::move(artistRow));
        leftZone->addChild(std::move(nowInfo));
        bar->addChild(std::move(leftZone));

        // Center zone: transport controls over the progress slider,
        // centered relative to the whole bar via equal-flex side zones.
        auto centerZone = ui::row({.justify = FlexJustify::Center, .flexGrow = 1.0F});
        auto center = ui::column({
            .align = FlexAlign::Stretch,
            .gap = 8.0F,
            .maxWidth = 560.0F,
            .flexGrow = 1.0F,
        });
        auto controls = ui::row({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = 8.0F});
        const auto transportButton = [](const char* glyph, const char* tooltip, std::function<void()> onClick) {
          return ui::button({
              .glyph = glyph,
              .variant = ButtonVariant::Ghost,
              .tooltip = tooltip,
              .minWidth = 40.0F,
              .minHeight = 40.0F,
              .onClick = std::move(onClick),
              .configure = [](Button& button) { button.setTabStop(false); },
          });
        };
        controls->addChild(transportButton("player-skip-back-filled", "Previous track — jump to the previous track in the queue", [this] { m_worker.playPrevious(); }));
        controls->addChild(ui::button({
            .out = &m_playPauseButton,
            .glyph = "player-play-filled",
            .glyphSize = 20.0F,
            .variant = ButtonVariant::Primary,
            .tooltip = "Play or pause the current track",
            .minWidth = 44.0F,
            .minHeight = 44.0F,
            .styleRadius = Style::radiusLg,
            .onClick = [this] { m_worker.togglePause(); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        controls->addChild(transportButton("player-skip-forward-filled", "Next track — skip to the next track in the queue", [this] { m_worker.playNext(); }));
        center->addChild(std::move(controls));

        double barTotal = m_playback.totalSeconds;
        if (barTotal <= 0.0) {
          if (const auto initial = barCurrentTrack()) {
            barTotal = initial->durationSeconds;
          }
        }
        const double barProgress =
            barTotal > 0.0 ? std::clamp(m_playback.elapsedSeconds / barTotal, 0.0, 1.0) * 1000.0 : 0.0;
        auto progressRow = ui::row({.align = FlexAlign::Center, .gap = 10.0F});
        progressRow->addChild(ui::label({
            .out = &m_timeLabel,
            .text = formatTime(m_playback.elapsedSeconds),
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .minWidth = 36.0F,
            .maxLines = 1,
            .textAlign = TextAlign::End,
        }));
        // The Slider doubles as the progress indicator; seeking happens on drag end.
        progressRow->addChild(ui::slider({
            .out = &m_progressBar,
            .minValue = 0.0,
            .maxValue = 1000.0,
            .step = 1.0,
            .value = barProgress,
            .trackHeight = 6.0F,
            .thumbSize = 14.0F,
            .controlHeight = 20.0F,
            .wheelAdjustEnabled = false,
            .flexGrow = 1.0F,
            .tooltip = "Playback position — drag to seek within the current track",
            .onDragEnd = [this] {
              if (m_progressBar != nullptr && m_playback.totalSeconds > 0.0) {
                m_worker.seekCurrent(m_playback.totalSeconds * (m_progressBar->value() / 1000.0));
              }
            },
        }));
        progressRow->addChild(ui::label({
            .out = &m_durationLabel,
            .text = formatTime(barTotal),
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
            .minWidth = 36.0F,
            .maxLines = 1,
        }));
        center->addChild(std::move(progressRow));
        centerZone->addChild(std::move(center));
        bar->addChild(std::move(centerZone));

        // Right zone: secondary controls (repeat, shuffle, consume,
        // volume), then the Queue button.
        auto rightZone = ui::row({
            .align = FlexAlign::Center,
            .justify = FlexJustify::End,
            .gap = 8.0F,
            .flexGrow = 1.0F,
        });
        rightZone->addChild(ui::button({
            .out = &m_repeatButton,
            .glyph = "repeat",
            .variant = ButtonVariant::Ghost,
            .tooltip = "Repeat — click to change the repeat mode",
            .minWidth = 36.0F,
            .minHeight = 36.0F,
            .onClick = [this] { m_worker.setRepeatMode((repeatModeOf(m_playback) + 1) % 4); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        rightZone->addChild(ui::button({
            .out = &m_shuffleButton,
            .glyph = "arrows-shuffle",
            .variant = ButtonVariant::Ghost,
            .tooltip = "Shuffle — play tracks in random order; click to toggle",
            .minWidth = 36.0F,
            .minHeight = 36.0F,
            .onClick = [this] { m_worker.setShuffle(!m_playback.random); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        rightZone->addChild(ui::button({
            .out = &m_consumeButton,
            .glyph = "recycle",
            .variant = ButtonVariant::Ghost,
            .tooltip = "Consume — remove played tracks from the queue; click to toggle",
            .minWidth = 36.0F,
            .minHeight = 36.0F,
            .onClick = [this] { m_worker.setConsume(m_playback.consume == 0); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        // Volume slider lives in a hover popup above this button (see
        // showVolumePopup), so the bar itself carries only the speaker.
        rightZone->addChild(ui::button({
            .out = &m_volumeButton,
            .glyph = "volume",
            .glyphSize = 18.0F,
            .variant = ButtonVariant::Ghost,
            .tooltip = "Volume — hover to adjust the playback volume",
            .minWidth = 36.0F,
            .minHeight = 36.0F,
            .onEnter = [this] {
              m_volumePopupHidePending = false;
              m_volumePopupShowPending = true;
            },
            .onLeave = [this] { scheduleVolumePopupHide(); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        rightZone->addChild(ui::button({
            .out = &m_queueButton,
            .glyph = "list-numbers",
            .glyphSize = 18.0F,
            .selected = m_page == Page::Queue,
            .variant = ButtonVariant::Ghost,
            .tooltip = "Queue — show the upcoming tracks; click again to close",
            .minWidth = 36.0F,
            .minHeight = 36.0F,
            .styleRadius = Style::radiusMd,
            .onClick = [this] { toggleQueueView(); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        bar->addChild(std::move(rightZone));
        playbackWrap->addChild(std::move(bar));
        Node* wrapRaw = playbackWrap.get();
        main->addChild(std::move(playbackWrap));
        m_playbackBarNode = wrapRaw;
    }

    // Sync widget contents before layout so measured sizes include
    // real texts (sidebar status/stats, bar labels); syncing after
    // layout left them stale-sized until an unrelated relayout.
    syncPlaybackBar();
    refreshStatusLabels();

    main->setSize(w, h);
    main->layout(*m_renderer);
    syncSidebarHandle();
    m_sceneRoot->addChild(std::move(main));

    if (m_globalSearchOpen) {
      auto overlay = ui::column({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .fill = scaleAlpha(colorSpecFromRole(ColorRole::Scrim), 0.45F),
          .width = w,
          .height = h,
      });
      auto panel = ui::column({
          .align = FlexAlign::Stretch,
          .gap = 10.0F,
          .width = 640.0F,
          .configure = [](Flex& flex) {
            flex.setPadding(16.0F, 16.0F, 12.0F, 16.0F);
            flex.setRadius(Style::radiusLg);
            flex.setFill(colorSpecFromRole(ColorRole::SurfaceContainerHigh));
            flex.setBorder(colorSpecFromRole(ColorRole::OutlineVariant), 1.0F);
          },
      });
      panel->addChild(ui::input({
          .out = &m_globalSearchInput,
          .value = m_globalQuery,
          .placeholder = "Search artists, albums, tracks, playlists…",
          .clearButtonEnabled = true,
          .onChange = [this](const std::string& text) {
            m_globalQuery = text;
            m_searchSelection = 0;
            queueGlobalSearchApply();
          },
      }));
      auto resultsScroll = ui::scrollView({
          .state = &m_globalSearchScrollState,
          .height = 420.0F,
      });
      ScrollView* resultsScrollRaw = resultsScroll.get();
      m_searchResultsBox = static_cast<Flex*>(resultsScrollRaw->content()->addChild(ui::column({
          .align = FlexAlign::Stretch,
          .gap = 2.0F,
      })));
      panel->addChild(std::move(resultsScroll));
      overlay->addChild(std::move(panel));
      auto overlayArea = ui::inputArea({
          .width = w,
          .height = h,
          .onClick = [this](const InputArea::PointerData&) { closeGlobalSearch(); },
          .configure = [](InputArea& area) { area.setTabStop(false); },
      });
      InputArea* overlayAreaRaw = overlayArea.get();
      overlayAreaRaw->addChild(std::move(overlay));
      m_sceneRoot->addChild(std::move(overlayArea));
      overlayAreaRaw->layout(*m_renderer);
      rebuildSearchResultsPanel();
    }

    if (m_settingsDialogOpen) {
      const float settingsPanelWidth = std::min(940.0F, std::max(320.0F, w - 80.0F));
      const float settingsPanelHeight = std::min(660.0F, std::max(320.0F, h - 80.0F));
      auto overlay = ui::column({
          .align = FlexAlign::Center,
          .justify = FlexJustify::Center,
          .fill = scaleAlpha(colorSpecFromRole(ColorRole::Scrim), 0.45F),
          .width = w,
          .height = h,
      });
      auto panel = ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceMd,
          .fill = colorSpecFromRole(ColorRole::Surface),
          .width = settingsPanelWidth,
          .height = settingsPanelHeight,
          .configure = [](Flex& flex) {
            flex.setPadding(Style::spaceMd, Style::spaceMd, Style::spaceMd, Style::spaceMd);
            flex.setRadius(Style::radiusLg);
            flex.setBorder(colorSpecFromRole(ColorRole::OutlineVariant), Style::borderWidth);
          },
      });
      auto dialogHeader = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm});
      dialogHeader->addChild(ui::glyph({
          .glyph = "settings",
          .color = colorSpecFromRole(ColorRole::Primary),
      }));
      dialogHeader->addChild(ui::label({
          .text = "Settings",
          .fontSize = Style::fontSizeTitle,
          .fontWeight = FontWeight::SemiBold,
          .color = colorSpecFromRole(ColorRole::OnSurface),
          .maxLines = 1,
          .flexGrow = 1.0F,
          .configure = [](Label& label) { label.setUseMarkup(false); },
      }));
      dialogHeader->addChild(ui::button({
          .glyph = "x",
          .glyphSize = Style::baseGlyphSize,
          .controlHeight = 24.0F,
          .variant = ButtonVariant::Ghost,
          .tooltip = "Close (Esc)",
          .padding = Style::spaceXs,
          .width = 24.0F,
          .onClick = [this] { closeSettingsDialog(); },
          .configure = [](Button& button) { button.setTabStop(false); },
      }));
      panel->addChild(std::move(dialogHeader));
      panel->addChild(ui::separator({}));
      const bool connected = m_playback.connected || m_library.connected;
      const bool mock = m_playback.mock || m_library.mock;
      std::string statusText;
      if (connected) {
        statusText = m_playback.serverPort > 0
            ? std::format("Connected to {}:{}", m_playback.serverHost, m_playback.serverPort)
            : "Connected";
      } else if (mock) {
        statusText = "Mock library (no MPD server)";
      } else if (!m_playback.error.empty()) {
        statusText = m_playback.error;
      } else if (!m_library.error.empty()) {
        statusText = m_library.error;
      } else {
        statusText = "Not connected";
      }
      const std::string serverText = m_playback.serverPort > 0
          ? std::format("{}:{}", m_playback.serverHost, m_playback.serverPort)
          : (m_playback.serverHost.empty() ? "—" : m_playback.serverHost);
      const std::string versionText = m_playback.serverVersion.empty() ? "—" : m_playback.serverVersion;
      if (m_settingsSection < 0 || m_settingsSection > 4) {
        m_settingsSection = 0;
      }

      // Luciole-style settings: navigation rail + section pages of
      // titled cards. Pages/cards/rows are registered for in-place
      // search filtering (applySettingsSearch); section switches and
      // search changes never rebuild the scene.
      m_settingsSearchRows.clear();
      m_settingsCards.clear();
      m_settingsPages.clear();
      m_settingsHeadings.clear();
      m_settingsNavButtons.clear();
      m_settingsSearchInput = nullptr;
      m_settingsNoResults = nullptr;
      m_settingsBodyScroll = nullptr;


      auto layoutRow = ui::row({.align = FlexAlign::Stretch, .gap = Style::spaceMd, .flexGrow = 1.0F});
      Flex* layoutRaw = layoutRow.get();

      auto navColumn = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceSm, .width = 192.0F});
      Flex* navRaw = navColumn.get();
      navRaw->addChild(ui::input({
          .out = &m_settingsSearchInput,
          .value = m_settingsQuery,
          .placeholder = "Search settings…",
          .clearButtonEnabled = true,
          .width = 192.0F,
          .height = Style::controlHeight,
          .onChange = [this](const std::string& text) {
            m_settingsQuery = text;
            applySettingsSearch();
            if (m_surface != nullptr) {
              m_surface->requestLayout();
            }
          },
      }));
      auto navScroll = ui::scrollView({.flexGrow = 1.0F});
      Flex* navContent = static_cast<Flex*>(navScroll->content()->addChild(ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceXs,
      })));
      navRaw->addChild(std::move(navScroll));
      layoutRaw->addChild(std::move(navColumn));
      layoutRaw->addChild(ui::box({.fill = colorSpecFromRole(ColorRole::OutlineVariant), .width = Style::borderWidth}));

      auto bodyScroll = ui::scrollView({
          .out = &m_settingsBodyScroll,
          .state = &m_settingsScrollState,
          .fillWidth = true,
          .flexGrow = 1.0F,
      });
      Flex* body = static_cast<Flex*>(bodyScroll->content()->addChild(ui::column({
          .align = FlexAlign::Stretch,
          .gap = Style::spaceLg,
          // Explicit width so cards fill the pane (scroll content would
          // otherwise shrink-wrap to the widest card): panel width minus
          // dialog padding, nav column, gap and separator.
          .width = std::max(320.0F, settingsPanelWidth - 229.0F),
      })));
      body->addChild(ui::label({
          .out = &m_settingsNoResults,
          .text = "No results.",
          .fontSize = Style::fontSizeBody,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .visible = false,
          .participatesInLayout = false,
      }));
      layoutRaw->addChild(std::move(bodyScroll));

      int currentPage = -1;
      int currentCard = -1;
      std::vector<std::string> sectionTitles;
      const auto section = [&, this](const char* title, const char* glyph) {
        const int index = static_cast<int>(m_settingsPages.size());
        currentPage = index;
        sectionTitles.push_back(title);
        Button* navButton = nullptr;
        navContent->addChild(ui::button({
            .out = &navButton,
            .text = title,
            .glyph = glyph,
            .controlHeight = Style::controlHeightSm,
            .contentAlign = ButtonContentAlign::Start,
            .variant = ButtonVariant::Ghost,
            .paddingH = Style::spaceSm,
            .gap = Style::spaceSm,
            .onClick = [this, index] { selectSettingsSection(index); },
            .configure = [](Button& button) { button.setTabStop(false); },
        }));
        m_settingsNavButtons.push_back(navButton);
        auto page = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceSm});
        Flex* pageRaw = page.get();
        auto heading = ui::row({
            .align = FlexAlign::Center,
            .gap = Style::spaceSm,
            .visible = false,
            .participatesInLayout = false,
        });
        heading->addChild(ui::glyph({
            .glyph = glyph,
            .glyphSize = Style::fontSizeTitle,
            .color = colorSpecFromRole(ColorRole::Primary),
        }));
        heading->addChild(ui::label({
            .text = title,
            .fontSize = Style::fontSizeTitle,
            .fontWeight = FontWeight::Bold,
            .color = colorSpecFromRole(ColorRole::Primary),
        }));
        m_settingsHeadings.push_back(static_cast<Flex*>(heading.get()));
        pageRaw->addChild(std::move(heading));
        m_settingsPages.push_back(pageRaw);
        body->addChild(std::move(page));
      };
      const auto card = [&, this](const char* title) -> Flex* {
        auto cardFlex = ui::column({
            .align = FlexAlign::Stretch,
            .gap = Style::spaceSm,
            .configure = [](Flex& container) {
              container.setCardStyle();
              container.setFill(colorSpecFromRole(ColorRole::SurfaceContainerLow));
            },
        });
        Flex* cardRaw = cardFlex.get();
        if (title[0] != '\0') {
          auto heading = ui::row({.align = FlexAlign::Center, .gap = Style::spaceSm});
          heading->addChild(ui::label({
              .text = title,
              .fontSize = Style::fontSizeTitle,
              .fontWeight = FontWeight::Bold,
              .color = colorSpecFromRole(ColorRole::OnSurface),
              .flexGrow = 1.0F,
          }));
          cardRaw->addChild(std::move(heading));
        }
        auto cardBody = ui::column({.align = FlexAlign::Stretch, .gap = Style::spaceSm});
        Flex* cardBodyRaw = cardBody.get();
        cardRaw->addChild(std::move(cardBody));
        currentCard = static_cast<int>(m_settingsCards.size());
        m_settingsCards.push_back({cardRaw, currentPage});
        m_settingsPages[static_cast<std::size_t>(currentPage)]->addChild(std::move(cardFlex));
        return cardBodyRaw;
      };
      const auto rowCopy = [](const char* title, const char* subtitle) -> std::unique_ptr<Node> {
        auto titleLabel = ui::label({
            .text = title,
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::SemiBold,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 2,
            .flexGrow = 1.0F,
        });
        if (subtitle == nullptr || subtitle[0] == '\0') {
          return titleLabel;
        }
        return ui::column(
            {.align = FlexAlign::Stretch, .gap = Style::spaceXs, .flexGrow = 1.0F}, std::move(titleLabel),
            ui::label({
                .text = subtitle,
                .fontSize = Style::fontSizeCaption,
                .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
                .maxLines = 3,
            })
        );
      };
      const auto endControl = [](std::unique_ptr<Node> control) {
        return ui::row({.justify = FlexJustify::End, .width = 180.0F}, std::move(control));
      };
      const auto settingsRow = [&, this](Flex* parent, const char* title, const char* subtitle,
                                         std::unique_ptr<Node> control) {
        auto row = ui::row(
            {.align = FlexAlign::Center,
             .gap = 8.0F,
             .paddingV = 2.0F,
             .minHeight = Style::controlHeight},
            rowCopy(title, subtitle), std::move(control)
        );
        Flex* rowRaw = static_cast<Flex*>(row.get());
        const std::string pageTitle = currentPage >= 0 && currentPage < static_cast<int>(sectionTitles.size())
            ? sectionTitles[static_cast<std::size_t>(currentPage)]
            : "";
        registerSettingsRow(rowRaw, currentCard, currentPage,
                            std::format("{} {} {}", pageTitle, title, subtitle == nullptr ? "" : subtitle));
        parent->addChild(std::move(row));
        return rowRaw;
      };
      const auto settingsCaption = [&, this](Flex* parent, const char* text) {
        auto label = ui::label({
            .text = text,
            .fontSize = Style::fontSizeCaption,
            .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
        });
        Label* labelRaw = label.get();
        const std::string pageTitle = currentPage >= 0 && currentPage < static_cast<int>(sectionTitles.size())
            ? sectionTitles[static_cast<std::size_t>(currentPage)]
            : "";
        registerSettingsRow(labelRaw, currentCard, currentPage, std::format("{} {}", pageTitle, text));
        parent->addChild(std::move(label));
      };
      const auto valueControl = [&](const std::string& text) {
        return endControl(ui::label({
            .text = text,
            .fontSize = Style::fontSizeBody,
            .fontWeight = FontWeight::Medium,
            .color = colorSpecFromRole(ColorRole::OnSurface),
            .maxLines = 1,
        }));
      };
      const auto toggleControl = [&](bool checked, const std::function<void(bool)>& onChange) {
        return endControl(ui::toggle({.checkedImmediate = checked, .onChange = onChange}));
      };

      section("MPD", "server");
      {
        Flex* cardBody = card("MPD");
        settingsRow(cardBody, "Status", connected ? "MPD server connection." : "", valueControl(statusText));
        settingsRow(cardBody, "Server", "Host and port from MPD_HOST / MPD_PORT (defaults localhost:6600).",
                    valueControl(serverText));
        settingsRow(cardBody, "MPD version", "", valueControl(versionText));
      }
      {
        Flex* cardBody = card("Music library");
        const char* updateText = m_databaseUpdateState == DatabaseUpdateState::Running ? "Updating music database…"
            : m_databaseUpdateState == DatabaseUpdateState::Done ? "Last database update completed; library reloaded."
                                                                : "No database update run this session.";
        settingsRow(cardBody, "Database update", updateText,
                    endControl(ui::button({
                        .text = "Rescan music library",
                        .glyph = "refresh",
                        .enabled = m_databaseUpdateState != DatabaseUpdateState::Running && (connected || mock),
                        .variant = ButtonVariant::Primary,
                        .tooltip = "Rescan music library — ask MPD to re-read your music files",
                        .minHeight = Style::controlHeightSm,
                        .styleRadius = Style::radiusMd,
                        .onClick = [this] { m_worker.startRescan(); },
                        .configure = [](Button& button) { button.setTabStop(false); },
                    })));
      }

      section("Playback", "volume");
      {
        Flex* cardBody = card("Audio outputs");
        if (!m_audioOutputsLoaded) {
          settingsRow(cardBody, "Audio outputs",
                      m_audioOutputsError.empty() ? "Loading audio outputs…" : m_audioOutputsError.c_str(),
                      valueControl(""));
        } else if (m_audioOutputs.empty()) {
          settingsRow(cardBody, "Audio outputs", "No audio outputs reported by the server.", valueControl(""));
        } else {
          for (const auto& output : m_audioOutputs) {
            settingsRow(cardBody, output.name.c_str(), output.plugin.c_str(),
                        toggleControl(output.enabled, [this, id = output.id](bool value) {
                          m_worker.setOutputEnabled(id, value);
                        }));
          }
        }
      }

      section("Keybindings", "keyboard");
      {
        Flex* cardBody = card("Shortcuts");
        struct BindRowDef {
          KeyAction action;
          const char* label;
        };
        const BindRowDef bindRows[] = {
            {KeyAction::TogglePause, "Play / pause"},
            {KeyAction::Next, "Next track"},
            {KeyAction::Previous, "Previous track"},
            {KeyAction::GlobalSearch, "Global search"},
            {KeyAction::Back, "Back / clear search"},
            {KeyAction::Undo, "Undo queue change"},
            {KeyAction::Redo, "Redo queue change"},
        };
        for (const auto& def : bindRows) {
          const KeyBinding binding = bindingFor(def.action);
          std::string description = describeBinding(binding);
          for (const auto& other : bindRows) {
            if (other.action != def.action && bindingFor(other.action) == binding) {
              description += std::format(" (conflicts with {})", other.label);
              break;
            }
          }
          const bool capturing = m_captureAction.has_value() && *m_captureAction == def.action;
          auto controls = ui::row({.gap = 8.0F});
          controls->addChild(ui::button({
              .text = capturing ? "Cancel" : "Change",
              .variant = capturing ? ButtonVariant::Primary : ButtonVariant::Default,
              .minHeight = Style::controlHeightSm,
              .styleRadius = Style::radiusMd,
              .onClick = [this, action = def.action] { beginCapture(action); },
              .configure = [](Button& button) { button.setTabStop(false); },
          }));
          controls->addChild(ui::button({
              .text = "Reset",
              .enabled = binding != defaultBindingFor(def.action),
              .variant = ButtonVariant::Ghost,
              .minHeight = Style::controlHeightSm,
              .styleRadius = Style::radiusMd,
              .onClick = [this, action = def.action] { resetBinding(action); },
              .configure = [](Button& button) { button.setTabStop(false); },
          }));
          settingsRow(cardBody, def.label, capturing ? "Press a key… (Esc cancels)" : description.c_str(),
                      endControl(std::move(controls)));
        }
        settingsRow(cardBody, "Restore all defaults", "",
                    endControl(ui::button({
                        .text = "Reset all",
                        .variant = ButtonVariant::Default,
                        .minHeight = Style::controlHeightSm,
                        .styleRadius = Style::radiusMd,
                        .onClick = [this] { resetAllBindings(); },
                        .configure = [](Button& button) { button.setTabStop(false); },
                    })));
        settingsCaption(cardBody,
                        "Bindings apply immediately and are saved. While typing in a search field, "
                        "only Global search is intercepted. Arrow keys and Enter navigate lists and "
                        "grids; Esc always closes search overlays.");
      }

      section("Network", "wifi");
      {
        Flex* cardBody = card("Artist images");
        settingsRow(cardBody, "Fetch artist photos (Deezer)",
                    "Artist photos are fetched from api.deezer.com and cached locally. "
                    "Turning this off stops all network requests; cached images remain visible.",
                    toggleControl(m_artistImagesEnabled, [this](bool value) { setArtistImagesEnabled(value); }));
      }

      section("Sidebar", "layout-sidebar");
      {
        Flex* cardBody = card("Tabs");
        static constexpr std::pair<Page, const char*> kSidebarToggles[] = {
            {Page::Albums, "Albums"},
            {Page::Artists, "Artists"},
            {Page::Tracks, "Tracks"},
            {Page::Folders, "Folders"},
            {Page::Playlists, "Playlists (experimental)"},
        };
        for (const auto& [navPage, navLabel] : kSidebarToggles) {
          const bool hidden = m_hiddenNavPages.contains(navPage);
          settingsRow(cardBody, navLabel, "",
                      toggleControl(!hidden, [this, navPage](bool shown) { setNavPageHidden(navPage, !shown); }));
        }
        settingsCaption(cardBody,
                        "Hidden destinations are removed from the icon rail and the choice is saved. "
                        "Settings always stays visible. Playlists are experimental and hidden by default.");
      }

      section("About", "info-circle");
      {
        Flex* cardBody = card("About");
        settingsRow(cardBody, "Sirinia version", "Application version (see README Versioning).",
                    valueControl(SIRINIA_VERSION));
      }

      applySettingsSearch();
      panel->addChild(std::move(layoutRow));
      overlay->addChild(std::move(panel));
      auto overlayArea = ui::inputArea({
          .width = w,
          .height = h,
          .onClick = [this](const InputArea::PointerData&) { closeSettingsDialog(); },
          .configure = [](InputArea& area) { area.setTabStop(false); },
      });
      InputArea* overlayAreaRaw = overlayArea.get();
      overlayAreaRaw->addChild(std::move(overlay));
      m_sceneRoot->addChild(std::move(overlayArea));
      overlayAreaRaw->layout(*m_renderer);
    }

    m_inputDispatcher.setTextInputContext(
        m_surface != nullptr ? m_surface->wlSurface() : nullptr, m_wayland.textInputService());
    m_inputDispatcher.setCursorShapeCallback([this](std::uint32_t serial, std::uint32_t shape) {
      m_wayland.setCursorShape(serial, shape);
    });
    m_inputDispatcher.setSceneRoot(m_sceneRoot.get());
    if (m_surface != nullptr) {
      m_surface->setSceneRoot(m_sceneRoot.get());
    }
    if (m_globalSearchOpen && m_globalSearchInput != nullptr) {
      m_inputDispatcher.setFocus(m_globalSearchInput->inputArea());
    }
    if (m_settingsDialogOpen && m_settingsDialogJustOpened) {
      m_settingsDialogJustOpened = false;
      if (m_settingsSearchInput != nullptr) {
        m_inputDispatcher.setFocus(m_settingsSearchInput->inputArea());
      }
    }
  }

  std::string Application::tooltipTextOf(InputArea* area) const {
    if (area == nullptr || !area->hasTooltip()) {
      return {};
    }
    const TooltipContent content = area->tooltipContent();
    if (const auto* text = std::get_if<std::string>(&content)) {
      return *text;
    }
    if (const auto* rows = std::get_if<std::vector<TooltipRow>>(&content)) {
      std::string joined;
      for (const TooltipRow& row : *rows) {
        if (!joined.empty()) {
          joined += '\n';
        }
        if (!row.key.empty()) {
          joined += row.key;
          joined += ": ";
        }
        joined += row.value;
      }
      return joined;
    }
    return {};
  }

  void Application::onTooltipHoverChanged(InputArea* newArea) {
    m_tooltipArea = newArea;
    dismissTooltipPopup();
    if (newArea != nullptr && !tooltipTextOf(newArea).empty()) {
      m_tooltipPending = true;
      m_tooltipDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    }
  }

  void Application::dismissTooltipPopup() {
    m_tooltipPending = false;
    m_tooltipVisible = false;
    m_tooltipText.clear();
    if (m_tooltipNode != nullptr && m_tooltipNode->parent() != nullptr) {
      m_tooltipWidget = m_tooltipNode->parent()->removeChild(m_tooltipNode);
    }
    m_tooltipWidget.reset();
    m_tooltipNode = nullptr;
    m_tooltipLabel = nullptr;
  }

  void Application::showTooltip() {
    if (m_tooltipArea == nullptr || m_sceneRoot == nullptr || m_renderer == nullptr ||
        m_inputDispatcher.hoveredArea() != m_tooltipArea) {
      return;
    }
    const std::string text = tooltipTextOf(m_tooltipArea);
    if (text.empty()) {
      return;
    }
    dismissTooltipPopup();

    auto label = ui::label({
        .out = &m_tooltipLabel,
        .text = text,
        .fontSize = Style::fontSizeCaption,
        .color = colorSpecFromRole(ColorRole::OnSurface),
        .maxWidth = 340.0F,
    });
    auto popup = ui::row({
        .paddingV = 6.0F,
        .paddingH = 10.0F,
        .fill = colorSpecFromRole(ColorRole::SurfaceContainerHigh),
        .styleRadius = Style::radiusSm,
        .border = colorSpecFromRole(ColorRole::OutlineVariant),
        .participatesInLayout = false,
    });
    popup->addChild(std::move(label));
    popup->setZIndex(1000);
    m_tooltipNode = static_cast<Node*>(m_sceneRoot->addChild(std::move(popup)));
    m_tooltipNode->layout(*m_renderer);
    const float popupW = m_tooltipNode->width();
    const float popupH = m_tooltipNode->height();

    Node* anchor = m_tooltipArea->tooltipAnchorNode() != nullptr
        ? m_tooltipArea->tooltipAnchorNode()
        : static_cast<Node*>(m_tooltipArea);
    float sx = 0.0F;
    float sy = 0.0F;
    Node::mapToScene(anchor, 0.0F, 0.0F, sx, sy);
    const TooltipAnchorInsets insets = m_tooltipArea->tooltipAnchorInsets();
    sx -= insets.left;
    sy -= insets.top;
    const float anchorW = anchor->width() + insets.left + insets.right;
    const float anchorH = anchor->height() + insets.top + insets.bottom;
    const float sceneW = m_sceneRoot->width();
    const float sceneH = m_sceneRoot->height();
    constexpr float gap = 6.0F;

    TooltipPlacement placement = m_tooltipArea->tooltipPlacement();
    if (placement == TooltipPlacement::Default) {
      placement = sy + anchorH + gap + popupH <= sceneH ? TooltipPlacement::Below : TooltipPlacement::Above;
    }
    float x = sx;
    float y = sy + anchorH + gap;
    switch (placement) {
    case TooltipPlacement::Above:
      y = sy - gap - popupH;
      break;
    case TooltipPlacement::Below:
      break;
    case TooltipPlacement::Left:
      x = sx - gap - popupW;
      y = sy + (anchorH - popupH) * 0.5F;
      break;
    case TooltipPlacement::Right:
      x = sx + anchorW + gap;
      y = sy + (anchorH - popupH) * 0.5F;
      break;
    case TooltipPlacement::Default:
      break;
    }
    x = std::clamp(x, 4.0F, std::max(4.0F, sceneW - popupW - 4.0F));
    y = std::clamp(y, 4.0F, std::max(4.0F, sceneH - popupH - 4.0F));
    m_tooltipNode->setPosition(x, y);

    m_tooltipText = text;
    m_tooltipVisible = true;
    requestLayout();
  }

  void Application::refreshTooltip() {
    if (!m_tooltipVisible) {
      return;
    }
    if (m_tooltipArea == nullptr || m_inputDispatcher.hoveredArea() != m_tooltipArea) {
      dismissTooltipPopup();
      return;
    }
    if (tooltipTextOf(m_tooltipArea) != m_tooltipText) {
      showTooltip();
    }
  }

  void Application::showVolumePopup() {
    if (m_volumePopupVisible || m_volumeButton == nullptr || m_sceneRoot == nullptr || m_renderer == nullptr) {
      return;
    }
    hideVolumePopup();

    auto slider = ui::slider({
        .out = &m_volumePopupSlider,
        .minValue = 0.0,
        .maxValue = 100.0,
        .step = 1.0,
        .value = m_playback.volume >= 0 ? static_cast<double>(m_playback.volume) : 50.0,
        .trackHeight = 4.0F,
        .thumbSize = 14.0F,
        .controlHeight = 28.0F,
        .width = 110.0F,
        .tooltip = "Volume — drag to set the playback volume",
        .onDragEnd = [this] {
          if (m_volumePopupSlider != nullptr) {
            m_worker.setVolume(static_cast<int>(std::lround(m_volumePopupSlider->value())));
          }
        },
    });
    auto row = ui::row({
        .align = FlexAlign::Center,
        .gap = 8.0F,
        .paddingV = 8.0F,
        .paddingH = 10.0F,
        .fill = colorSpecFromRole(ColorRole::SurfaceContainerHigh),
        .styleRadius = Style::radiusMd,
        .border = colorSpecFromRole(ColorRole::OutlineVariant),
    });
    row->addChild(std::move(slider));
    row->measure(*m_renderer, LayoutConstraints::unconstrained());
    const float popupW = row->width();
    const float popupH = row->height();

    auto area = ui::inputArea({
        .acceptedButtons = 0,
        .hitShape = InputArea::HitShape::Rect,
        .width = popupW,
        .height = popupH,
        .zIndex = 1000,
        .participatesInLayout = false,
        .onEnter = [this](const InputArea::PointerData&) { m_volumePopupHidePending = false; },
        .onLeave = [this]() { scheduleVolumePopupHide(); },
        .configure = [](InputArea& inputArea) { inputArea.setTabStop(false); },
    });
    area->addChild(std::move(row));
    m_volumePopupNode = static_cast<Node*>(m_sceneRoot->addChild(std::move(area)));
    m_volumePopupNode->layout(*m_renderer);

    float anchorX = 0.0F;
    float anchorY = 0.0F;
    Node::mapToScene(m_volumeButton, 0.0F, 0.0F, anchorX, anchorY);
    const float sceneW = m_sceneRoot->width();
    const float x = std::clamp(anchorX + m_volumeButton->width() * 0.5F - popupW * 0.5F, 4.0F,
                               std::max(4.0F, sceneW - popupW - 4.0F));
    float y = anchorY - popupH - 8.0F;
    if (y < 4.0F) {
      y = anchorY + m_volumeButton->height() + 8.0F;
    }
    m_volumePopupNode->setPosition(x, y);

    m_volumePopupVisible = true;
    requestLayout();
  }

  void Application::hideVolumePopup() {
    m_volumePopupShowPending = false;
    m_volumePopupHidePending = false;
    m_volumePopupVisible = false;
    if (m_volumePopupNode != nullptr && m_volumePopupNode->parent() != nullptr) {
      m_volumePopupWidget = m_volumePopupNode->parent()->removeChild(m_volumePopupNode);
    }
    m_volumePopupWidget.reset();
    m_volumePopupNode = nullptr;
    m_volumePopupSlider = nullptr;
  }

  void Application::scheduleVolumePopupHide() {
    if (m_volumePopupVisible && !m_volumePopupHidePending) {
      m_volumePopupHidePending = true;
      m_volumePopupHideDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    }
  }

  void Application::refreshVolumePopup() {
    if (!m_volumePopupVisible) {
      return;
    }
    const bool dragging = m_volumePopupSlider != nullptr && m_volumePopupSlider->dragging();
    InputArea* const hovered = m_inputDispatcher.hoveredArea();
    const bool inside = dragging ||
        (hovered != nullptr &&
         ((m_volumeButton != nullptr && hovered == m_volumeButton->inputArea()) ||
          hovered == static_cast<InputArea*>(m_volumePopupNode) ||
          (m_volumePopupSlider != nullptr && hovered == m_volumePopupSlider->inputArea())));
    if (inside) {
      m_volumePopupHidePending = false;
    } else {
      scheduleVolumePopupHide();
    }
    if (m_volumePopupSlider != nullptr && !dragging && m_playback.volume >= 0) {
      m_volumePopupSlider->setValue(static_cast<double>(m_playback.volume));
    }
  }

  void Application::rebuildSearchResultsPanel() {
    if (m_searchResultsBox == nullptr) {
      return;
    }
    Flex* box = m_searchResultsBox;
    while (!box->children().empty()) {
      box->removeChild(box->children().front().get());
    }
    const auto sectionLabel = [](const char* text) {
      auto wrap = ui::row({.paddingV = 3.0F});
      wrap->addChild(ui::label({
          .text = text,
          .fontSize = Style::fontSizeCaption,
          .fontWeight = FontWeight::Bold,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
          .maxLines = 1,
      }));
      return wrap;
    };
    const auto hintLabel = [](const std::string& text) {
      auto wrap = ui::row({.paddingV = 4.0F});
      wrap->addChild(ui::label({
          .text = text,
          .fontSize = Style::fontSizeBody,
          .color = colorSpecFromRole(ColorRole::OnSurfaceVariant),
      }));
      return wrap;
    };
    int flatIndex = 0;
    const auto resultRow = [&](const char* glyph, const std::string& text, const char* tooltip,
                               std::function<void()> action) {
      auto row = ui::row({.align = FlexAlign::Center, .gap = 6.0F});
      row->addChild(ui::button({
          .text = text,
          .glyph = glyph,
          .fontSize = Style::fontSizeBody,
          .selected = flatIndex == m_searchSelection,
          .contentAlign = ButtonContentAlign::Start,
          .variant = ButtonVariant::Ghost,
          .tooltip = tooltip,
          .minHeight = 36.0F,
          .flexGrow = 1.0F,
          .onClick = [this, action = std::move(action)] {
            m_searchSelection = -1;
            action();
          },
          .configure = [](Button& button) { button.setTabStop(false); },
      }));
      box->addChild(std::move(row));
      ++flatIndex;
    };

    if (m_globalQuery.empty()) {
      if (!m_searchHistory.empty()) {
        box->addChild(sectionLabel("RECENT SEARCHES"));
        for (const auto& query : m_searchHistory) {
          box->addChild(ui::button({
              .text = query,
              .glyph = "history",
              .fontSize = Style::fontSizeBody,
              .contentAlign = ButtonContentAlign::Start,
              .variant = ButtonVariant::Ghost,
              .tooltip = std::format("Search again for \"{}\"", query),
              .minHeight = 36.0F,
              .onClick = [this, query] {
                m_globalQuery = query;
                m_searchSelection = 0;
                if (m_globalSearchInput != nullptr) {
                  m_globalSearchInput->setValue(query);
                }
                applyGlobalSearch();
                rebuildSearchResultsPanel();
              },
              .configure = [](Button& button) { button.setTabStop(false); },
          }));
        }
      } else {
        box->addChild(hintLabel("Start typing to search your library."));
      }
    } else if (m_globalResults.total() == 0) {
      box->addChild(hintLabel(std::format("No results for \"{}\".", m_globalQuery)));
    } else {
      if (!m_globalResults.artists.empty()) {
        box->addChild(sectionLabel("ARTISTS"));
        for (std::size_t i = 0; i < m_globalResults.artists.size(); ++i) {
          const ArtistInfo* artist = m_globalResults.artists[i];
          resultRow("microphone",
                    std::format("{} · {} albums", artist->name, artist->albumCount),
                    "Open this artist's page",
                    [this, i] { activateSearchResult(GlobalSearchKind::Artist, i); });
        }
      }
      if (!m_globalResults.albums.empty()) {
        box->addChild(sectionLabel("ALBUMS"));
        for (std::size_t i = 0; i < m_globalResults.albums.size(); ++i) {
          const Album* album = m_globalResults.albums[i];
          resultRow("album",
                    joinParts({album->title, album->artist,
                               album->year > 0 ? std::to_string(album->year) : std::string{}}),
                    "Open this album's page",
                    [this, i] { activateSearchResult(GlobalSearchKind::Album, i); });
        }
      }
      if (!m_globalResults.tracks.empty()) {
        box->addChild(sectionLabel("TRACKS"));
        for (std::size_t i = 0; i < m_globalResults.tracks.size(); ++i) {
          const Track* track = m_globalResults.tracks[i];
          resultRow("music",
                    joinParts({track->displayTitle(), track->displayArtist(), track->album}),
                    "Play this track now",
                    [this, i] { activateSearchResult(GlobalSearchKind::Track, i); });
        }
      }
      if (!m_globalResults.playlists.empty()) {
        box->addChild(sectionLabel("PLAYLISTS"));
        for (std::size_t i = 0; i < m_globalResults.playlists.size(); ++i) {
          const PlaylistInfo* playlist = m_globalResults.playlists[i];
          resultRow("playlist", playlist->name, "Open this playlist",
                    [this, i] { activateSearchResult(GlobalSearchKind::Playlist, i); });
        }
      }
    }
    requestLayout();
  }

  void Application::updateArtworkImage(Image& image, const std::string& key) {
    if (m_renderer == nullptr) {
      return;
    }
    const std::string path = artPathForKey(key);
    if (path.empty()) {
      if (!image.sourcePath().empty()) {
        image.clear(*m_renderer);
      }
      image.setVisible(false);
      return;
    }
    if (image.sourcePath() != path) {
      image.setSourceFile(*m_renderer, path, ImageSourceOptions{.targetSize = 160});
    }
    image.setVisible(true);
  }

  void Application::syncPlaybackBar() {
    if (m_nowTitle == nullptr || m_playPauseButton == nullptr || m_progressBar == nullptr) {
      return;
    }
    const Track* current = nullptr;
    if (m_playback.current.has_value()) {
      current = &*m_playback.current;
    } else if (m_playback.songPos >= 0 && m_playback.songPos < static_cast<int>(m_playback.queue.size())) {
      current = &m_playback.queue[static_cast<std::size_t>(m_playback.songPos)];
    }

    if (m_albumAdapter != nullptr) {
      const std::string currentUri = current != nullptr ? current->uri : std::string{};
      const bool nowPlaying = m_playback.state == PlayState::Play;
      if (m_albumAdapter->currentTrackUri != currentUri || m_albumAdapter->currentIsPlaying != nowPlaying) {
        m_albumAdapter->currentTrackUri = currentUri;
        m_albumAdapter->currentIsPlaying = nowPlaying;
        if (m_albumGrid != nullptr) {
          m_albumGrid->notifyDataChanged();
        }
      }
      // Same current-track state for list rows and entity tiles
      // (equalizer overlays); notify only on change, like above.
      const bool changed = m_listAdapter != nullptr &&
          (m_listAdapter->currentIsPlaying != nowPlaying ||
           m_listAdapter->hasCurrentTrack != (current != nullptr) ||
           (current != nullptr &&
            (!m_listAdapter->hasCurrentTrack || m_listAdapter->currentTrack.uri != current->uri)));
      if (m_listAdapter != nullptr && changed) {
        m_listAdapter->currentIsPlaying = nowPlaying;
        m_listAdapter->hasCurrentTrack = current != nullptr;
        if (current != nullptr) {
          m_listAdapter->currentTrack = *current;
        }
        if (m_listView != nullptr) {
          m_listView->notifyDataChanged();
        }
      }
      if (m_entityGridAdapter != nullptr) {
        const bool entityChanged =
            m_entityGridAdapter->currentIsPlaying != nowPlaying ||
            m_entityGridAdapter->hasCurrentTrack != (current != nullptr) ||
            (current != nullptr &&
             (!m_entityGridAdapter->hasCurrentTrack || m_entityGridAdapter->currentTrack.uri != current->uri));
        if (entityChanged) {
          m_entityGridAdapter->currentIsPlaying = nowPlaying;
          m_entityGridAdapter->hasCurrentTrack = current != nullptr;
          if (current != nullptr) {
            m_entityGridAdapter->currentTrack = *current;
          }
          if (m_entityGrid != nullptr) {
            m_entityGrid->notifyDataChanged();
          }
        }
      }
    }

    if (current != nullptr) {
      m_nowTitle->setText(current->displayTitle());
      if (m_barArtistButton != nullptr) {
        m_barArtistButton->setText(current->displayArtist());
        m_barArtistButton->setEnabled(!current->displayArtist().empty());
      }
      if (m_barAlbumButton != nullptr) {
        m_barAlbumButton->setText(current->album);
        m_barAlbumButton->setEnabled(!current->album.empty());
      }
      if (m_barSeparatorLabel != nullptr) {
        m_barSeparatorLabel->setVisible(!current->displayArtist().empty() && !current->album.empty());
      }
      const std::string key = current->uri;
      requestArtworkForTrack(*current);
      if (m_nowArtwork != nullptr) {
        const std::string path = artPathForKey(key);
        if (key != m_barArtKey || path != m_barArtPath) {
          updateArtworkImage(*m_nowArtwork, key);
          if (m_nowArtworkPlaceholder != nullptr) {
            m_nowArtworkPlaceholder->setVisible(path.empty());
          }
          m_barArtKey = key;
          m_barArtPath = path;
        }
      }
    } else {
      m_nowTitle->setText("Nothing playing");
      if (m_barArtistButton != nullptr) {
        m_barArtistButton->setText("");
        m_barArtistButton->setEnabled(false);
      }
      if (m_barAlbumButton != nullptr) {
        m_barAlbumButton->setText("");
        m_barAlbumButton->setEnabled(false);
      }
      if (m_barSeparatorLabel != nullptr) {
        m_barSeparatorLabel->setVisible(false);
      }
      if (m_nowArtwork != nullptr && !m_barArtKey.empty()) {
        updateArtworkImage(*m_nowArtwork, "");
        if (m_nowArtworkPlaceholder != nullptr) {
          m_nowArtworkPlaceholder->setVisible(true);
        }
        m_barArtKey.clear();
        m_barArtPath.clear();
      }
    }

    const bool playing = m_playback.state == PlayState::Play;
    m_playPauseButton->setGlyph(playing ? "player-pause-filled" : "player-play-filled");
    m_playPauseButton->setTooltip(playing ? "Pause — click to pause the current track"
                                          : "Play — click to play or resume the current track");

    if (m_shuffleButton != nullptr) {
      m_shuffleButton->setSelected(m_playback.random);
      m_shuffleButton->setTooltip(m_playback.random
                                      ? "Shuffle: on — tracks play in random order; click to turn shuffle off"
                                      : "Shuffle: off — tracks play in queue order; click to turn shuffle on");
    }
    if (m_repeatButton != nullptr) {
      const int mode = repeatModeOf(m_playback);
      m_repeatButton->setSelected(mode != 0);
      m_repeatButton->setGlyph(mode == 3 ? "player-stop-filled" : mode == 2 ? "repeat-once" : "repeat");
      m_repeatButton->setTooltip(
          mode == 3 ? "Repeat: stop after track — playback stops when this track ends; click to change mode"
          : mode == 2     ? "Repeat: one track — repeat the current track; click to change mode"
          : mode == 1     ? "Repeat: all — repeat the whole queue; click to change mode"
                          : "Repeat: off — click to repeat the queue or the current track");
    }
    if (m_consumeButton != nullptr) {
      m_consumeButton->setSelected(m_playback.consume != 0);
      m_consumeButton->setTooltip(
          m_playback.consume == 2
              ? "Consume: oneshot — the next played track is removed from the queue, then consume turns off; click to turn off"
          : m_playback.consume == 1
              ? "Consume: on — each played track is removed from the queue when it finishes; click to turn off"
              : "Consume: off — played tracks stay in the queue; click to turn consume on");
    }
    if (m_queueButton != nullptr) {
      m_queueButton->setSelected(m_page == Page::Queue);
    }
    if (m_volumeButton != nullptr) {
      m_volumeButton->setEnabled(m_playback.volume >= 0);
      m_volumeButton->setGlyph(m_playback.volume <= 0 ? "volume-off"
                                  : m_playback.volume < 50 ? "volume"
                                  : m_playback.volume < 100 ? "volume-2"
                                                           : "volume-3");
    }

    double total = m_playback.totalSeconds;
    if (total <= 0.0 && current != nullptr) {
      total = current->durationSeconds;
    }
    const double elapsed = m_playback.elapsedSeconds;
    const float progress = total > 0.0 ? std::clamp(static_cast<float>(elapsed / total), 0.0F, 1.0F) : 0.0F;
    m_progressBar->setValue(static_cast<double>(progress) * 1000.0);
    if (m_timeLabel != nullptr) {
      m_timeLabel->setText(formatTime(elapsed));
    }
    if (m_durationLabel != nullptr) {
      m_durationLabel->setText(formatTime(total));
    }
    if (m_mpris != nullptr) {
      MprisState mprisState;
      mprisState.connected = m_playback.connected || m_playback.mock;
      mprisState.playbackStatus = m_playback.state == PlayState::Play ? "Playing"
                                  : m_playback.state == PlayState::Pause ? "Paused"
                                                                        : "Stopped";
      const int loopMode = repeatModeOf(m_playback);
      mprisState.loopStatus = loopMode == 1 ? "Playlist" : loopMode == 2 ? "Track" : "None";
      mprisState.shuffle = m_playback.random;
      mprisState.volumeKnown = m_playback.volume >= 0;
      mprisState.volume = mprisState.volumeKnown ? m_playback.volume / 100.0 : 0.0;
      mprisState.positionSeconds = elapsed;
      mprisState.lengthSeconds = total;
      if (current != nullptr) {
        mprisState.trackId = "/org/mpris/MediaPlayer2/Track/" + artCacheFileName(current->uri).substr(0, 16);
        mprisState.title = current->displayTitle();
        mprisState.artist = current->displayArtist();
        mprisState.album = current->album;
        if (!m_barArtPath.empty()) {
          std::string url = "file://";
          static constexpr char kHex[] = "0123456789ABCDEF";
          for (const char c : m_barArtPath) {
            if (c == ' ' || c == '#' || c == '?') {
              const auto byte = static_cast<unsigned char>(c);
              url += '%';
              url += kHex[(byte >> 4) & 0xF];
              url += kHex[byte & 0xF];
            } else {
              url += c;
            }
          }
          mprisState.artUrl = std::move(url);
        }
      }
      m_mpris->notifyState(mprisState);
    }
    syncNowPlaying();
  }

  void Application::syncNowPlaying() {
    if (m_page != Page::NowPlaying) {
      return;
    }
    const Track* current = nullptr;
    if (m_npOverrideTrack.has_value()) {
      current = &*m_npOverrideTrack;
    } else if (m_playback.current.has_value()) {
      current = &*m_playback.current;
    } else if (m_playback.songPos >= 0 && m_playback.songPos < static_cast<int>(m_playback.queue.size())) {
      current = &m_playback.queue[static_cast<std::size_t>(m_playback.songPos)];
    }
    if (current == nullptr) {
      if (!m_npUri.empty()) {
        m_npUri.clear();
        requestRebuild();
      }
      return;
    }
    if (current->uri != m_npUri) {
      // Metadata rows are built per track; rebuild to refresh them.
      m_npUri = current->uri;
      requestRebuild();
      return;
    }
    if (m_npArtwork != nullptr) {
      const std::string key = current->uri;
      const std::string path = artPathForKey(key);
      if (key != m_npArtKey || path != m_npArtPath) {
        updateArtworkImage(*m_npArtwork, key);
        if (m_npArtPlaceholder != nullptr) {
          m_npArtPlaceholder->setVisible(path.empty());
        }
        m_npArtKey = key;
        m_npArtPath = path;
      }
    }
  }

} // namespace mpdplayer
