#include "queue.h"
#include "check.h"
#include <chrono>
#include <filesystem>
using namespace lfm;

int main() {
    auto path = std::filesystem::temp_directory_path() /
                ("ddb_lastfm2-test-" +
                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Track t{"A", "B", "C", "D", "E", "F", 305, 100};
    {
        Queue q(path.string());
        q.push("second", t);
        for (int i = 52; i > 0; --i) {
            t.started = i;
            q.push("first", t);
            q.push("first", t);
        }
    }
    {
        Queue q(path.string());
        CHECK(q.count("first") == 52);
        auto batch = q.next("first");
        CHECK(batch.ids.size() == 50 && batch.tracks.front().started == 1 &&
              batch.tracks.back().started == 50);
        CHECK(batch.tracks[0].albumArtist == "D" && batch.tracks[0].duration == 305);
        try {
            q.acknowledge(batch, {0});
            CHECK(false);
        } catch (const Error&) {
        }
        CHECK(q.count("first") == 52);
        std::vector<int> codes(50);
        codes[1] = 3;
        codes[2] = 4;
        codes[3] = 5;
        codes[4] = 98;
        q.acknowledge(batch, codes);
        CHECK(q.count("first") == 5 && q.next("first").tracks[0].started == 3);
        CHECK(q.count("second") == 1);
    }
    std::filesystem::remove(path);
}
