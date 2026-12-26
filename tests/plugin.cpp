#include "check.h"
#include "queue.h"
#include <chrono>
#include <cstring>
#include <deadbeef/deadbeef.h>
#include <dlfcn.h>
#include <filesystem>
#include <sqlite3.h>
#include <thread>

namespace {
std::string root;
std::map<std::string, std::string> config, tags;
float duration;
std::atomic<float> position = 0;
std::atomic_bool paused = true;
DB_output_t output{};
DB_playItem_t item{};
std::atomic_int nowPlaying = 0, attempts = 0;
void logger(DB_plugin_t*, uint32_t, const char*, ...) {}
// Stop at the host digest callback so no HTTP request can leave the test.
void intercept(uint8_t*, const char* input, int len) {
    std::string raw(input, len);
    if (raw.find("track.updateNowPlaying") != raw.npos)
        ++nowPlaying;
    if (raw.find("track.scrobble") != raw.npos)
        ++attempts;
    throw std::runtime_error("Test transport offline");
}
void waitUntil(std::atomic_int& counter) {
    for (int i = 0; i < 1000 && !counter; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(counter > 0);
}
} // namespace
int main(int argc, char** argv) {
    CHECK(argc == 2);
    void* lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib)
        throw std::runtime_error(dlerror());
    auto load = reinterpret_cast<DB_plugin_t* (*)(DB_functions_t*)>(dlsym(lib, "ddb_lastfm2_load"));
    CHECK(load);
    DB_functions_t api{};
    root =
        (std::filesystem::temp_directory_path() / ("ddb-lastfm2-host-" + std::to_string(getpid())))
            .string();
    CHECK(std::filesystem::create_directory(root));
    auto path = root + "/ddb_lastfm2/queue.sqlite3";
    api.get_system_dir = [](int) { return root.c_str(); };
    api.conf_get_int = [](const char* k, int fallback) {
        return config.count(k) ? std::stoi(config.at(k)) : fallback;
    };
    api.conf_get_str = [](const char* k, const char* defaultValue, char* out, int size) {
        snprintf(out, size, "%s", config.count(k) ? config.at(k).c_str() : defaultValue);
    };
    api.pl_get_meta_with_override = [](DB_playItem_t*, const char* key, char* out, size_t size) {
        if (!tags.count(key))
            return 0;
        strncpy(out, tags.at(key).c_str(), size);
        return 1;
    };
    api.tf_compile = [](const char* script) { return strdup(script); };
    api.tf_eval = [](ddb_tf_context_t*, const char* script, char* out, int n) {
        return snprintf(out, n, "%s", script);
    };
    api.tf_free = [](char* code) { free(code); };
    api.pl_get_item_duration = [](DB_playItem_t*) { return duration; };
    api.log_detailed = logger;
    api.md5 = intercept;
    output.state = []() { return paused ? DDB_PLAYBACK_STATE_PAUSED : DDB_PLAYBACK_STATE_PLAYING; };
    api.get_output = []() { return &output; };
    api.streamer_get_playpos = []() { return position.load(); };
    api.streamer_get_playing_track_safe = []() { return &item; };
    api.pl_item_unref = [](DB_playItem_t*) {};
    auto p = load(&api);
    CHECK(p && std::string(p->id) == "ddb_lastfm2" && p->type == DB_PLUGIN_MISC);
    int actions = 0;
    for (auto a = p->get_actions(nullptr); a; a = a->next) {
        CHECK(a->callback2 && (a->flags & DB_ACTION_COMMON));
        ++actions;
    }
    CHECK(actions == 4);
    CHECK(p->start() == 0);
    CHECK(p->stop() == 0);
    config = {{"lastfm2.secret.api_key", std::string(32, 'a')},
              {"lastfm2.secret.shared_secret", std::string(32, 'b')},
              {"lastfm2.secret.bound_key", std::string(32, 'a')},
              {"lastfm2.secret.user", "test"},
              {"lastfm2.secret.session", "fake"},
              {"lastfm2.enabled", "1"},
              {"lastfm2.audit", "1"},
              {"lastfm2.delay", "0"},
              {"lastfm.enable", "1"}};
    tags = {{"artist", "A"},
            {"albumartist", "B"},
            {"title", "Song"},
            {"track", "5/12"},
            {"album", "Compilation"}};
    CHECK(p->start() == 0);
    ddb_event_track_t start{};
    start.track = &item;
    ddb_event_trackchange_t change{};
    change.from = &item;
    auto play = [&](int timestamp, float seconds, float played) {
        change.started_timestamp = timestamp;
        change.playtime = played;
        duration = seconds;
        start.started_timestamp = timestamp;
        p->message(DB_EV_SONGSTARTED, reinterpret_cast<uintptr_t>(&start), 0, 0);
        auto end = start;
        end.playtime = played;
        p->message(DB_EV_SONGFINISHED, reinterpret_cast<uintptr_t>(&end), 0, 0);
        p->message(DB_EV_SONGCHANGED, reinterpret_cast<uintptr_t>(&change), 0, 0);
    };
    play(1, 180, 170);
    config["lastfm.enable"] = "0";
    p->message(DB_EV_CONFIGCHANGED, 0, 0, 0);
    paused = false;
    start.started_timestamp = 2;
    p->message(DB_EV_SONGSTARTED, reinterpret_cast<uintptr_t>(&start), 0, 0);
    paused = true;
    p->message(DB_EV_PAUSED, 0, 1, 0);
    position = 177;
    start.started_timestamp = 2;
    p->message(DB_EV_SONGSTARTED, reinterpret_cast<uintptr_t>(&start), 0, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    CHECK(nowPlaying == 0 && attempts == 0);
    paused = false;
    p->message(DB_EV_PAUSED, 0, 0, 0);
    position = 178;
    p->message(DB_EV_SEEKED, 0, 0, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    CHECK(nowPlaying == 0 && attempts == 0);
    position = 178.4f;
    waitUntil(nowPlaying);
    change.playtime = 0.4f;
    change.started_timestamp = start.started_timestamp;
    p->message(DB_EV_SONGCHANGED, reinterpret_cast<uintptr_t>(&change), 0, 0);
    play(2, 30, 30);
    play(3, 200, 99);
    play(4, 800, 239);
    play(5, -1, 300);
    tags["title"] = std::string(5000, 'X');
    play(6, 180, 180);
    tags["title"] = "Song";
    config["lastfm2.exclude"] = "skip";
    play(7, 180, 180);
    config.erase("lastfm2.exclude");
    config["lastfm2.title"] = "Formatted";
    play(8, 200, 100);
    play(9, 800, 240);
    waitUntil(attempts);
    CHECK(p->stop() == 0);
    {
        lfm::Queue q(path);
        auto b = q.next("test");
        CHECK(b.tracks.size() == 2);
        auto& t = b.tracks.front();
        CHECK(t.started == 8 && t.artist == "A" && t.albumArtist == "B" && t.title == "Formatted" &&
              t.number == "5");
        CHECK(b.tracks.back().started == 9);
    }
    attempts = 0;
    CHECK(p->start() == 0);
    waitUntil(attempts);
    CHECK(p->stop() == 0);
    CHECK(dlclose(lib) == 0);
    sqlite3* db = nullptr;
    CHECK(sqlite3_open_v2((root + "/ddb_lastfm2/audit.sqlite3").c_str(), &db, SQLITE_OPEN_READONLY,
                          nullptr) == SQLITE_OK);
    sqlite3_stmt* st = nullptr;
    CHECK(sqlite3_prepare_v2(db,
                             "SELECT "
                             "count(*),sum(kind='queued'),sum(kind='finish'),sum(kind='excluded'),"
                             "sum(kind='start_paused'),sum(kind='error') FROM events",
                             -1, &st, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(st) == SQLITE_ROW);
    CHECK(sqlite3_column_int(st, 1) == 2);
    CHECK(sqlite3_column_int(st, 2) == 8);
    CHECK(sqlite3_column_int(st, 3) == 1);
    CHECK(sqlite3_column_int(st, 4) == 1);
    CHECK(sqlite3_column_int(st, 5) >= 3);
    sqlite3_finalize(st);
    CHECK(sqlite3_prepare_v2(
              db,
              "SELECT count(*) FROM events AS a JOIN events AS b ON a.play_id=b.id WHERE "
              "a.kind='attempt' AND a.queue_id=0 AND b.kind='start_paused' AND a.started>2",
              -1, &st, nullptr) == SQLITE_OK);
    CHECK(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 1);
    sqlite3_finalize(st);
    sqlite3_close(db);
    std::filesystem::remove_all(root);
}
