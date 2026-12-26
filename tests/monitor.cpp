#include "monitor.h"
#include "check.h"
#include <ctime>

using namespace lfm;
using namespace std::chrono_literals;
int main() {
    Settings settings{{std::string(32, 'a'), std::string(32, 'b')}, true, true, false};
    using Clock = Listen::Clock;
    auto began = Clock::now();
    std::atomic_int announced = 0, submitted = 0;
    Hooks hooks{
        [](auto&) { return "hash"; }, [](auto&) { return false; }, [](auto&, auto&) {},
        [](auto&) {},
        [&](const std::string& body, auto&) -> std::string {
            auto elapsed = Clock::now() - began;
            if (body.find("track.updateNowPlaying") != body.npos) {
                CHECK(elapsed >= 5s);
                ++announced;
                return "<lfm status='ok'><nowplaying><ignoredMessage code='0'/></nowplaying></lfm>";
            }
            CHECK(body.find("track.scrobble") != body.npos);
            CHECK(elapsed >= 15500ms);
            ++submitted;
            return "<lfm status='ok'><scrobbles accepted='1' ignored='0'><scrobble><ignoredMessage "
                   "code='0'/></scrobble></scrobbles></lfm>";
        }};
    Service s(":memory:", hooks, settings, {"test", "sk"});
    Monitor m(
        s,
        [&] {
            return Sample{1, std::chrono::duration<double>(Clock::now() - began).count(), true};
        },
        [](auto&) {});
    Track track{"A", "Song", "", "", "", "", 31, std::time(nullptr)};
    m.start(1, track, 31);
    // Short skips must never reach the network.
    for (int i = 0; i < 50; ++i) {
        m.end(1, 0.1, track.started);
        m.start(1, track, 31);
    }
    while (Clock::now() - began < 22s && s.status().find("Accepted 1") == std::string::npos)
        std::this_thread::sleep_for(50ms);
    CHECK(announced == 1 && submitted == 1);
    CHECK(s.status().find("Pending: 0") != std::string::npos);
    CHECK(s.status().find("Now Playing: 1 | Batches: 1 | Auth: 0") != std::string::npos);
    m.pause(true);
    m.pause(false);
    m.end(1, 17, track.started);
    m.end(1, 17, track.started);
    std::this_thread::sleep_for(1200ms);
    CHECK(s.status().find("Pending: 0") != std::string::npos);
    CHECK(announced == 1 && submitted == 1);
}
