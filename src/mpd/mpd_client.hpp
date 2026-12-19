#pragma once

#include "models/models.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct mpd_connection;

namespace mpdplayer {

  // Synchronous libmpdclient wrapper. Every method must be called from the
  // worker thread only; the UI never touches this directly.
  class MpdClient {
  public:
    MpdClient() = default;
    ~MpdClient();
    MpdClient(const MpdClient&) = delete;
    MpdClient& operator=(const MpdClient&) = delete;

    bool connect(const std::string& host, unsigned port, const std::string& password, unsigned timeoutMs,
                 std::string& error);
    void disconnect();
    [[nodiscard]] bool connected() const noexcept { return m_connection != nullptr; }
    [[nodiscard]] bool hasError() const;

    bool fetchLibrary(LibrarySnapshot& out, std::string& error);
    bool fetchPlayback(PlaybackSnapshot& out, std::string& error);
    bool fetchPlaylistTracks(const std::string& name, std::vector<Track>& out, std::string& error);
    // One `lsinfo` level: immediate subfolders + songs directly in `path`.
    bool fetchFolderListing(const std::string& path, FolderListing& out, std::string& error);
    // Every song under `path`, recursively (`search base`).
    bool fetchFolderTracks(const std::string& path, std::vector<Track>& out, std::string& error);
    // Embedded picture from inside the file (MPD `readpicture`).
    bool fetchEmbeddedArtwork(const std::string& uri, std::vector<std::uint8_t>& out, std::string& error);
    // External cover file beside the track (MPD `albumart`).
    bool fetchArtwork(const std::string& uri, std::vector<std::uint8_t>& out, std::string& error);

    // Play/pause toggle; from the stopped state this starts playback.
    bool togglePause(std::string& error);
    bool setVolume(int volume, std::string& error);
    bool setRandom(bool random, std::string& error);
    // mode: 0 = off, 1 = repeat queue, 2 = repeat current track,
    // 3 = stop after the current track (single oneshot).
    bool setRepeatMode(int mode, std::string& error);
    bool setConsumeState(int state, std::string& error);
    bool setCrossfade(int seconds, std::string& error);
    bool setReplayGainMode(int mode, std::string& error);
    bool setMixRampDb(float db, std::string& error);
    bool setMixRampDelay(float seconds, std::string& error);
    bool shuffleQueue(std::string& error);
    bool startRescan(std::string& error);
    bool fetchOutputs(std::vector<AudioOutputInfo>& out, std::string& error);
    bool setOutputEnabled(unsigned id, bool enabled, std::string& error);
    [[nodiscard]] std::string serverHost() const { return m_host; }
    [[nodiscard]] unsigned serverPort() const noexcept { return m_port; }
    [[nodiscard]] std::string serverVersion() const;
    bool playNext(std::string& error);
    bool playPrevious(std::string& error);
    bool seekCurrent(double seconds, std::string& error);
    bool playPos(unsigned pos, std::string& error);
    bool addUri(const std::string& uri, std::string& error);
    bool clearQueue(std::string& error);
    bool deletePos(unsigned pos, std::string& error);
    bool movePos(unsigned from, unsigned to, std::string& error);
    bool loadPlaylist(const std::string& name, std::string& error);

  private:
    [[nodiscard]] std::string errorMessage() const;
    bool ensureOk(std::string& error);
    bool fetchPicture(const std::string& uri, bool embedded, std::vector<std::uint8_t>& out, std::string& error);

    mpd_connection* m_connection = nullptr;
    std::string m_host;
    unsigned m_port = 0;
  };

} // namespace mpdplayer
