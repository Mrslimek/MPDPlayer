#include "system/mpris_server.hpp"

#include "core/log.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace mpdplayer {

  namespace {

    constexpr Logger kLog("mpris");
    constexpr const char* kObjectPath = "/org/mpris/MediaPlayer2";
    constexpr const char* kBusName = "org.mpris.MediaPlayer2.sirinia";
    constexpr const char* kRootInterface = "org.mpris.MediaPlayer2";
    constexpr const char* kPlayerInterface = "org.mpris.MediaPlayer2.Player";
    constexpr const char* kPropertiesInterface = "org.freedesktop.DBus.Properties";

    constexpr const char* kIntrospectionXml = R"XML(
<node>
  <interface name="org.mpris.MediaPlayer2">
    <method name="Raise"/>
    <method name="Quit"/>
    <property name="CanRaise" type="b" access="read"/>
    <property name="CanQuit" type="b" access="read"/>
    <property name="Identity" type="s" access="read"/>
    <property name="DesktopEntry" type="s" access="read"/>
    <property name="SupportedUriSchemes" type="as" access="read"/>
    <property name="SupportedMimeTypes" type="as" access="read"/>
  </interface>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="Next"/>
    <method name="Previous"/>
    <method name="Pause"/>
    <method name="PlayPause"/>
    <method name="Stop"/>
    <method name="Play"/>
    <method name="Seek">
      <arg type="x" direction="in"/>
    </method>
    <method name="SetPosition">
      <arg type="o" direction="in"/>
      <arg type="x" direction="in"/>
    </method>
    <method name="OpenUri">
      <arg type="s" direction="in"/>
    </method>
    <signal name="Seeked">
      <arg type="x"/>
    </signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="LoopStatus" type="s" access="readwrite"/>
    <property name="Rate" type="d" access="readwrite"/>
    <property name="Shuffle" type="b" access="readwrite"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="Volume" type="d" access="readwrite"/>
    <property name="Position" type="x" access="read"/>
    <property name="MinimumRate" type="d" access="read"/>
    <property name="MaximumRate" type="d" access="read"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
    <property name="CanPlay" type="b" access="read"/>
    <property name="CanPause" type="b" access="read"/>
    <property name="CanSeek" type="b" access="read"/>
    <property name="CanControl" type="b" access="read"/>
  </interface>
</node>
)XML";

    bool canPlayOf(const MprisState& state) { return state.connected; }
    bool canPauseOf(const MprisState& state) { return state.connected && state.playbackStatus == "Playing"; }
    bool canSeekOf(const MprisState& state) { return state.connected && state.lengthSeconds > 0.0; }
    bool canGoOf(const MprisState& state) { return state.connected && !state.trackId.empty(); }

    bool metadataDiffers(const MprisState& a, const MprisState& b) {
      return a.trackId != b.trackId || a.title != b.title || a.artist != b.artist || a.album != b.album ||
             a.artUrl != b.artUrl || a.lengthSeconds != b.lengthSeconds;
    }

  } // namespace

  MprisServer::MprisServer() = default;

  MprisServer::~MprisServer() { stop(); }

  void MprisServer::setActions(MprisActions actions) { m_actions = std::move(actions); }

  bool MprisServer::start() {
    if (m_running || m_thread.joinable()) {
      return m_running;
    }
    auto ready = std::make_shared<std::promise<bool>>();
    std::future<bool> future = ready->get_future();
    m_thread = std::thread([this, ready] { threadMain(ready); });
    if (future.wait_for(std::chrono::seconds(3)) != std::future_status::ready) {
      kLog.warn("MPRIS: timed out connecting to the session bus");
      stop();
      return false;
    }
    m_running = future.get();
    return m_running;
  }

  void MprisServer::stop() {
    if (!m_thread.joinable()) {
      return;
    }
    if (m_loop != nullptr) {
      g_main_loop_quit(m_loop);
    }
    m_thread.join();
    m_running = false;
  }

  void MprisServer::nameAcquired(GDBusConnection*, const gchar* name, gpointer) {
    kLog.info("MPRIS name acquired: {}", name);
  }

  void MprisServer::nameLost(GDBusConnection*, const gchar* name, gpointer) {
    kLog.warn("MPRIS name lost: {}", name);
  }

  void MprisServer::threadMain(std::shared_ptr<std::promise<bool>> ready) {
    GError* error = nullptr;
    m_loop = g_main_loop_new(nullptr, FALSE);
    m_connection = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (m_connection == nullptr) {
      kLog.warn("MPRIS: no session bus ({})", error != nullptr ? error->message : "unknown error");
      if (error != nullptr) {
        g_error_free(error);
      }
      g_main_loop_unref(m_loop);
      m_loop = nullptr;
      ready->set_value(false);
      return;
    }

    GError* xmlError = nullptr;
    GDBusNodeInfo* nodeInfo = g_dbus_node_info_new_for_xml(kIntrospectionXml, &xmlError);
    if (nodeInfo == nullptr) {
      kLog.warn("MPRIS: bad introspection XML ({})", xmlError != nullptr ? xmlError->message : "unknown error");
      if (xmlError != nullptr) {
        g_error_free(xmlError);
      }
      g_object_unref(m_connection);
      m_connection = nullptr;
      g_main_loop_unref(m_loop);
      m_loop = nullptr;
      ready->set_value(false);
      return;
    }

    static const GDBusInterfaceVTable kVTable = {&MprisServer::methodCall, &MprisServer::getProperty,
                                                 &MprisServer::setProperty,
                                                 {nullptr, nullptr, nullptr, nullptr}};
    struct Registration {
      const char* interfaceName;
      guint* slot;
    };
    Registration registrations[] = {
        {kRootInterface, &m_rootRegistration},
        {kPlayerInterface, &m_playerRegistration},
    };
    for (const auto& registration : registrations) {
      GDBusInterfaceInfo* interfaceInfo = g_dbus_node_info_lookup_interface(nodeInfo, registration.interfaceName);
      if (interfaceInfo == nullptr) {
        continue;
      }
      GError* regError = nullptr;
      *registration.slot = g_dbus_connection_register_object(m_connection, kObjectPath, interfaceInfo, &kVTable, this,
                                                             nullptr, &regError);
      if (*registration.slot == 0) {
        kLog.warn("MPRIS: failed to register {} ({})", registration.interfaceName,
                  regError != nullptr ? regError->message : "unknown error");
      }
      if (regError != nullptr) {
        g_error_free(regError);
      }
    }
    g_dbus_node_info_unref(nodeInfo);

    m_ownerId = g_bus_own_name(G_BUS_TYPE_SESSION, kBusName, G_BUS_NAME_OWNER_FLAGS_NONE, nullptr,
                               &MprisServer::nameAcquired, &MprisServer::nameLost, this, nullptr);
    ready->set_value(true);
    g_main_loop_run(m_loop);

    if (m_ownerId != 0) {
      g_bus_unown_name(m_ownerId);
      m_ownerId = 0;
    }
    if (m_connection != nullptr) {
      if (m_rootRegistration != 0) {
        g_dbus_connection_unregister_object(m_connection, m_rootRegistration);
        m_rootRegistration = 0;
      }
      if (m_playerRegistration != 0) {
        g_dbus_connection_unregister_object(m_connection, m_playerRegistration);
        m_playerRegistration = 0;
      }
      g_object_unref(m_connection);
      m_connection = nullptr;
    }
    g_main_loop_unref(m_loop);
    m_loop = nullptr;
  }

  MprisState MprisServer::snapshot() const {
    std::lock_guard lock(m_mutex);
    return m_state;
  }

  double MprisServer::livePositionSeconds(const MprisState& state) const {
    double position = state.positionSeconds;
    if (state.playbackStatus == "Playing") {
      std::lock_guard lock(m_mutex);
      position += std::chrono::duration<double>(std::chrono::steady_clock::now() - m_positionStamp).count();
    }
    if (state.lengthSeconds > 0.0) {
      position = std::min(position, state.lengthSeconds);
    }
    return std::max(0.0, position);
  }

  GVariant* MprisServer::metadataVariant(const MprisState& state) const {
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    const auto addString = [&builder](const char* key, const std::string& value) {
      if (!value.empty()) {
        g_variant_builder_add(&builder, "{sv}", key, g_variant_new_string(value.c_str()));
      }
    };
    if (!state.trackId.empty()) {
      g_variant_builder_add(&builder, "{sv}", "mpris:trackid", g_variant_new_object_path(state.trackId.c_str()));
    }
    if (state.lengthSeconds > 0.0) {
      g_variant_builder_add(&builder, "{sv}", "length",
                            g_variant_new_int64(static_cast<gint64>(std::llround(state.lengthSeconds * 1000000.0))));
    }
    addString("xesam:title", state.title);
    addString("xesam:album", state.album);
    addString("mpris:artUrl", state.artUrl);
    if (!state.artist.empty()) {
      const char* artists[] = {state.artist.c_str(), nullptr};
      g_variant_builder_add(&builder, "{sv}", "xesam:artist", g_variant_new_strv(artists, 1));
    }
    return g_variant_builder_end(&builder);
  }

  GVariant* MprisServer::playerProperty(const std::string& name, const MprisState& state) const {
    if (name == "PlaybackStatus") {
      return g_variant_new_string(state.playbackStatus.c_str());
    }
    if (name == "LoopStatus") {
      return g_variant_new_string(state.loopStatus.c_str());
    }
    if (name == "Rate" || name == "MinimumRate" || name == "MaximumRate") {
      return g_variant_new_double(1.0);
    }
    if (name == "Shuffle") {
      return g_variant_new_boolean(state.shuffle);
    }
    if (name == "Metadata") {
      return metadataVariant(state);
    }
    if (name == "Volume") {
      return g_variant_new_double(state.volume);
    }
    if (name == "Position") {
      return g_variant_new_int64(static_cast<gint64>(std::llround(livePositionSeconds(state) * 1000000.0)));
    }
    if (name == "CanGoNext" || name == "CanGoPrevious") {
      return g_variant_new_boolean(canGoOf(state));
    }
    if (name == "CanPlay") {
      return g_variant_new_boolean(canPlayOf(state));
    }
    if (name == "CanPause") {
      return g_variant_new_boolean(canPauseOf(state));
    }
    if (name == "CanSeek") {
      return g_variant_new_boolean(canSeekOf(state));
    }
    if (name == "CanControl") {
      return g_variant_new_boolean(state.connected);
    }
    return nullptr;
  }

  GVariant* MprisServer::rootProperty(const std::string& name) const {
    if (name == "CanRaise") {
      return g_variant_new_boolean(FALSE);
    }
    if (name == "CanQuit") {
      return g_variant_new_boolean(TRUE);
    }
    if (name == "Identity") {
      return g_variant_new_string("Sirinia");
    }
    if (name == "DesktopEntry") {
      return g_variant_new_string("sirinia");
    }
    if (name == "SupportedUriSchemes") {
      const char* schemes[] = {"file", "http", "https", nullptr};
      return g_variant_new_strv(schemes, 3);
    }
    if (name == "SupportedMimeTypes") {
      return g_variant_new_array(G_VARIANT_TYPE_STRING, nullptr, 0);
    }
    return nullptr;
  }

  void MprisServer::emitChanged(const std::vector<std::pair<std::string, GVariant*>>& changed) {
    if (m_connection == nullptr || changed.empty()) {
      for (const auto& [name, value] : changed) {
        (void)name;
        g_variant_unref(value);
      }
      return;
    }
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE("a{sv}"));
    for (const auto& [name, value] : changed) {
      // The builder takes ownership of the (floating) values.
      g_variant_builder_add(&builder, "{sv}", name.c_str(), value);
    }
    GVariant* dict = g_variant_builder_end(&builder);
    // '@' marks the dict/array args as already-built GVariants (without
    // it, g_variant_new would expect GVariantBuilder* for the 'a' types).
    GVariant* params = g_variant_new("(s@a{sv}@as)", kPlayerInterface, dict, g_variant_new_strv(nullptr, 0));
    g_dbus_connection_emit_signal(m_connection, nullptr, kObjectPath, kPropertiesInterface, "PropertiesChanged",
                                  params, nullptr);
  }

  void MprisServer::notifyState(const MprisState& state) {
    if (!m_running) {
      std::lock_guard lock(m_mutex);
      m_state = state;
      m_positionStamp = std::chrono::steady_clock::now();
      return;
    }
    std::vector<std::pair<std::string, GVariant*>> changed;
    bool emitSeeked = false;
    gint64 seekedPositionUs = 0;
    {
      std::lock_guard lock(m_mutex);
      const bool first = !m_hasEmitted;
      const auto addIf = [&changed](bool include, const char* name, GVariant* value) {
        if (include) {
          changed.emplace_back(name, value);
        } else if (value != nullptr) {
          g_variant_unref(value);
        }
      };
      const MprisState& last = m_lastEmitted;
      addIf(first || state.playbackStatus != last.playbackStatus, "PlaybackStatus",
            g_variant_new_string(state.playbackStatus.c_str()));
      addIf(first || state.loopStatus != last.loopStatus, "LoopStatus",
            g_variant_new_string(state.loopStatus.c_str()));
      addIf(first, "Rate", g_variant_new_double(1.0));
      addIf(first || state.shuffle != last.shuffle, "Shuffle", g_variant_new_boolean(state.shuffle));
      addIf(first || metadataDiffers(state, last), "Metadata", metadataVariant(state));
      addIf(first || state.volumeKnown != last.volumeKnown || std::abs(state.volume - last.volume) > 0.001, "Volume",
            g_variant_new_double(state.volume));
      addIf(first, "MinimumRate", g_variant_new_double(1.0));
      addIf(first, "MaximumRate", g_variant_new_double(1.0));
      addIf(first || canGoOf(state) != canGoOf(last), "CanGoNext", g_variant_new_boolean(canGoOf(state)));
      addIf(first || canGoOf(state) != canGoOf(last), "CanGoPrevious", g_variant_new_boolean(canGoOf(state)));
      addIf(first || canPlayOf(state) != canPlayOf(last), "CanPlay", g_variant_new_boolean(canPlayOf(state)));
      addIf(first || canPauseOf(state) != canPauseOf(last), "CanPause", g_variant_new_boolean(canPauseOf(state)));
      addIf(first || canSeekOf(state) != canSeekOf(last), "CanSeek", g_variant_new_boolean(canSeekOf(state)));
      addIf(first || state.connected != last.connected, "CanControl", g_variant_new_boolean(state.connected));
      // Position rides along every sync while playing (and whenever it
      // moved): spec-purist clients interpolate locally, but several
      // practical clients (Noctalia's widget) only advance on updates.
      const bool includePosition = first || state.playbackStatus == "Playing" ||
                                   std::abs(state.positionSeconds - last.positionSeconds) >= 1.0;
      addIf(includePosition, "Position",
            g_variant_new_int64(static_cast<gint64>(std::llround(state.positionSeconds * 1000000.0))));

      if (!first && !state.trackId.empty() && state.trackId != last.trackId) {
        // New track: rebase client clocks even if the drift check below
        // would not fire.
        emitSeeked = true;
        seekedPositionUs = static_cast<gint64>(std::llround(state.positionSeconds * 1000000.0));
      }
      if (!first && !state.trackId.empty() && state.trackId == last.trackId) {
        double expected = last.positionSeconds;
        if (last.playbackStatus == "Playing") {
          expected += std::chrono::duration<double>(std::chrono::steady_clock::now() - m_positionStamp).count();
        }
        if (std::abs(expected - state.positionSeconds) > 2.0) {
          emitSeeked = true;
          seekedPositionUs = static_cast<gint64>(std::llround(state.positionSeconds * 1000000.0));
        }
      }
      m_state = state;
      m_lastEmitted = state;
      m_hasEmitted = true;
      m_positionStamp = std::chrono::steady_clock::now();
    }
    emitChanged(changed);
    if (emitSeeked && m_connection != nullptr) {
      g_dbus_connection_emit_signal(m_connection, nullptr, kObjectPath, kPlayerInterface, "Seeked",
                                    g_variant_new("(x)", seekedPositionUs), nullptr);
    }
  }

  void MprisServer::methodCall(GDBusConnection*, const gchar*, const gchar*, const gchar* interfaceName,
                               const gchar* methodName, GVariant* parameters, GDBusMethodInvocation* invocation,
                               gpointer userData) {
    static_cast<MprisServer*>(userData)->handleMethod(interfaceName != nullptr ? interfaceName : "",
                                                      methodName != nullptr ? methodName : "", parameters,
                                                      invocation);
  }

  GVariant* MprisServer::getProperty(GDBusConnection*, const gchar*, const gchar*, const gchar* interfaceName,
                                     const gchar* propertyName, GError** error, gpointer userData) {
    auto* self = static_cast<MprisServer*>(userData);
    const std::string iface = interfaceName != nullptr ? interfaceName : "";
    const std::string name = propertyName != nullptr ? propertyName : "";
    GVariant* value = nullptr;
    if (iface == kPlayerInterface) {
      value = self->playerProperty(name, self->snapshot());
    } else if (iface == kRootInterface) {
      value = self->rootProperty(name);
    }
    if (value == nullptr) {
      g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "Unknown property %s.%s", iface.c_str(),
                  name.c_str());
    }
    return value;
  }

  gboolean MprisServer::setProperty(GDBusConnection*, const gchar*, const gchar*, const gchar* interfaceName,
                                    const gchar* propertyName, GVariant* value, GError** error, gpointer userData) {
    auto* self = static_cast<MprisServer*>(userData);
    const std::string iface = interfaceName != nullptr ? interfaceName : "";
    const std::string name = propertyName != nullptr ? propertyName : "";
    if (iface == kPlayerInterface) {
      if (name == "Volume" && self->m_actions.setVolume) {
        self->m_actions.setVolume(std::clamp(g_variant_get_double(value), 0.0, 1.0));
        return TRUE;
      }
      if (name == "LoopStatus" && self->m_actions.setLoopStatus) {
        const gchar* text = g_variant_get_string(value, nullptr);
        self->m_actions.setLoopStatus(text != nullptr ? text : "");
        return TRUE;
      }
      if (name == "Shuffle" && self->m_actions.setShuffle) {
        self->m_actions.setShuffle(g_variant_get_boolean(value) != FALSE);
        return TRUE;
      }
      if (name == "Rate") {
        return TRUE; // fixed at 1.0; accept writes as no-ops
      }
    }
    g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "Property %s.%s is not writable", iface.c_str(),
                name.c_str());
    return FALSE;
  }

  void MprisServer::handleMethod(const std::string& interfaceName, const std::string& methodName, GVariant* parameters,
                                 GDBusMethodInvocation* invocation) {
    MprisActions& actions = m_actions;
    if (interfaceName == kRootInterface) {
      if (methodName == "Raise") {
        if (actions.raise) {
          actions.raise();
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
      }
      if (methodName == "Quit") {
        if (actions.quit) {
          actions.quit();
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
        return;
      }
    } else if (interfaceName == kPlayerInterface) {
      const MprisState state = snapshot();
      const auto reply = [invocation] { g_dbus_method_invocation_return_value(invocation, nullptr); };
      if (methodName == "Play") {
        if (state.playbackStatus != "Playing" && actions.play) {
          actions.play();
        }
        reply();
        return;
      }
      if (methodName == "Pause") {
        if (state.playbackStatus == "Playing" && actions.pause) {
          actions.pause();
        }
        reply();
        return;
      }
      if (methodName == "PlayPause") {
        if (actions.playPause) {
          actions.playPause();
        }
        reply();
        return;
      }
      if (methodName == "Stop") {
        if (actions.stop) {
          actions.stop();
        }
        reply();
        return;
      }
      if (methodName == "Next") {
        if (actions.next) {
          actions.next();
        }
        reply();
        return;
      }
      if (methodName == "Previous") {
        if (actions.previous) {
          actions.previous();
        }
        reply();
        return;
      }
      if (methodName == "Seek") {
        gint64 offsetUs = 0;
        if (parameters != nullptr) {
          g_variant_get(parameters, "x", &offsetUs);
        }
        double target = livePositionSeconds(state) + static_cast<double>(offsetUs) / 1000000.0;
        target = std::max(0.0, target);
        if (state.lengthSeconds > 0.0) {
          target = std::min(target, state.lengthSeconds);
        }
        if (actions.seekTo) {
          actions.seekTo(target);
        }
        reply();
        return;
      }
      if (methodName == "SetPosition") {
        const gchar* trackPath = nullptr;
        gint64 positionUs = 0;
        if (parameters != nullptr) {
          g_variant_get(parameters, "(&ox)", &trackPath, &positionUs);
        }
        if (trackPath != nullptr && trackPath == state.trackId && actions.seekTo) {
          double target = std::max(0.0, static_cast<double>(positionUs) / 1000000.0);
          if (state.lengthSeconds > 0.0) {
            target = std::min(target, state.lengthSeconds);
          }
          actions.seekTo(target);
        }
        reply();
        return;
      }
      if (methodName == "OpenUri") {
        const gchar* uri = nullptr;
        if (parameters != nullptr) {
          g_variant_get(parameters, "(&s)", &uri);
        }
        if (actions.openUri) {
          actions.openUri(uri != nullptr ? uri : "");
        }
        reply();
        return;
      }
    }
    g_dbus_method_invocation_return_error(invocation, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "Unknown method %s.%s",
                                          interfaceName.c_str(), methodName.c_str());
  }

} // namespace mpdplayer
