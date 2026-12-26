#include "pacing.h"
#include "check.h"
#include "service.h"
#include <filesystem>

using namespace lfm;
using namespace std::chrono_literals;
int main() {
    Pacing p;
    auto now = Pacing::Time{} + 100s;
    p.start(now, true);
    CHECK(p.earliest() == now + 1s);
    CHECK(p.earliest(true) == now + 5s);
    p.defer(now, 0s, true);
    CHECK(p.earliest() == now + 60s);
    p.defer(now + 60s, 10s, true);
    CHECK(p.earliest(true) == now + 180s);
    p.success();
    p.defer(now + 180s, 1200s, true);
    CHECK(p.earliest() == now + 1380s);

    Settings cfg{{std::string(32, 'a'), std::string(32, 'b')}, true, true, false};
    Session user{"listener", "sk"};
    Track t{"artist", "track", "", "", "", "", 300, 1234};
    for (auto code : {29, 429}) {
        int calls = 0;
        Hooks hooks{[](auto&) { return "hash"; }, [](auto&) { return false; }, [](auto&, auto&) {},
                    [](auto&) {},
                    [&](auto&, auto&) -> std::string {
                        ++calls;
                        if (code == 429)
                            throw Error("limited", 429, true, 600);
                        return "<lfm status='failed'><error code='29'/></lfm>";
                    }};
        auto path =
            std::filesystem::temp_directory_path() /
            ("ddb-limit-" + std::to_string(Pacing::Clock::now().time_since_epoch().count()));
        {
            Service s(path.string(), hooks, cfg, user);
            s.enqueue(t);
            for (int n = 0; n < 200 && s.status().find("cooldown") == std::string::npos; n++)
                std::this_thread::sleep_for(10ms);
            CHECK(s.status().find("cooldown") != std::string::npos);
            for (int n = 0; n < 100; ++n) {
                s.playing(t);
                s.retry();
            }
            s.connect();
            CHECK(s.status().find("Now Playing: 0 | Batches: 1 | Auth: 0") != std::string::npos);
        }
        {
            Service s(path.string(), hooks, cfg, user);
            CHECK(s.status().find("cooldown") != std::string::npos);
            s.retry();
            s.playing(t);
            std::this_thread::sleep_for(50ms);
        }
        CHECK(calls == 1);
        {
            Queue q(path.string());
            CHECK(q.count(user.user) == 1);
            CHECK(q.resumeAt() >= std::time(nullptr) + (code == 429 ? 598 : 58));
        }
        std::filesystem::remove(path);
    }
}
