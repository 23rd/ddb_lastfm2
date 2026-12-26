#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace lfm {
// One playback of one track, independent of the transport and queue.
class Listen {
  public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;

    static double threshold(double duration) {
        return std::isfinite(duration) && duration > 30 ? std::min(duration / 2, 240.0)
                                                        : std::numeric_limits<double>::infinity();
    }
    explicit Listen(double duration) : required(threshold(duration)) {}

    // The player's position includes seeks. Use only contiguous advances bounded
    // by elapsed time, and start a new segment after a seek, pause or long gap.
    void baseline(Time at, double pos) {
        last = at;
        position = pos;
        segment = 0;
        elapsed = 0;
    }
    void advance(Time at, double pos) {
        double seconds = std::chrono::duration<double>(at - last).count();
        double delta = pos - position;
        if (!std::isfinite(delta) || pos < 0 || position < 0 || delta < 0 || seconds <= 0 ||
            seconds > 2 || delta > seconds + 0.15) {
            baseline(at, pos);
            return;
        }
        last = at;
        position = pos;
        if (delta == 0)
            return;
        // Decoded blocks cross sample boundaries. Cap a segment, not each
        // individual reading, to avoid drifting behind on long tracks.
        double previous = std::min(segment, elapsed);
        elapsed += seconds;
        segment += delta;
        played += std::min(segment, elapsed) - previous;
    }
    bool nowPlayingDue(int delay) const {
        return played > 0 && played >= std::clamp(delay, 0, 30);
    }
    bool scrobbleDue() const {
        return played >= required;
    }
    bool eligibleAtEnd(double hostPlayed) const {
        return std::isfinite(hostPlayed) && hostPlayed >= required;
    }
    bool timed() const {
        return std::isfinite(required);
    }
    double listened() const {
        return played;
    }

  private:
    const double required;
    Time last{};
    double position = -1, played = 0, segment = 0, elapsed = 0;
};
} // namespace lfm
