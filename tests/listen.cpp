#include "listen.h"
#include "check.h"
using namespace lfm;
using namespace std::chrono_literals;
int main() {
    auto at = Listen::Time{} + 1h;
    Listen t(200);
    t.baseline(at, 192);
    CHECK(!t.nowPlayingDue(0));
    t.advance(at += 1h, 192);
    CHECK(!t.nowPlayingDue(5) && !t.scrobbleDue());
    for (int i = 1; i <= 4; ++i)
        t.advance(at += 1s, 192 + i);
    CHECK(!t.nowPlayingDue(5) && t.nowPlayingDue(0));
    t.baseline(at += 10min, 196);
    t.advance(at += 1s, 197);
    CHECK(t.nowPlayingDue(5) && !t.scrobbleDue());
    t.advance(at += 1s, 5);
    t.advance(at += 1s, 160);
    t.advance(at += 1s, 160);
    t.advance(at += 10min, 192);
    CHECK(t.listened() == 5);
    t.baseline(at, 0);
    for (int i = 1; i <= 94; i++)
        t.advance(at += 1s, i);
    CHECK(!t.scrobbleDue() && t.nowPlayingDue(30));
    t.advance(at += 1s, 95);
    CHECK(t.scrobbleDue());
    CHECK(!Listen(30).eligibleAtEnd(60));
    CHECK(Listen(30.1).eligibleAtEnd(15.1));
    CHECK(!Listen(-1).eligibleAtEnd(600));
    CHECK(!Listen(500).eligibleAtEnd(239.99));
    CHECK(Listen(500).eligibleAtEnd(240));
    CHECK(!Listen(500).eligibleAtEnd(INFINITY));
    CHECK(!Listen(500).eligibleAtEnd(NAN));
    Listen longTrack(900);
    longTrack.baseline(at, 0);
    for (int i = 1; i <= 480; ++i)
        longTrack.advance(at += 500ms, i * 0.5 + (i % 2) * 0.03);
    CHECK(longTrack.listened() == 240 && longTrack.scrobbleDue());
}
