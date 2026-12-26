#include "monitor.h"
#include "platform.h"
#include <cmath>
#include <deadbeef/deadbeef.h>
#include <filesystem>
#include <limits>

namespace {
using namespace lfm;
DB_functions_t* host;
DB_misc_t plugin{};
std::mutex lifecycle;
std::unique_ptr<Service> service;
std::unique_ptr<Monitor> monitor;
int64_t observedPlay = 0;
uintptr_t observedItem = 0;
bool auditing = false;

Sample playback() {
    auto output = host->get_output();
    auto state = output ? output->state() : DDB_PLAYBACK_STATE_STOPPED;
    auto item = host->streamer_get_playing_track_safe();
    auto position = host->streamer_get_playpos();
    auto id = reinterpret_cast<uintptr_t>(item);
    if (item)
        host->pl_item_unref(item);
    return {id, position, state == DDB_PLAYBACK_STATE_PLAYING, state == DDB_PLAYBACK_STATE_PAUSED};
}

void configure(const Settings& cfg) {
    auditing = cfg.audit && cfg.enabled && !cfg.conflict;
    if (!auditing)
        observedPlay = 0;
    if (!cfg.enabled || cfg.conflict)
        monitor->clear();
    monitor->configure(cfg.nowPlaying, host->conf_get_int("lastfm2.delay", 5));
    service->configure(cfg);
}

void logMessage(const std::string& text) {
    host->log_detailed(&plugin.plugin, DDB_LOG_LAYER_INFO, "[Last.fm 2] %s\n", text.c_str());
}
std::string config(const char* key) {
    char text[4096] = {};
    host->conf_get_str(key, "", text, sizeof text);
    return text;
}
Settings settings() {
    return {{config("lastfm2.secret.api_key"), config("lastfm2.secret.shared_secret")},
            host->conf_get_int("lastfm2.enabled", 0) != 0,
            host->conf_get_int("lastfm2.nowplaying", 1) != 0,
            host->conf_get_int("lastfm.enable", 0) != 0,
            host->conf_get_int("lastfm2.audit", 0) != 0};
}
void save(const Credentials& app, const Session& session) {
    host->conf_set_str("lastfm2.secret.session", session.key.c_str());
    host->conf_set_str("lastfm2.secret.user", session.user.c_str());
    host->conf_set_str("lastfm2.secret.bound_key", session.key.empty() ? "" : app.key.c_str());
    if (host->conf_save() != 0)
        logMessage("Could not save Last.fm settings.");
}
std::string md5(const std::string& bytes) {
    uint8_t digest[16];
    char text[33];
    host->md5(digest, bytes.data(), int(bytes.size()));
    host->md5_to_str(text, digest);
    return text;
}

int start() {
    std::lock_guard lock(lifecycle);
    try {
        if (service)
            return 0;
        auto cfg = settings();
        Session restored;
        if (cfg.app.valid() && config("lastfm2.secret.bound_key") == cfg.app.key)
            restored = {config("lastfm2.secret.user"), config("lastfm2.secret.session")};
        auto root = host->get_system_dir(DDB_SYS_DIR_STATE);
        if (!root || !*root)
            root = host->get_system_dir(DDB_SYS_DIR_CONFIG);
        if (!root || !*root)
            return -1;
        auto dir = std::filesystem::u8path(root) / "ddb_lastfm2";
        std::filesystem::create_directories(dir);
#ifndef _WIN32
        std::filesystem::permissions(dir, std::filesystem::perms::owner_all);
#endif
        service = std::make_unique<Service>((dir / "queue.sqlite3").u8string(),
                                            Hooks{md5, platform::browse, save, logMessage}, cfg,
                                            restored);
        monitor = std::make_unique<Monitor>(*service, playback, logMessage);
        configure(cfg);
        return 0;
    } catch (...) {
        monitor.reset();
        service.reset();
        logMessage("Could not initialize the queue or worker.");
        return -1;
    }
}
int stop() {
    std::lock_guard lock(lifecycle);
    observedPlay = 0;
    observedItem = 0;
    monitor.reset();
    service.reset();
    return 0;
}

std::string tag(DB_playItem_t* item, const char* name) {
    char value[4096] = {};
    if (!host->pl_get_meta_with_override(item, name, value, sizeof value) ||
        value[sizeof value - 1] != 0)
        return {};
    return value;
}
std::string format(DB_playItem_t* item, const std::string& script) {
    std::unique_ptr<char, decltype(host->tf_free)> code(host->tf_compile(script.c_str()),
                                                        host->tf_free);
    if (!code)
        throw Error("Invalid title formatting expression", 0, false);
    ddb_tf_context_t ctx{};
    ctx._size = sizeof ctx;
    ctx.flags = DDB_TF_CONTEXT_NO_DYNAMIC;
    ctx.it = item;
    char out[4096] = {};
    if (host->tf_eval(&ctx, code.get(), out, sizeof out) < 0 || out[sizeof out - 1] != 0)
        throw Error("Title formatting failed", 0, false);
    return out;
}
std::optional<Track> readTrack(DB_playItem_t* item, time_t started, float duration,
                               const char*& skip) {
    if (!item)
        return {};
    if (!std::isfinite(duration) || duration >= float(std::numeric_limits<int>::max()))
        return {};
    auto exclude = config("lastfm2.exclude");
    if (!exclude.empty() && !format(item, exclude).empty()) {
        skip = "excluded";
        return {};
    }
    auto field = [&](const char* key, const char* name) {
        auto script = config(key);
        return script.empty() ? tag(item, name) : format(item, script);
    };
    Track t;
    t.started = started;
    t.duration = duration > 0 ? int(std::round(duration)) : 0;
    t.artist = field("lastfm2.artist", "artist");
    t.title = field("lastfm2.title", "title");
    if (t.artist.empty() || t.title.empty())
        return {};
    t.album = field("lastfm2.album", "album");
    auto albumArtist = config("lastfm2.album_artist");
    if (albumArtist.empty()) {
        for (auto name : {"album artist", "albumartist", "band"}) {
            t.albumArtist = tag(item, name);
            if (!t.albumArtist.empty())
                break;
        }
    } else
        t.albumArtist = format(item, albumArtist);
    t.number = tag(item, "track");
    if (auto slash = t.number.find('/'); slash != std::string::npos)
        t.number.resize(slash);
    if (t.number.find_first_not_of("0123456789") != std::string::npos)
        t.number.clear();
    if (host->conf_get_int("lastfm2.mbid", 1))
        t.mbid = tag(item, "musicbrainz_trackid");
    return t;
}
// Observe the host before filtering metadata or making delivery decisions.
// SONGFINISHED carries the player's own playtime, independent of Monitor's clock.
Track observed(DB_playItem_t* item, time_t started) {
    Track raw;
    raw.started = started;
    if (item) {
        raw.artist = tag(item, "artist");
        raw.title = tag(item, "title");
        raw.album = tag(item, "album");
    }
    if (reinterpret_cast<uintptr_t>(item) == observedItem)
        raw.play = observedPlay;
    return raw;
}
void observeEvent(uint32_t id, uintptr_t data, uint32_t p1) {
    if (!auditing)
        return;
    if (id == DB_EV_SONGFINISHED && data) {
        auto& e = *reinterpret_cast<ddb_event_track_t*>(data);
        service->observe("finish", observed(e.track, e.started_timestamp),
                         e.track ? host->pl_get_item_duration(e.track) : 0, e.playtime);
    } else if (id == DB_EV_SONGCHANGED && data) {
        auto& e = *reinterpret_cast<ddb_event_trackchange_t*>(data);
        if (e.from)
            service->observe("change", observed(e.from, e.started_timestamp),
                             host->pl_get_item_duration(e.from), e.playtime);
        observedPlay = 0;
        observedItem = 0;
    } else if (observedPlay && (id == DB_EV_PAUSED || id == DB_EV_SEEKED)) {
        Track event;
        event.play = observedPlay;
        service->observe(id == DB_EV_SEEKED ? "seek" : (p1 ? "pause" : "resume"), event, 0,
                         host->streamer_get_playpos());
    }
}
int message(uint32_t id, uintptr_t data, uint32_t p1, uint32_t) {
    if (id != DB_EV_CONFIGCHANGED && id != DB_EV_SONGCHANGED && id != DB_EV_SONGSTARTED &&
        id != DB_EV_PAUSED && id != DB_EV_SEEK && id != DB_EV_SEEKED && id != DB_EV_SONGFINISHED)
        return 0;
    std::lock_guard lock(lifecycle);
    if (!monitor)
        return 0;
    try {
        observeEvent(id, data, p1);
        if (id == DB_EV_PAUSED)
            monitor->pause(p1 != 0);
        else if (id == DB_EV_SEEK || id == DB_EV_SEEKED)
            monitor->seek();
        else if (id == DB_EV_CONFIGCHANGED)
            configure(settings());
        else if (id == DB_EV_SONGCHANGED && data) {
            auto& e = *reinterpret_cast<ddb_event_trackchange_t*>(data);
            monitor->end(reinterpret_cast<uintptr_t>(e.from), e.playtime, e.started_timestamp);
        } else if (id == DB_EV_SONGSTARTED && data) {
            auto cfg = settings();
            configure(cfg);
            if (!cfg.enabled || cfg.conflict)
                return 0;
            auto& e = *reinterpret_cast<ddb_event_track_t*>(data);
            if (!e.track)
                return 0;
            auto duration = host->pl_get_item_duration(e.track);
            observedItem = reinterpret_cast<uintptr_t>(e.track);
            observedPlay = 0;
            if (auditing) {
                auto output = host->get_output();
                bool paused = output && output->state() == DDB_PLAYBACK_STATE_PAUSED;
                observedPlay = service->observe(paused ? "start_paused" : "start",
                                                observed(e.track, e.started_timestamp), duration);
            }
            const char* skip = "missing_tags";
            if (auto t = readTrack(e.track, e.started_timestamp, duration, skip)) {
                t->play = observedPlay;
                if (auditing)
                    service->observe("formatted", *t, duration);
                monitor->start(observedItem, std::move(*t), duration);
            } else {
                if (auditing) {
                    Track item;
                    item.play = observedPlay;
                    service->observe(skip, item, duration);
                }
                monitor->clear();
            }
        }
    } catch (const Error& e) {
        logMessage(e.what());
    } catch (...) {
        logMessage("Could not process playback event.");
    }
    return 0;
}

int action(DB_plugin_action_t* which, ddb_action_context_t) {
    try {
        std::unique_lock lock(lifecycle);
        if (!service)
            return -1;
        configure(settings());
        std::string name = which->name;
        if (name == "lastfm2.connect") {
            monitor->clear();
            service->connect();
            if (settings().app.valid())
                return 0;
        } else if (name == "lastfm2.disconnect") {
            monitor->clear();
            service->disconnect();
        } else if (name == "lastfm2.retry") {
            service->retry();
            return 0;
        }
        auto status = service->status();
        lock.unlock();
        logMessage(status);
        platform::notify(status);
        return 0;
    } catch (...) {
        logMessage("Could not complete the menu action.");
        return -1;
    }
}
DB_plugin_action_t* actions(DB_playItem_t*) {
    constexpr auto flags = DB_ACTION_COMMON | DB_ACTION_ADD_MENU;
    static DB_plugin_action_t disconnect{
        "Last.fm/Disconnect", "lastfm2.disconnect", flags, nullptr, nullptr, action};
    static DB_plugin_action_t retry{
        "Last.fm/Retry pending scrobbles", "lastfm2.retry", flags, nullptr, &disconnect, action};
    static DB_plugin_action_t status{
        "Last.fm/Show status", "lastfm2.status", flags, nullptr, &retry, action};
    static DB_plugin_action_t connect{
        "Last.fm/Connect in browser", "lastfm2.connect", flags, nullptr, &status, action};
    return &connect;
}

constexpr char dialog[] = R"cfg(
property "Enable scrobbling" checkbox lastfm2.enabled 0;
property "API key" password lastfm2.secret.api_key "";
property "Shared secret" password lastfm2.secret.shared_secret "";
property "Update Now Playing" checkbox lastfm2.nowplaying 1;
property "Now Playing delay (seconds)" spinbtn[0,30,1] lastfm2.delay 5;
property "Send MusicBrainz recording ID" checkbox lastfm2.mbid 1;
property "Keep local playback log (7 days)" checkbox lastfm2.audit 0;
property "Artist format" entry lastfm2.artist "";
property "Title format" entry lastfm2.title "";
property "Album format" entry lastfm2.album "";
property "Album artist format" entry lastfm2.album_artist "";
property "Skip if format returns text" entry lastfm2.exclude "";
)cfg";
} // namespace

#ifdef _WIN32
#define DDB_EXPORT __declspec(dllexport)
#else
#define DDB_EXPORT __attribute__((visibility("default")))
#endif
extern "C" DDB_EXPORT DB_plugin_t* ddb_lastfm2_load(DB_functions_t* api) {
    host = api;
    auto& p = plugin.plugin;
    p.type = DB_PLUGIN_MISC;
    p.api_vmajor = 1;
    p.api_vminor = 18;
    p.version_major = 0;
    p.version_minor = 3;
    p.id = "ddb_lastfm2";
    p.name = "Last.fm Scrobbler 2";
    p.descr = "Disable the built-in scrobbler, enter your application credentials and select "
              "Last.fm > Connect in browser. Empty formats use original tags.";
    p.copyright = "Copyright 2026 23rd";
    p.flags = DDB_PLUGIN_FLAG_LOGGING;
    p.start = start;
    p.stop = stop;
    p.get_actions = actions;
    p.message = message;
    p.configdialog = dialog;
    return &p;
}
