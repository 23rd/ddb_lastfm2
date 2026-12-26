#include "check.h"
#include "service.h"
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sqlite3.h>
using namespace lfm;
using namespace std::chrono_literals;

int main() {
    auto root = std::filesystem::temp_directory_path() /
                ("ddb-log-" + std::to_string(Pacing::Clock::now().time_since_epoch().count()));
    CHECK(std::filesystem::create_directory(root));
    auto path = (root / "queue.sqlite3").string();
    auto log = (root / "audit.sqlite3").string();
    Settings settings{{std::string(32, 'a'), std::string(32, 'b')}, true, true, false};
    Hooks hooks{[](auto&) { return "digest"; }, [](auto&) { return false; }, [](auto&, auto&) {},
                [](auto&) {},
                [](const std::string&, auto&) -> std::string {
                    return "<lfm status='ok'><scrobbles accepted='1' "
                           "ignored='1'><scrobble><ignoredMessage code='0'/></scrobble>"
                           "<scrobble><ignoredMessage code='3'/></scrobble></scrobbles></lfm>";
                }};
    Session user{"listener", "do-not-log-session"};
    Track t{"Artist", "A's song", "Album", "", "", "", 180, std::time(nullptr) - 600};
    {
        Service s(path, hooks, settings, user);
        CHECK(!std::filesystem::exists(log));
        settings.audit = true;
        s.configure(settings);
        t.play = s.observe("start", t, 180);
        CHECK(t.play > 0);
        s.observe("finish", t, 180, 112.5);
    }
    {
        Queue queue(path);
        queue.push(user.user, t);
        ++t.started;
        queue.push(user.user, t);
    }
    {
        Service s(path, hooks, settings, user);
        for (int n = 0; n < 300 && s.status().find("Pending: 0") == std::string::npos; n++)
            std::this_thread::sleep_for(10ms);
        CHECK(s.status().find("Pending: 0") != std::string::npos);
        settings.audit = false;
        s.configure(settings);
        CHECK(s.observe("not_recorded") == 0);
    }
    std::ifstream stream(log, std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(stream)), {});
    for (auto& value : {settings.app.key, settings.app.secret, user.key})
        CHECK(bytes.find(value) == std::string::npos);
    stream.close();
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(log.c_str(), &db) == SQLITE_OK);
    auto count = [&](const char* sql) {
        sqlite3_stmt* stmt = nullptr;
        CHECK(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK);
        CHECK(sqlite3_step(stmt) == SQLITE_ROW);
        int n = sqlite3_column_int(stmt, 0);
        sqlite3_finalize(stmt);
        return n;
    };
    CHECK(count("SELECT count(*) FROM events WHERE kind='reply' AND code=0") == 1);
    CHECK(count("SELECT count(*) FROM events WHERE kind='reply' AND code=3") == 1);
    CHECK(count("SELECT count(*) FROM events a JOIN events r USING(attempt,queue_id) WHERE "
                "a.kind='attempt' AND r.kind='reply' AND a.queue_id>0") == 2);
    CHECK(count("SELECT count(*) FROM events WHERE kind='finish' AND played=112.5 AND play_id>0") ==
          1);
    CHECK(sqlite3_exec(db, "UPDATE events SET at_ms=0", nullptr, nullptr, nullptr) == SQLITE_OK);
    {
        Journal j(path);
        j.enable(true);
        CHECK(j.write("listener", "open") > 0);
        CHECK(count("SELECT count(*) FROM events") == 1);
    }
    sqlite3_close(db);
    std::filesystem::remove_all(root);
}
