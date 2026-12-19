#pragma once

#include "models/models.hpp"
#include "mpd/mpd_client.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mpdplayer {

  // Owns the single mpd_connection on its thread and serializes every job.
  // Results reach the UI through DeferredCall, so the UI thread only ever
  // applies finished WorkerUpdates.
  class MpdWorker {
  public:
    using UpdateCallback = std::function<void(WorkerUpdate)>;

    MpdWorker();
    ~MpdWorker();
    MpdWorker(const MpdWorker&) = delete;
    MpdWorker& operator=(const MpdWorker&) = delete;

    void setUpdateCallback(UpdateCallback callback);
    void start();
    void stop();

    // All request* methods are safe to call from the UI thread.
    void requestLoad();
    void requestRefresh();
    void togglePause();
    void setVolume(int volume);
    void setShuffle(bool shuffle);
    void setRepeatMode(int mode);
    void setConsume(bool consume);
    void setCrossfade(int seconds);
    void setReplayGainMode(int mode);
    void setMixRampDb(float db);
    void setMixRampDelay(float seconds);
    void shuffleQueue();
    void startRescan();
    void loadOutputs();
    void setOutputEnabled(int id, bool enabled);
    void playNext();
    void playPrevious();
    void seekCurrent(double seconds);
    void playQueuePos(int pos);
    void deleteQueuePos(int pos);
    void moveQueuePos(int from, int to);
    void clearQueue();
    void addTrack(const std::string& uri);
    void addAndPlayTrack(const std::string& uri);
    void addAlbum(const std::vector<std::string>& uris);
    void playAlbum(const std::vector<std::string>& uris);
    void addPlaylist(const std::string& name);
    void playPlaylist(const std::string& name);
    void loadPlaylistTracks(const std::string& name);
    void loadFolder(const std::string& path);
    void addFolder(const std::string& path);
    void playFolder(const std::string& path);
    void fetchArtwork(const std::string& key, const std::string& uri, const std::string& realUri,
                      const std::filesystem::path& cachePath);

  private:
    enum class JobKind : std::uint8_t {
      Load,
      Refresh,
      Toggle,
      SetVolume,
      SetRandom,
      SetRepeatMode,
      SetConsume,
      SetCrossfade,
      SetReplayGainMode,
      SetMixRampDb,
      SetMixRampDelay,
      ShuffleQueue,
      StartRescan,
      LoadOutputs,
      SetOutputEnabled,
      Next,
      Previous,
      Seek,
      PlayPos,
      DeletePos,
      MovePos,
      Clear,
      AddTrack,
      AddAndPlayTrack,
      AddAlbum,
      PlayAlbum,
      AddPlaylist,
      PlayPlaylist,
      LoadPlaylistTracks,
      FetchArtwork,
      LoadFolder,
      AddFolder,
      PlayFolder,
    };

    struct Job {
      JobKind kind = JobKind::Refresh;
      std::string uri;
      std::string realUri;
      std::string name;
      std::string key;
      std::filesystem::path path;
      std::vector<std::string> uris;
      int a = 0;
      int b = 0;
      double seekSeconds = 0.0;
    };

    void enqueue(Job job);
    void threadLoop();
    void execute(const Job& job);
    void post(WorkerUpdate update);
    void postPlayback();
    void postLibrary();

    bool ensureRealConnection(std::string& error);
    void markDisconnected(const std::string& error);
    static bool readLocalArtwork(const std::string& uri, const std::string& realUri, std::vector<std::uint8_t>& out);

    // Mock library, used when no MPD server answers. Keeps the same job
    // semantics so every UI control still works offline.
    void initMock();
    bool mockLibrary(LibrarySnapshot& out) const;
    bool mockPlayback(PlaybackSnapshot& out);
    void mockPostPlayback();
    [[nodiscard]] std::optional<Track> findMockTrack(const std::string& uri) const;
    bool mockPlaylistTracks(const std::string& name, std::vector<Track>& out) const;
    bool mockFolderListing(const std::string& path, FolderListing& out) const;
    bool mockFolderTracks(const std::string& path, std::vector<Track>& out) const;
    void mockPostPlaybackAfter(std::function<void()> mutate) {
      mutate();
      mockPostPlayback();
    }

    UpdateCallback m_onUpdate;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_refreshQueued{false};
    std::mutex m_queueMutex;
    std::condition_variable m_queueCv;
    std::deque<Job> m_jobs;

    MpdClient m_client;
    bool m_connected = false;
    bool m_loggedConnect = false;
    bool m_mock = false;
    bool m_mockReady = false;
    std::string m_host = "localhost";
    unsigned m_port = 6600;
    std::string m_password;
    std::string m_lastError;

    LibrarySnapshot m_mockLibrary;
    std::vector<Track> m_mockQueue;
    int m_mockPos = -1;
    bool m_mockPlaying = false;
    int m_mockVolume = 50;
    bool m_mockRandom = false;
    bool m_mockRepeat = false;
    int m_mockSingleState = 0; // 0 off, 1 on, 2 oneshot
    int m_mockUpdateTicks = 0;
    std::vector<AudioOutputInfo> m_mockOutputs;
    bool m_mockConsume = false;
    int m_mockCrossfade = 0;
    int m_mockReplayGain = 0;
    float m_mockMixRampDb = 0.0F;
    float m_mockMixRampDelay = 0.0F;
    double m_mockElapsed = 0.0;
  };

} // namespace mpdplayer
