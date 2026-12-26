#include "queue.h"
#include <sqlite3.h>

namespace lfm {
namespace {
void check(int result) {
    if (result != SQLITE_OK)
        throw Error("Cannot access the scrobble database");
}
struct Statement {
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr, sqlite3_finalize};
    Statement(sqlite3* db, const char* sql) {
        sqlite3_stmt* out = nullptr;
        check(sqlite3_prepare_v2(db, sql, -1, &out, nullptr));
        stmt.reset(out);
    }
    void bind(int index, const std::string& text) {
        check(sqlite3_bind_text(stmt.get(), index, text.c_str(), -1, SQLITE_TRANSIENT));
    }
    void bind(int index, int64_t value) {
        check(sqlite3_bind_int64(stmt.get(), index, value));
    }
    bool step() {
        int rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_ROW)
            return true;
        if (rc != SQLITE_DONE)
            throw Error("Cannot read or write the scrobble queue");
        return false;
    }
    std::string text(int i) const {
        auto p = sqlite3_column_text(stmt.get(), i);
        if (!p)
            throw Error("Invalid scrobble queue entry");
        return reinterpret_cast<const char*>(p);
    }
    int64_t integer(int i) const {
        return sqlite3_column_int64(stmt.get(), i);
    }
};
} // namespace
Queue::Queue(const std::string& path) : db(nullptr, sqlite3_close) {
    sqlite3* handle = nullptr;
    int rc = sqlite3_open(path.c_str(), &handle);
    db.reset(handle);
    check(rc);
    sqlite3_busy_timeout(handle, 250);
    Statement(
        handle,
        "CREATE TABLE IF NOT EXISTS throttle (id INTEGER PRIMARY KEY, resume INTEGER NOT NULL)")
        .step();
    Statement(
        handle,
        "CREATE TABLE IF NOT EXISTS pending (id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "user TEXT NOT NULL,started INTEGER NOT NULL,artist TEXT NOT NULL,title TEXT NOT NULL,"
        "album TEXT NOT NULL,album_artist TEXT NOT NULL,mbid TEXT NOT NULL,number TEXT NOT NULL,"
        "duration INTEGER NOT NULL, UNIQUE(user,started,artist,title))")
        .step();
}
int64_t Queue::resumeAt() {
    std::lock_guard lock(mutex);
    Statement q(db.get(), "SELECT resume FROM throttle WHERE id=1");
    return q.step() ? q.integer(0) : 0;
}
void Queue::deferUntil(int64_t timestamp) {
    std::lock_guard lock(mutex);
    Statement q(db.get(), "INSERT OR REPLACE INTO throttle(id,resume) VALUES(1,?)");
    q.bind(1, timestamp);
    q.step();
}
int64_t Queue::push(const std::string& user, const Track& t) {
    std::lock_guard lock(mutex);
    Statement q(db.get(),
                "INSERT OR IGNORE INTO "
                "pending(user,started,artist,title,album,album_artist,mbid,number,duration)"
                " VALUES(?,?,?,?,?,?,?,?,?)");
    q.bind(1, user);
    q.bind(2, t.started);
    q.bind(3, t.artist);
    q.bind(4, t.title);
    q.bind(5, t.album);
    q.bind(6, t.albumArtist);
    q.bind(7, t.mbid);
    q.bind(8, t.number);
    q.bind(9, t.duration);
    q.step();
    return sqlite3_changes(db.get()) ? sqlite3_last_insert_rowid(db.get()) : 0;
}
Batch Queue::next(const std::string& user) {
    std::lock_guard lock(mutex);
    Statement q(
        db.get(),
        "SELECT id,artist,title,album,album_artist,mbid,number,duration,started FROM pending "
        "WHERE user=? ORDER BY started,id LIMIT 50");
    q.bind(1, user);
    Batch result;
    while (q.step()) {
        result.ids.push_back(q.integer(0));
        result.tracks.push_back({q.text(1), q.text(2), q.text(3), q.text(4), q.text(5), q.text(6),
                                 int(q.integer(7)), q.integer(8)});
    }
    return result;
}
int Queue::count(const std::string& user) {
    std::lock_guard lock(mutex);
    Statement q(db.get(), "SELECT COUNT(*) FROM pending WHERE user=?");
    q.bind(1, user);
    if (!q.step())
        throw Error("Cannot count pending scrobbles");
    return int(q.integer(0));
}
void Queue::acknowledge(const Batch& batch, const std::vector<int>& codes) {
    if (batch.ids.size() != codes.size())
        throw Error("Missing scrobble results");
    std::lock_guard lock(mutex);
    Statement(db.get(), "BEGIN IMMEDIATE").step();
    try {
        Statement q(db.get(), "DELETE FROM pending WHERE id=?");
        for (size_t i = 0; i < codes.size(); ++i) {
            // Keep future timestamps, daily limits and unknown responses for a later retry.
            if (codes[i] < 0 || codes[i] > 3)
                continue;
            q.bind(1, batch.ids[i]);
            q.step();
            check(sqlite3_reset(q.stmt.get()));
        }
        Statement(db.get(), "COMMIT").step();
    } catch (...) {
        sqlite3_exec(db.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}
} // namespace lfm
