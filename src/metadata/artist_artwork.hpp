#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace mpdplayer {

  struct ArtistArtworkUpdate {
    std::string artist;
    std::string path;
    bool ok = false;
  };

  // Picks picture_big from a Deezer /search/artist response: the first
  // result whose name matches (case/whitespace-insensitively), else
  // nullopt. Ambiguous or malformed responses yield nullopt rather than
  // a wrong artist's photo.
  [[nodiscard]] std::optional<std::string> pickArtistPicture(std::string_view searchJson, std::string_view artistName);

  // Independent of the UI and of MPD: searches Deezer for artist photos,
  // downloads and caches them on disk, and remembers definitive misses
  // (persisted) so unknown artists are not re-queried every session.
  // Runs lookups on its own thread; results arrive via the callback,
  // which may be invoked from that thread.
  class ArtistArtworkProvider {
  public:
    using Callback = std::function<void(ArtistArtworkUpdate)>;

    ArtistArtworkProvider();
    ~ArtistArtworkProvider();
    ArtistArtworkProvider(const ArtistArtworkProvider&) = delete;
    ArtistArtworkProvider& operator=(const ArtistArtworkProvider&) = delete;

    void setCallback(Callback callback);
    void setEnabled(bool enabled);
    [[nodiscard]] bool enabled() const noexcept { return m_enabled.load(); }

    // UI thread. Returns the cached path (memory or disk) without network.
    [[nodiscard]] std::optional<std::string> cachedPath(const std::string& artistName);
    // UI thread. Enqueues a lookup unless already cached, known-missing,
    // in flight, or in failure cooldown.
    void request(const std::string& artistName);

  private:
    void threadLoop();
    void fetch(const std::string& artistName);
    [[nodiscard]] std::filesystem::path cacheDir() const;
    [[nodiscard]] std::filesystem::path cacheFileFor(const std::string& artistName) const;
    void loadNegativeCache();
    void persistNegative(const std::string& artistName);

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<std::string> m_jobs;
    std::unordered_map<std::string, std::string> m_cached;
    std::unordered_set<std::string> m_negative;
    std::unordered_set<std::string> m_inFlight;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_cooldownUntil;
    Callback m_callback;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_enabled{true};
    std::thread m_thread;
  };

} // namespace mpdplayer
