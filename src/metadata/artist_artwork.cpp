#include "metadata/artist_artwork.hpp"

#include "core/log.h"
#include "models/models.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <utility>

namespace mpdplayer {

  namespace {
    constexpr Logger kLog("artist-art");

    std::string normalizeArtistName(std::string_view name) {
      std::string out;
      out.reserve(name.size());
      bool lastWasSpace = false;
      for (const unsigned char c : name) {
        if (std::isspace(c) != 0) {
          if (!out.empty() && !lastWasSpace) {
            out.push_back(' ');
          }
          lastWasSpace = true;
          continue;
        }
        lastWasSpace = false;
        out.push_back(static_cast<char>(std::tolower(c)));
      }
      while (!out.empty() && out.back() == ' ') {
        out.pop_back();
      }
      return out;
    }

    std::string urlEncode(std::string_view value) {
      static constexpr char kHex[] = "0123456789ABCDEF";
      std::string out;
      out.reserve(value.size());
      for (const unsigned char c : value) {
        const bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_' || c == '.' || c == '~';
        if (keep) {
          out.push_back(static_cast<char>(c));
        } else {
          out.push_back('%');
          out.push_back(kHex[(c >> 4) & 0xF]);
          out.push_back(kHex[c & 0xF]);
        }
      }
      return out;
    }

    std::size_t writeToString(void* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
      auto* out = static_cast<std::string*>(userdata);
      out->append(static_cast<const char*>(ptr), size * nmemb);
      return size * nmemb;
    }

    struct HttpResult {
      bool transportOk = false;
      long status = 0;
      std::string body;
    };

    HttpResult httpGet(const std::string& url) {
      HttpResult result;
      CURL* curl = curl_easy_init();
      if (curl == nullptr) {
        return result;
      }
      curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeToString);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
      curl_easy_setopt(curl, CURLOPT_USERAGENT, "MPDPlayer/0.1 (artist artwork)");
      curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
      curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
      curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
      if (curl_easy_perform(curl) == CURLE_OK) {
        result.transportOk = true;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
      }
      curl_easy_cleanup(curl);
      return result;
    }

    struct SearchResult {
      bool parsed = false;
      std::optional<std::string> picture;
    };

    SearchResult parseArtistSearch(std::string_view searchJson, std::string_view artistName) {
      SearchResult result;
      try {
        const auto doc = nlohmann::json::parse(searchJson.begin(), searchJson.end());
        if (!doc.is_object() || !doc.contains("data") || !doc["data"].is_array()) {
          return result;
        }
        result.parsed = true;
        const std::string wanted = normalizeArtistName(artistName);
        for (const auto& item : doc["data"]) {
          if (!item.is_object() || !item.contains("name") || !item["name"].is_string()) {
            continue;
          }
          if (normalizeArtistName(item["name"].get<std::string>()) != wanted) {
            continue;
          }
          if (item.contains("picture_big") && item["picture_big"].is_string()) {
            std::string url = item["picture_big"].get<std::string>();
            if (!url.empty()) {
              result.picture = std::move(url);
            }
          }
          return result;
        }
      } catch (const std::exception&) {
        result = SearchResult{};
      }
      return result;
    }

    bool isBlank(std::string_view text) {
      return std::ranges::all_of(text, [](unsigned char c) { return std::isspace(c) != 0; });
    }

  } // namespace

  std::optional<std::string> pickArtistPicture(std::string_view searchJson, std::string_view artistName) {
    return parseArtistSearch(searchJson, artistName).picture;
  }

  ArtistArtworkProvider::ArtistArtworkProvider() {
    loadNegativeCache();
    m_running.store(true);
    m_thread = std::thread([this] { threadLoop(); });
  }

  ArtistArtworkProvider::~ArtistArtworkProvider() {
    m_running.store(false);
    m_cv.notify_all();
    if (m_thread.joinable()) {
      m_thread.join();
    }
  }

  void ArtistArtworkProvider::setCallback(Callback callback) {
    std::scoped_lock lock(m_mutex);
    m_callback = std::move(callback);
  }

  void ArtistArtworkProvider::setEnabled(bool enabled) { m_enabled.store(enabled); }

  std::filesystem::path ArtistArtworkProvider::cacheDir() const {
    std::filesystem::path base;
    if (const char* xdg = std::getenv("XDG_CACHE_HOME"); xdg != nullptr && xdg[0] != '\0') {
      base = xdg;
    } else if (const char* home = std::getenv("HOME"); home != nullptr && home[0] != '\0') {
      base = std::filesystem::path(home) / ".cache";
    } else {
      base = "/tmp";
    }
    return base / "mpdplayer" / "artist-art";
  }

  std::filesystem::path ArtistArtworkProvider::cacheFileFor(const std::string& artistName) const {
    return cacheDir() / artCacheFileName("artist|" + artistName);
  }

  std::optional<std::string> ArtistArtworkProvider::cachedPath(const std::string& artistName) {
    if (artistName.empty()) {
      return std::nullopt;
    }
    {
      std::scoped_lock lock(m_mutex);
      if (const auto it = m_cached.find(artistName); it != m_cached.end()) {
        return it->second;
      }
      if (m_negative.contains(artistName)) {
        return std::nullopt;
      }
    }
    const auto path = cacheFileFor(artistName);
    std::error_code ec;
    if (std::filesystem::is_regular_file(path, ec) && std::filesystem::file_size(path, ec) > 0 && !ec) {
      std::scoped_lock lock(m_mutex);
      m_cached[artistName] = path.string();
      return path.string();
    }
    return std::nullopt;
  }

  void ArtistArtworkProvider::request(const std::string& artistName) {
    if (artistName.empty() || !m_enabled.load()) {
      return;
    }
    {
      std::scoped_lock lock(m_mutex);
      if (m_cached.contains(artistName) || m_negative.contains(artistName) || m_inFlight.contains(artistName)) {
        return;
      }
      if (const auto it = m_cooldownUntil.find(artistName);
          it != m_cooldownUntil.end() && it->second > std::chrono::steady_clock::now()) {
        return;
      }
      m_inFlight.insert(artistName);
      m_jobs.push_back(artistName);
    }
    m_cv.notify_one();
  }

  void ArtistArtworkProvider::loadNegativeCache() {
    std::ifstream in(cacheDir() / "missing-artists.txt");
    if (!in) {
      return;
    }
    std::string line;
    while (std::getline(in, line)) {
      while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
      }
      if (!isBlank(line)) {
        m_negative.insert(line);
      }
    }
  }

  void ArtistArtworkProvider::persistNegative(const std::string& artistName) {
    std::error_code ec;
    std::filesystem::create_directories(cacheDir(), ec);
    std::ofstream out(cacheDir() / "missing-artists.txt", std::ios::binary | std::ios::app);
    if (!out) {
      kLog.warn("could not persist missing-artist cache for '{}'", artistName);
      return;
    }
    out << artistName << '\n';
  }

  void ArtistArtworkProvider::threadLoop() {
    for (;;) {
      std::string name;
      {
        std::unique_lock lock(m_mutex);
        m_cv.wait(lock, [this] { return !m_running.load() || !m_jobs.empty(); });
        if (!m_running.load() && m_jobs.empty()) {
          return;
        }
        if (m_jobs.empty()) {
          continue;
        }
        name = std::move(m_jobs.front());
        m_jobs.pop_front();
      }
      fetch(name);
    }
  }

  void ArtistArtworkProvider::fetch(const std::string& artistName) {
    const auto finishToNegative = [this, &artistName] {
      {
        std::scoped_lock lock(m_mutex);
        m_inFlight.erase(artistName);
        m_negative.insert(artistName);
      }
      persistNegative(artistName);
      kLog.debug("no artist artwork for '{}'", artistName);
    };
    const auto finishToCooldown = [this, &artistName] {
      std::scoped_lock lock(m_mutex);
      m_inFlight.erase(artistName);
      m_cooldownUntil[artistName] = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    };

    const std::string searchUrl = "https://api.deezer.com/search/artist?q=" + urlEncode(artistName) + "&limit=10";
    const HttpResult search = httpGet(searchUrl);
    if (!search.transportOk || search.status != 200) {
      kLog.debug("artist search failed for '{}' (status {})", artistName, search.status);
      finishToCooldown();
      return;
    }
    const SearchResult parsed = parseArtistSearch(search.body, artistName);
    if (!parsed.parsed) {
      kLog.debug("could not parse artist search for '{}'", artistName);
      finishToCooldown();
      return;
    }
    if (!parsed.picture.has_value()) {
      finishToNegative();
      return;
    }

    const HttpResult picture = httpGet(*parsed.picture);
    if (!picture.transportOk || picture.status != 200 || picture.body.empty()) {
      kLog.debug("artist picture download failed for '{}' (status {})", artistName, picture.status);
      finishToCooldown();
      return;
    }

    std::error_code ec;
    std::filesystem::create_directories(cacheDir(), ec);
    const auto finalPath = cacheFileFor(artistName);
    const auto tmpPath = finalPath.string() + ".tmp";
    {
      std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
      if (!out) {
        kLog.debug("could not write artist artwork temp file for '{}'", artistName);
        finishToCooldown();
        return;
      }
      out.write(picture.body.data(), static_cast<std::streamsize>(picture.body.size()));
      if (!out) {
        kLog.debug("could not write artist artwork for '{}'", artistName);
        finishToCooldown();
        return;
      }
    }
    std::filesystem::rename(tmpPath, finalPath, ec);
    if (ec) {
      std::filesystem::remove(tmpPath, ec);
      kLog.debug("could not store artist artwork for '{}'", artistName);
      finishToCooldown();
      return;
    }

    Callback callback;
    {
      std::scoped_lock lock(m_mutex);
      m_cached[artistName] = finalPath.string();
      m_inFlight.erase(artistName);
      callback = m_callback;
    }
    kLog.debug("cached artist artwork for '{}'", artistName);
    if (callback) {
      callback(ArtistArtworkUpdate{.artist = artistName, .path = finalPath.string(), .ok = true});
    }
  }

} // namespace mpdplayer
