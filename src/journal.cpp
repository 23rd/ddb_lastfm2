#include "journal.h"
#include <chrono>
#include <filesystem>
#include <sqlite3.h>

namespace lfm {
namespace {
constexpr int64_t day = 86400000;
void check(int rc) {
    if (rc != SQLITE_OK)
        throw Error("Journal write failed");
}
} // namespace
Journal::Journal(const std::string& queuePath)
    : path(queuePath == ":memory:"
               ? queuePath
               : (std::filesystem::u8path(queuePath).parent_path() / "audit.sqlite3").u8string()) {}
Journal::~Journal() {
    close();
}
void Journal::close() noexcept {
    if (append)
        sqlite3_finalize(append);
    if (db)
        sqlite3_close(db);
    db = nullptr;
    append = nullptr;
}
void Journal::enable(bool on) noexcept {
    if (on == enabled)
        return;
    close();
    enabled = on;
    broken = false;
    if (!on)
        return;
    try {
        check(sqlite3_open(path.c_str(), &db));
#ifndef _WIN32
        if (path != ":memory:") {
            using std::filesystem::perms;
            std::filesystem::permissions(std::filesystem::u8path(path),
                                         perms::owner_read | perms::owner_write);
        }
#endif
        sqlite3_busy_timeout(db, 100);
        check(sqlite3_exec(
            db,
            "PRAGMA journal_mode=WAL;"
            "PRAGMA synchronous=NORMAL;"
            "CREATE TABLE IF NOT EXISTS events("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,at_ms INTEGER NOT NULL,user TEXT NOT NULL,"
            "kind TEXT NOT NULL,play_id INTEGER,queue_id INTEGER,attempt INTEGER,"
            "started INTEGER,artist TEXT,title TEXT,album TEXT,duration REAL,played REAL,code "
            "INTEGER);"
            "CREATE INDEX IF NOT EXISTS event_time ON events(at_ms);",
            nullptr, nullptr, nullptr));
        check(sqlite3_prepare_v2(db,
                                 "INSERT INTO "
                                 "events(at_ms,user,kind,play_id,queue_id,attempt,started,artist,"
                                 "title,album,duration,played,code)"
                                 " VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)",
                                 -1, &append, nullptr));
    } catch (...) {
        broken = true;
        close();
    }
}
int64_t Journal::write(const std::string& user, const char* kind, const Track& t, double duration,
                       double played, int64_t row, int code, int64_t attempt) noexcept {
    if (!append)
        return 0;
    try {
        using namespace std::chrono;
        auto ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        if (ms >= purgeAt) {
            auto sql = "DELETE FROM events WHERE at_ms < " + std::to_string(ms - 7 * day);
            check(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr));
            purgeAt = ms + day / 24;
        }
        auto text = [&](int i, const std::string& s) {
            check(sqlite3_bind_text(append, i, s.c_str(), -1, SQLITE_TRANSIENT));
        };
        check(sqlite3_bind_int64(append, 1, ms));
        text(2, user);
        check(sqlite3_bind_text(append, 3, kind, -1, SQLITE_TRANSIENT));
        check(sqlite3_bind_int64(append, 4, t.play));
        check(sqlite3_bind_int64(append, 5, row));
        check(sqlite3_bind_int64(append, 6, attempt));
        check(sqlite3_bind_int64(append, 7, t.started));
        text(8, t.artist);
        text(9, t.title);
        text(10, t.album);
        check(sqlite3_bind_double(append, 11, duration));
        check(sqlite3_bind_double(append, 12, played));
        check(sqlite3_bind_int(append, 13, code));
        if (sqlite3_step(append) != SQLITE_DONE)
            throw Error("Journal unavailable");
        check(sqlite3_reset(append));
        return sqlite3_last_insert_rowid(db);
    } catch (...) {
        sqlite3_reset(append);
        broken = true;
        return 0;
    }
}
} // namespace lfm
