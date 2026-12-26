#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace lfm {
using Params = std::map<std::string, std::string>;
struct Track {
    std::string artist, title, album, albumArtist, mbid, number;
    int duration = 0;
    int64_t started = 0;
    int64_t play = 0; // Local journal correlation only. Never serialized to Last.fm.
};
struct Credentials {
    std::string key, secret;
    bool valid() const;
};
struct Session {
    std::string user, key;
};
struct Reply {
    std::string token;
    Session session;
    std::vector<int> ignored;
};
struct Error : std::runtime_error {
    int code;
    bool retry;
    int64_t retryAfter;
    Error(const char* reason, int code = 0, bool retry = true, int64_t retryAfter = 0)
        : std::runtime_error(reason), code(code), retry(retry), retryAfter(retryAfter) {}
};

using Digest = std::function<std::string(const std::string&)>;
using Transport = std::function<std::string(const std::string&, const std::atomic_bool&)>;
std::string post(const std::string& body, const std::atomic_bool& cancel);
std::string sign(Params params, const Credentials& app, const Digest& md5);
std::string authorizationUrl(const Credentials& app, const std::string& token);
Params nowPlaying(const Track& track);
Params scrobbles(const std::vector<Track>& tracks);
Reply parse(const std::string& xml, const std::string& method, size_t expected = 0);
} // namespace lfm
