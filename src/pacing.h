#pragma once
#include <algorithm>
#include <chrono>

namespace lfm {
// All methods, including authentication and manual retries, share this clock.
class Pacing {
  public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Seconds = std::chrono::seconds;

    Time earliest(bool playing = false) const {
        return std::max({next, cooldown, playing ? nextPlaying : Time{}});
    }
    void start(Time now, bool playing) {
        next = now + Seconds(1);
        if (playing)
            nextPlaying = now + Seconds(5);
    }
    void success() {
        penalty = Seconds(60);
    }
    void defer(Time now, Seconds serverDelay, bool limited) {
        if (limited) {
            serverDelay = std::max(serverDelay, penalty);
            penalty = std::min(penalty * 2, Seconds(3600));
        }
        cooldown =
            std::max(cooldown, now + std::clamp(serverDelay, Seconds::zero(), Seconds(31536000)));
    }
    Seconds remaining(Time now) const {
        return std::chrono::ceil<Seconds>(std::max(cooldown, now) - now);
    }

  private:
    Time next{}, nextPlaying{}, cooldown{};
    Seconds penalty{60};
};
} // namespace lfm
