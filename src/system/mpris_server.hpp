#pragma once

#include <gio/gio.h>

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mpdplayer {

  // Snapshot of player state published over MPRIS. Built on the UI
  // thread from the playback snapshot; consumed by the bus thread.
  struct MprisState {
    std::string playbackStatus = "Stopped"; // Playing | Paused | Stopped
    std::string loopStatus = "None";        // None | Playlist | Track
    bool shuffle = false;
    bool volumeKnown = false;
    double volume = 0.0; // 0.0..1.0
    double positionSeconds = 0.0;
    double lengthSeconds = -1.0;
    bool connected = false;
    std::string trackId; // object path, empty when nothing loaded
    std::string title;
    std::string artist;
    std::string album;
    std::string artUrl; // file:// URL or empty
  };

  // Player actions. Invoked on the server's bus thread; implementations
  // must be thread-safe or marshal to the UI thread themselves (the
  // application marshals everything through DeferredCall).
  struct MprisActions {
    std::function<void()> play;
    std::function<void()> pause;
    std::function<void()> playPause;
    std::function<void()> stop;
    std::function<void()> next;
    std::function<void()> previous;
    std::function<void()> quit;
    std::function<void()> raise;
    std::function<void(double)> seekTo; // absolute seconds
    std::function<void(double)> setVolume;
    std::function<void(bool)> setShuffle;
    std::function<void(const std::string&)> setLoopStatus;
    std::function<void(const std::string&)> openUri;
  };

  // Minimal MPRIS (org.mpris.MediaPlayer2) server so external clients
  // (Noctalia shell, playerctl, media keys via playerctld) can control
  // playback. Runs its own GMainLoop thread; state reads/writes are
  // mutex-guarded snapshots.
  class MprisServer {
  public:
    MprisServer();
    ~MprisServer();
    MprisServer(const MprisServer&) = delete;
    MprisServer& operator=(const MprisServer&) = delete;

    void setActions(MprisActions actions);
    // Spawns the bus thread and waits (briefly) for name ownership setup.
    // Returns false when no session bus is reachable (non-fatal).
    bool start();
    void stop();
    [[nodiscard]] bool running() const { return m_running; }

    // UI thread: publish a new state snapshot; emits PropertiesChanged
    // for changed properties and Seeked on position jumps.
    void notifyState(const MprisState& state);

  private:
    void threadMain(std::shared_ptr<std::promise<bool>> ready);
    [[nodiscard]] MprisState snapshot() const;
    [[nodiscard]] double livePositionSeconds(const MprisState& state) const;
    [[nodiscard]] GVariant* metadataVariant(const MprisState& state) const;
    [[nodiscard]] GVariant* playerProperty(const std::string& name, const MprisState& state) const;
    [[nodiscard]] GVariant* rootProperty(const std::string& name) const;
    void emitChanged(const std::vector<std::pair<std::string, GVariant*>>& changed);

    static void methodCall(GDBusConnection* connection, const gchar* sender, const gchar* objectPath,
                           const gchar* interfaceName, const gchar* methodName, GVariant* parameters,
                           GDBusMethodInvocation* invocation, gpointer userData);
    static GVariant* getProperty(GDBusConnection* connection, const gchar* sender, const gchar* objectPath,
                                 const gchar* interfaceName, const gchar* propertyName, GError** error,
                                 gpointer userData);
    static gboolean setProperty(GDBusConnection* connection, const gchar* sender, const gchar* objectPath,
                                const gchar* interfaceName, const gchar* propertyName, GVariant* value,
                                GError** error, gpointer userData);
    static void nameAcquired(GDBusConnection* connection, const gchar* name, gpointer userData);
    static void nameLost(GDBusConnection* connection, const gchar* name, gpointer userData);
    void handleMethod(const std::string& interfaceName, const std::string& methodName, GVariant* parameters,
                      GDBusMethodInvocation* invocation);

    MprisActions m_actions;
    mutable std::mutex m_mutex;
    MprisState m_state;
    MprisState m_lastEmitted;
    bool m_hasEmitted = false;
    std::chrono::steady_clock::time_point m_positionStamp{};

    GMainLoop* m_loop = nullptr;
    GDBusConnection* m_connection = nullptr;
    guint m_ownerId = 0;
    guint m_rootRegistration = 0;
    guint m_playerRegistration = 0;
    std::thread m_thread;
    bool m_running = false;
  };

} // namespace mpdplayer
