#include "api.h"
#include <charconv>
#include <curl/curl.h>
#include <libxml/parser.h>
#include <memory>

namespace lfm {
namespace {
bool hexKey(const std::string& value) {
    return value.size() == 32 &&
           value.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
}

std::string escape(const std::string& s) {
    constexpr char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~')
            out += c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

void metadata(Params& p, const Track& t, const std::string& suffix) {
    if (t.artist.empty() || t.title.empty())
        throw Error("Missing artist or title", 0, false);
    p["artist" + suffix] = t.artist;
    p["track" + suffix] = t.title;
    if (!t.album.empty())
        p["album" + suffix] = t.album;
    if (!t.albumArtist.empty())
        p["albumArtist" + suffix] = t.albumArtist;
    if (!t.mbid.empty())
        p["mbid" + suffix] = t.mbid;
    if (!t.number.empty())
        p["trackNumber" + suffix] = t.number;
    if (t.duration > 0)
        p["duration" + suffix] = std::to_string(t.duration);
}

bool named(xmlNode* node, const char* name) {
    return node && node->type == XML_ELEMENT_NODE && xmlStrEqual(node->name, BAD_CAST name);
}
xmlNode* child(xmlNode* node, const char* name) {
    for (auto n = node->children; n; n = n->next)
        if (named(n, name))
            return n;
    throw Error("Incomplete Last.fm response");
}
std::string read(xmlNode* node, const char* attr = nullptr) {
    std::unique_ptr<xmlChar, xmlFreeFunc> p(
        attr ? xmlGetProp(node, BAD_CAST attr) : xmlNodeGetContent(node), xmlFree);
    if (!p || !*p)
        throw Error("Missing Last.fm response value");
    return reinterpret_cast<const char*>(p.get());
}
int number(xmlNode* n, const char* attr) {
    auto s = read(n, attr);
    int v = 0;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || v < 0)
        throw Error("Invalid Last.fm count or code");
    return v;
}

size_t receive(char* data, size_t size, size_t count, void* context) noexcept {
    auto& s = *static_cast<std::string*>(context);
    size_t length = size * count;
    if (length > 2 * 1024 * 1024 - s.size())
        return 0;
    try {
        s.append(data, length);
        return length;
    } catch (...) {
        return 0;
    }
}
int progress(void* context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return static_cast<const std::atomic_bool*>(context)->load() ? 1 : 0;
}
} // namespace

bool Credentials::valid() const {
    return hexKey(key) && hexKey(secret);
}

std::string sign(Params params, const Credentials& app, const Digest& md5) {
    if (!app.valid())
        throw Error("Check the API key and shared secret", 0, false);
    params["api_key"] = app.key;
    std::string raw, body;
    for (const auto& [name, value] : params) {
        raw += name + value;
        body += escape(name) + "=" + escape(value) + "&";
    }
    return body + "api_sig=" + md5(raw + app.secret);
}

std::string authorizationUrl(const Credentials& app, const std::string& token) {
    return "https://www.last.fm/api/auth/?api_key=" + escape(app.key) + "&token=" + escape(token);
}
Params nowPlaying(const Track& track) {
    Params p{{"method", "track.updateNowPlaying"}};
    metadata(p, track, "");
    return p;
}
Params scrobbles(const std::vector<Track>& tracks) {
    if (tracks.empty() || tracks.size() > 50)
        throw Error("Invalid batch size", 0, false);
    Params p{{"method", "track.scrobble"}};
    for (size_t i = 0; i < tracks.size(); ++i) {
        auto suffix = "[" + std::to_string(i) + "]";
        metadata(p, tracks[i], suffix);
        p["timestamp" + suffix] = std::to_string(tracks[i].started);
    }
    return p;
}

Reply parse(const std::string& xml, const std::string& method, size_t expected) {
    constexpr int flags = XML_PARSE_NONET | XML_PARSE_NOERROR | XML_PARSE_NOWARNING;
    std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
        xmlReadMemory(xml.data(), int(xml.size()), nullptr, nullptr, flags), xmlFreeDoc);
    if (!doc || doc->intSubset || doc->extSubset)
        throw Error("Unreadable Last.fm response");
    auto root = xmlDocGetRootElement(doc.get());
    if (!named(root, "lfm"))
        throw Error("Unexpected Last.fm response");
    auto status = read(root, "status");
    if (status == "failed") {
        int code = number(child(root, "error"), "code");
        throw Error("Last.fm API error", code, code == 8 || code == 11 || code == 16 || code == 29);
    }
    if (status != "ok")
        throw Error("Unknown Last.fm status");
    Reply reply;
    if (method == "auth.getToken")
        reply.token = read(child(root, "token"));
    else if (method == "auth.getSession") {
        auto session = child(root, "session");
        reply.session = {read(child(session, "name")), read(child(session, "key"))};
    } else if (method == "track.scrobble") {
        auto list = child(root, "scrobbles");
        size_t ignored = 0;
        for (auto n = list->children; n; n = n->next) {
            if (!named(n, "scrobble"))
                continue;
            auto code = number(child(n, "ignoredMessage"), "code");
            reply.ignored.push_back(code);
            if (code != 0)
                ++ignored;
        }
        if (reply.ignored.size() != expected ||
            size_t(number(list, "accepted")) != expected - ignored ||
            size_t(number(list, "ignored")) != ignored)
            throw Error("Inconsistent Last.fm batch result");
    } else if (method == "track.updateNowPlaying") {
        reply.ignored.push_back(number(child(child(root, "nowplaying"), "ignoredMessage"), "code"));
    } else
        throw Error("Unexpected API method", 0, false);
    return reply;
}

std::string post(const std::string& body, const std::atomic_bool& cancel) {
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
    if (!handle)
        throw Error("Cannot initialize libcurl");
    auto h = handle.get();
    std::string response;
    curl_easy_setopt(h, CURLOPT_URL, "https://ws.audioscrobbler.com/2.0/");
    curl_easy_setopt(h, CURLOPT_USERAGENT, "DeaDBeeF-ddb_lastfm2/0.2");
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 6L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &cancel);
    if (curl_easy_perform(h) != CURLE_OK)
        throw Error("Last.fm connection failed");
    long status = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    curl_off_t wait = 0;
#if LIBCURL_VERSION_NUM >= 0x074200
    curl_easy_getinfo(h, CURLINFO_RETRY_AFTER, &wait);
#endif
    if (status == 429 || status >= 500)
        throw Error("Last.fm temporarily unavailable", int(status), true, wait);
    // Last.fm can return a structured API error with an HTTP 4xx status.
    if (status < 200 || status >= 300 || wait > 0) {
        try {
            parse(response, "");
        } catch (const Error& e) {
            if (e.code)
                throw Error(e.what(), e.code, e.retry, wait);
        }
        if (status < 200 || status >= 300)
            throw Error("Last.fm HTTP error", int(status), status == 408, wait);
    }
    return response;
}
} // namespace lfm
