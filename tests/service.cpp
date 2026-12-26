#include "service.h"
#include "check.h"
using namespace lfm;
using namespace std::chrono_literals;
template <typename F> void waitFor(F until) {
    for (int i = 0; i < 500; ++i) {
        if (until())
            return;
        std::this_thread::sleep_for(10ms);
    }
    CHECK(false);
}
int main() {
    Settings settings{{std::string(32, 'a'), std::string(32, 'b')}, true, true, false};
    std::atomic_int saved = 0, sent = 0, playing = 0;
    std::atomic_bool browser = false;
    Hooks hooks{
        [](auto&) { return "digest"; },
        [&](auto& url) {
            browser = url.find("&token=abc") != std::string::npos;
            return browser.load();
        },
        [&](auto&, auto& session) { saved = session.key.empty() ? -1 : 1; }, [](auto&) {},
        [&](const std::string& body, auto&) -> std::string {
            if (body.find("auth.getToken") != body.npos)
                return "<lfm status='ok'><token>abc</token></lfm>";
            if (body.find("auth.getSession") != body.npos)
                return "<lfm "
                       "status='ok'><session><name>listener</name><key>sk</key></session></lfm>";
            CHECK(body.find("sk=sk") != body.npos);
            if (body.find("track.updateNowPlaying") != body.npos) {
                ++playing;
                return "<lfm status='ok'><nowplaying><ignoredMessage code='0'/></nowplaying></lfm>";
            }
            CHECK(body.find("track.scrobble") != body.npos);
            if (++sent == 1)
                throw Error("offline");
            if (sent == 3)
                return "<lfm status='failed'><error code='9'/></lfm>";
            return "<lfm status='ok'><scrobbles accepted='1' ignored='0'><scrobble><ignoredMessage "
                   "code='0'/></scrobble></scrobbles></lfm>";
        }};
    Service s(":memory:", hooks, settings, {});
    Track t{"artist", "song", "", "", "", "", 300, 1234};
    s.connect();
    waitFor([&] { return saved == 1; });
    CHECK(browser);
    settings.conflict = true;
    s.configure(settings);
    s.finished(t);
    CHECK(s.status().find("Pending: 0") != std::string::npos);
    settings.conflict = false;
    s.configure(settings);
    s.playing(t);
    s.finished(t);
    waitFor([&] { return playing == 1 && s.status().find("Will retry") != std::string::npos; });
    CHECK(s.status().find("Pending: 1") != std::string::npos);
    s.retry();
    waitFor([&] { return s.status().find("Pending: 0") != std::string::npos; });
    t.started++;
    s.finished(t);
    waitFor([&] { return saved == -1; });
    CHECK(s.status().find("Invalid session") != std::string::npos);
}
