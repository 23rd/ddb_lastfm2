#include "api.h"
#include "check.h"
using namespace lfm;
int main() {
    Credentials app{std::string(32, 'a'), std::string(32, 'b')};
    auto body = sign({{"track", "Я &+"}, {"method", "track.scrobble"}}, app, [&](auto& raw) {
        CHECK(raw == "api_key" + app.key + "methodtrack.scrobbletrackЯ &+" + app.secret);
        return "digest";
    });
    CHECK(body ==
          "api_key=" + app.key + "&method=track.scrobble&track=%D0%AF%20%26%2B&api_sig=digest");
    Track t{"Singer", "Song", "Collection", "Various Artists", "id", "3", 240, 1700000000};
    auto p = scrobbles({t, t});
    CHECK(p.at("albumArtist[1]") == "Various Artists" && p.at("artist[0]") == "Singer");
    CHECK(p.at("timestamp[0]") == "1700000000");
    CHECK(nowPlaying(t).count("timestamp") == 0);
    CHECK(parse("<lfm status='ok'><token>xyz</token></lfm>", "auth.getToken").token == "xyz");
    auto s = parse("<lfm status='ok'><session><name>A&amp;B</name><key>abc</key></session></lfm>",
                   "auth.getSession");
    CHECK(s.session.user == "A&B" && s.session.key == "abc");
    const char* xml =
        "<lfm status='ok'><scrobbles accepted='1' ignored='1'>"
        "<scrobble><ignoredMessage code='0'/></scrobble><scrobble><ignoredMessage code='3'/>"
        "</scrobble></scrobbles></lfm>";
    CHECK(parse(xml, "track.scrobble", 2).ignored == std::vector<int>({0, 3}));
    for (auto bad : {"", xml, "<html/>", "<lfm status='ok'/>"}) {
        try {
            parse(bad, "track.scrobble", 1);
            CHECK(false);
        } catch (const Error& e) {
            CHECK(e.retry);
        }
    }
    for (int code : {9, 11, 14, 29}) {
        try {
            parse("<lfm status='failed'><error code='" + std::to_string(code) + "'/></lfm>",
                  "auth.getSession");
            CHECK(false);
        } catch (const Error& e) {
            CHECK(e.code == code && e.retry == (code == 11 || code == 29));
        }
    }
}
