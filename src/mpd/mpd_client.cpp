#include "mpd/mpd_client.hpp"

#include <mpd/client.h>

#include <algorithm>
#include <format>
#include <utility>

namespace mpdplayer {

  namespace {

    std::string tagOr(const mpd_song* song, mpd_tag_type type, const char* fallback = "") {
      const char* value = mpd_song_get_tag(song, type, 0);
      return value != nullptr ? value : fallback;
    }

    Track trackFromSong(const mpd_song* song) {
      Track track;
      const char* uri = mpd_song_get_uri(song);
      track.uri = uri != nullptr ? uri : "";
      const char* realUri = mpd_song_get_real_uri(song);
      track.realUri = realUri != nullptr ? realUri : "";
      track.title = tagOr(song, MPD_TAG_TITLE);
      track.artist = tagOr(song, MPD_TAG_ARTIST);
      track.albumArtist = tagOr(song, MPD_TAG_ALBUM_ARTIST);
      track.album = tagOr(song, MPD_TAG_ALBUM);
      track.date = tagOr(song, MPD_TAG_DATE);
      track.trackNumber = parseLeadingInt(tagOr(song, MPD_TAG_TRACK));
      track.discNumber = parseLeadingInt(tagOr(song, MPD_TAG_DISC));
      const unsigned durationMs = mpd_song_get_duration_ms(song);
      track.durationSeconds = static_cast<double>(durationMs) / 1000.0;
      if (track.durationSeconds <= 0.0) {
        track.durationSeconds = static_cast<double>(mpd_song_get_duration(song));
      }
      track.pos = static_cast<int>(mpd_song_get_pos(song));
      track.id = static_cast<int>(mpd_song_get_id(song));
      if (track.title.empty()) {
        // Fall back to the file name for untagged files.
        const std::size_t slash = track.uri.find_last_of('/');
        track.title = slash == std::string::npos ? track.uri : track.uri.substr(slash + 1);
      }
      return track;
    }

    std::vector<Track> recvAllSongs(mpd_connection* connection) {
      std::vector<Track> tracks;
      while (mpd_entity* entity = mpd_recv_entity(connection)) {
        if (mpd_entity_get_type(entity) == MPD_ENTITY_TYPE_SONG) {
          if (const mpd_song* song = mpd_entity_get_song(entity)) {
            tracks.push_back(trackFromSong(song));
          }
        }
        mpd_entity_free(entity);
      }
      return tracks;
    }

  } // namespace

  MpdClient::~MpdClient() { disconnect(); }

  bool MpdClient::connect(const std::string& host, unsigned port, const std::string& password, unsigned timeoutMs,
                          std::string& error) {
    disconnect();
    m_host = host;
    m_port = port;
    m_connection = mpd_connection_new(host.c_str(), port, timeoutMs);
    if (m_connection == nullptr) {
      error = "failed to allocate MPD connection";
      return false;
    }
    if (mpd_connection_get_error(m_connection) != MPD_ERROR_SUCCESS) {
      error = errorMessage();
      disconnect();
      return false;
    }
    if (!password.empty() && !mpd_run_password(m_connection, password.c_str())) {
      error = errorMessage();
      disconnect();
      return false;
    }
    // One larger chunk keeps albumart round-trips small; the fetch loop still
    // walks offsets until a short chunk arrives.
    (void)mpd_run_binarylimit(m_connection, 65536);
    return ensureOk(error);
  }

  void MpdClient::disconnect() {
    if (m_connection != nullptr) {
      mpd_connection_free(m_connection);
      m_connection = nullptr;
    }
  }

  bool MpdClient::hasError() const {
    return m_connection != nullptr && mpd_connection_get_error(m_connection) != MPD_ERROR_SUCCESS;
  }

  std::string MpdClient::errorMessage() const {
    if (m_connection == nullptr) {
      return "not connected to MPD";
    }
    // mpd_connection_get_error_message() asserts when no error is set, and
    // some failed picture reads report -1 without setting one.
    if (mpd_connection_get_error(m_connection) == MPD_ERROR_SUCCESS) {
      return "MPD command failed";
    }
    const char* message = mpd_connection_get_error_message(m_connection);
    return message != nullptr && message[0] != '\0' ? message : "MPD connection error";
  }

  bool MpdClient::ensureOk(std::string& error) {
    if (m_connection == nullptr) {
      error = "not connected to MPD";
      return false;
    }
    if (mpd_connection_get_error(m_connection) != MPD_ERROR_SUCCESS) {
      error = errorMessage();
      return false;
    }
    return true;
  }

  bool MpdClient::fetchLibrary(LibrarySnapshot& out, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    // listallinfo over the whole music directory: a bare `search` is rejected
    // by MPD ("too few arguments"), and this returns every song in one pass.
    if (!mpd_send_list_all_meta(m_connection, "")) {
      error = errorMessage();
      return false;
    }
    out.allTracks = recvAllSongs(m_connection);
    (void)mpd_response_finish(m_connection);
    if (!ensureOk(error)) {
      return false;
    }
    std::ranges::sort(out.allTracks, [](const Track& a, const Track& b) { return a.uri < b.uri; });
    out.albums = groupTracksIntoAlbums(out.allTracks);

    out.playlists.clear();
    if (mpd_send_list_playlists(m_connection)) {
      while (mpd_pair* pair = mpd_recv_pair(m_connection)) {
        if (pair->name != nullptr && pair->value != nullptr && std::string_view(pair->name) == "playlist") {
          out.playlists.push_back(PlaylistInfo{.name = pair->value});
        }
        mpd_return_pair(m_connection, pair);
      }
      (void)mpd_response_finish(m_connection);
    }
    out.connected = true;
    out.mock = false;
    out.error.clear();
    return ensureOk(error);
  }

  bool MpdClient::fetchPlayback(PlaybackSnapshot& out, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    const mpd_status* status = mpd_run_status(m_connection);
    if (status == nullptr) {
      error = errorMessage();
      return false;
    }
    out = PlaybackSnapshot{};
    out.connected = true;
    out.mock = false;
    switch (mpd_status_get_state(status)) {
    case MPD_STATE_PLAY:
      out.state = PlayState::Play;
      break;
    case MPD_STATE_PAUSE:
      out.state = PlayState::Pause;
      break;
    case MPD_STATE_STOP:
      out.state = PlayState::Stop;
      break;
    default:
      out.state = PlayState::Unknown;
      break;
    }
    out.elapsedSeconds = static_cast<double>(mpd_status_get_elapsed_ms(status)) / 1000.0;
    out.totalSeconds = static_cast<double>(mpd_status_get_total_time(status));
    out.songPos = static_cast<int>(mpd_status_get_song_pos(status));
    out.songId = static_cast<int>(mpd_status_get_song_id(status));
    out.queueLength = static_cast<int>(mpd_status_get_queue_length(status));
    out.queueVersion = static_cast<int>(mpd_status_get_queue_version(status));
    out.volume = mpd_status_get_volume(status);
    out.repeat = mpd_status_get_repeat(status);
    out.random = mpd_status_get_random(status);
    out.single = static_cast<int>(mpd_status_get_single_state(status));
    out.consume = static_cast<int>(mpd_status_get_consume_state(status));
    out.crossfade = static_cast<int>(mpd_status_get_crossfade(status));
    out.mixrampDb = mpd_status_get_mixrampdb(status);
    out.mixrampDelay = static_cast<float>(mpd_status_get_mixrampdelay(status));
    out.updatingDb = static_cast<int>(mpd_status_get_update_id(status));
    out.serverHost = m_host;
    out.serverPort = m_port;
    out.serverVersion = serverVersion();
    mpd_status_free(const_cast<mpd_status*>(status));

    if (mpd_song* current = mpd_run_current_song(m_connection)) {
      Track track = trackFromSong(current);
      if (out.totalSeconds <= 0.0) {
        out.totalSeconds = track.durationSeconds;
      }
      out.current = std::move(track);
      mpd_song_free(current);
    } else if (!ensureOk(error)) {
      return false;
    }

    if (!mpd_send_list_queue_meta(m_connection)) {
      error = errorMessage();
      return false;
    }
    out.queue = recvAllSongs(m_connection);
    (void)mpd_response_finish(m_connection);
    if (!ensureOk(error)) {
      return false;
    }
    // list_queue_meta reports positions; keep the server order explicit.
    std::ranges::sort(out.queue, [](const Track& a, const Track& b) { return a.pos < b.pos; });
    // ReplayGain mode has its own query; failure here is not fatal.
    out.replayGain = static_cast<int>(mpd_run_replay_gain_status(m_connection));
    if (mpd_connection_get_error(m_connection) != MPD_ERROR_SUCCESS) {
      mpd_connection_clear_error(m_connection);
      out.replayGain = -1;
    }
    out.error.clear();
    return true;
  }

  bool MpdClient::fetchPlaylistTracks(const std::string& name, std::vector<Track>& out, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    if (!mpd_send_list_playlist_meta(m_connection, name.c_str())) {
      error = errorMessage();
      return false;
    }
    out = recvAllSongs(m_connection);
    (void)mpd_response_finish(m_connection);
    return ensureOk(error);
  }

  bool MpdClient::fetchFolderListing(const std::string& path, FolderListing& out, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    if (!mpd_send_list_meta(m_connection, path.c_str())) {
      error = errorMessage();
      return false;
    }
    out = FolderListing{};
    out.path = path;
    while (mpd_entity* entity = mpd_recv_entity(m_connection)) {
      switch (mpd_entity_get_type(entity)) {
      case MPD_ENTITY_TYPE_DIRECTORY: {
        if (const mpd_directory* directory = mpd_entity_get_directory(entity)) {
          if (const char* dirPath = mpd_directory_get_path(directory)) {
            out.subfolders.emplace_back(dirPath);
          }
        }
        break;
      }
      case MPD_ENTITY_TYPE_SONG: {
        if (const mpd_song* song = mpd_entity_get_song(entity)) {
          out.tracks.push_back(trackFromSong(song));
        }
        break;
      }
      default:
        break;
      }
      mpd_entity_free(entity);
    }
    (void)mpd_response_finish(m_connection);
    if (!ensureOk(error)) {
      return false;
    }
    std::ranges::sort(out.subfolders, [](const std::string& a, const std::string& b) {
      return folderDisplayName(a) < folderDisplayName(b);
    });
    std::ranges::sort(out.tracks, [](const Track& a, const Track& b) { return a.uri < b.uri; });
    return true;
  }

  bool MpdClient::fetchFolderTracks(const std::string& path, std::vector<Track>& out, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    // The root folder is the empty path: `search base ""` is rejected by MPD
    // ("Bad URI") and a bare `search` has too few arguments, so list the
    // whole database instead, mirroring fetchLibrary.
    const bool sent = path.empty()
        ? mpd_send_list_all_meta(m_connection, "")
        : mpd_search_db_songs(m_connection, false) &&
              mpd_search_add_base_constraint(m_connection, MPD_OPERATOR_DEFAULT, path.c_str()) &&
              mpd_search_commit(m_connection);
    if (!sent) {
      error = errorMessage();
      return false;
    }
    out = recvAllSongs(m_connection);
    (void)mpd_response_finish(m_connection);
    if (!ensureOk(error)) {
      return false;
    }
    std::ranges::sort(out, [](const Track& a, const Track& b) { return a.uri < b.uri; });
    return true;
  }

  bool MpdClient::fetchEmbeddedArtwork(const std::string& uri, std::vector<std::uint8_t>& out, std::string& error) {
    return fetchPicture(uri, true, out, error);
  }

  bool MpdClient::fetchArtwork(const std::string& uri, std::vector<std::uint8_t>& out, std::string& error) {
    return fetchPicture(uri, false, out, error);
  }

  bool MpdClient::fetchPicture(const std::string& uri, bool embedded, std::vector<std::uint8_t>& out,
                               std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    out.clear();
    constexpr std::size_t kChunk = 65536;
    constexpr std::size_t kMaxArt = 8U * 1024U * 1024U;
    const auto runPicture = embedded ? mpd_run_readpicture : mpd_run_albumart;
    std::vector<std::uint8_t> buffer(kChunk);
    unsigned offset = 0;
    for (;;) {
      const int count = runPicture(m_connection, uri.c_str(), offset, buffer.data(), buffer.size());
      if (count < 0) {
        error = errorMessage();
        // A failure after at least one full chunk (e.g. probing past the
        // exact end of the picture) still leaves a usable image.
        if (!out.empty() && offset > 0) {
          break;
        }
        return false;
      }
      if (count == 0) {
        break;
      }
      out.insert(out.end(), buffer.begin(), buffer.begin() + count);
      offset += static_cast<unsigned>(count);
      if (out.size() > kMaxArt) {
        error = "artwork too large";
        return false;
      }
      if (static_cast<std::size_t>(count) < kChunk) {
        break;
      }
    }
    if (out.empty()) {
      error = embedded ? "no embedded picture" : "MPD returned no artwork";
      return false;
    }
    return true;
  }

  bool MpdClient::togglePause(std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    // Toggling pause is a no-op while stopped (e.g. tracks were added to an
    // empty queue): like other players, Play then starts playback instead.
    const mpd_status* status = mpd_run_status(m_connection);
    if (status == nullptr) {
      error = errorMessage();
      return false;
    }
    const bool stopped = mpd_status_get_state(status) == MPD_STATE_STOP;
    mpd_status_free(const_cast<mpd_status*>(status));
    if (!ensureOk(error)) {
      return false;
    }
    const bool ok = stopped ? mpd_run_play(m_connection) : mpd_run_toggle_pause(m_connection);
    if (ok) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setVolume(int volume, std::string& error) {
    const auto clamped = static_cast<unsigned>(std::clamp(volume, 0, 100));
    if (ensureOk(error) && mpd_run_set_volume(m_connection, clamped)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setRandom(bool random, std::string& error) {
    if (ensureOk(error) && mpd_run_random(m_connection, random)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setRepeatMode(int mode, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    bool ok = false;
    if (mode == 2) {
      ok = mpd_run_repeat(m_connection, true) && mpd_run_single_state(m_connection, MPD_SINGLE_ON);
    } else if (mode == 3) {
      ok = mpd_run_repeat(m_connection, false) && mpd_run_single_state(m_connection, MPD_SINGLE_ONESHOT);
    } else if (mode == 1) {
      ok = mpd_run_single_state(m_connection, MPD_SINGLE_OFF) && mpd_run_repeat(m_connection, true);
    } else {
      ok = mpd_run_single_state(m_connection, MPD_SINGLE_OFF) && mpd_run_repeat(m_connection, false);
    }
    if (ok) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  std::string MpdClient::serverVersion() const {
    if (m_connection == nullptr) {
      return {};
    }
    const unsigned* version = mpd_connection_get_server_version(m_connection);
    if (version == nullptr) {
      return {};
    }
    return std::format("{}.{}.{}", version[0], version[1], version[2]);
  }

  bool MpdClient::startRescan(std::string& error) {
    if (ensureOk(error) && mpd_run_rescan(m_connection, nullptr) != 0) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::fetchOutputs(std::vector<AudioOutputInfo>& out, std::string& error) {
    if (!ensureOk(error)) {
      return false;
    }
    if (!mpd_send_outputs(m_connection)) {
      error = errorMessage();
      return false;
    }
    out.clear();
    while (mpd_output* output = mpd_recv_output(m_connection)) {
      AudioOutputInfo info;
      info.id = static_cast<int>(mpd_output_get_id(output));
      if (const char* name = mpd_output_get_name(output)) {
        info.name = name;
      }
      if (const char* plugin = mpd_output_get_plugin(output)) {
        info.plugin = plugin;
      }
      info.enabled = mpd_output_get_enabled(output);
      out.push_back(std::move(info));
      mpd_output_free(output);
    }
    (void)mpd_response_finish(m_connection);
    return ensureOk(error);
  }

  bool MpdClient::setOutputEnabled(unsigned id, bool enabled, std::string& error) {
    const bool ok = enabled ? mpd_run_enable_output(m_connection, id) : mpd_run_disable_output(m_connection, id);
    if (ensureOk(error) && ok) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setConsumeState(int state, std::string& error) {
    if (ensureOk(error) && mpd_run_consume_state(m_connection, static_cast<mpd_consume_state>(state))) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setCrossfade(int seconds, std::string& error) {
    const auto clamped = static_cast<unsigned>(std::clamp(seconds, 0, 60));
    if (ensureOk(error) && mpd_run_crossfade(m_connection, clamped)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setReplayGainMode(int mode, std::string& error) {
    if (ensureOk(error) && mpd_run_replay_gain_mode(m_connection, static_cast<mpd_replay_gain_mode>(mode))) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setMixRampDb(float db, std::string& error) {
    if (ensureOk(error) && mpd_run_mixrampdb(m_connection, db)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::setMixRampDelay(float seconds, std::string& error) {
    if (ensureOk(error) && mpd_run_mixrampdelay(m_connection, seconds)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::shuffleQueue(std::string& error) {
    if (ensureOk(error) && mpd_run_shuffle(m_connection)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::playNext(std::string& error) {
    if (ensureOk(error) && mpd_run_next(m_connection)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::playPrevious(std::string& error) {
    if (ensureOk(error) && mpd_run_previous(m_connection)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::seekCurrent(double seconds, std::string& error) {
    const auto target = seconds < 0.0 ? 0U : static_cast<unsigned>(seconds);
    if (ensureOk(error) && mpd_run_seek_current(m_connection, target, false)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::playPos(unsigned pos, std::string& error) {
    if (ensureOk(error) && mpd_run_play_pos(m_connection, pos)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::addUri(const std::string& uri, std::string& error) {
    if (ensureOk(error) && mpd_run_add(m_connection, uri.c_str())) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::clearQueue(std::string& error) {
    if (ensureOk(error) && mpd_run_clear(m_connection)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::deletePos(unsigned pos, std::string& error) {
    if (ensureOk(error) && mpd_run_delete(m_connection, pos)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::movePos(unsigned from, unsigned to, std::string& error) {
    if (ensureOk(error) && mpd_run_move(m_connection, from, to)) {
      return true;
    }
    error = errorMessage();
    return false;
  }

  bool MpdClient::loadPlaylist(const std::string& name, std::string& error) {
    if (ensureOk(error) && mpd_run_load(m_connection, name.c_str())) {
      return true;
    }
    error = errorMessage();
    return false;
  }

} // namespace mpdplayer
