#include "monitor.h"
#include <ctime>
#include <utility>

namespace lfm {
using namespace std::chrono_literals;
Monitor::Monitor(Service& service, Read read, std::function<void(const std::string&)> log)
    : service(service), read(std::move(read)), log(std::move(log)), thread(&Monitor::run, this) {}
Monitor::~Monitor() {
    {
        std::lock_guard lock(mutex);
        stop = true;
    }
    cv.notify_one();
    thread.join();
}
void Monitor::configure(bool notify, int seconds) {
    std::lock_guard lock(mutex);
    delay = std::clamp(seconds, 0, 30);
    if (nowPlaying && !notify)
        cancelPlaying();
    nowPlaying = notify;
    cv.notify_one();
}
void Monitor::cancelPlaying() {
    if (service.cancelPlaying() && play)
        play->announced = false;
}
void Monitor::start(uintptr_t item, Track track, double duration) {
    std::lock_guard lock(mutex);
    if (!service.accepting()) {
        play.reset();
        return;
    }
    auto s = read();
    // Restoring a paused track can emit START, PAUSE, START in the same second.
    // Bind to the paused start and date this listen from the subsequent resume.
    if (play && play->item == item && play->track.started == track.started &&
        !(s.paused && play->progress.listened() == 0 && !play->queued))
        return;
    cancelPlaying();
    play.emplace(item, std::move(track), duration);
    play->progress.baseline(Listen::Clock::now(), s.item == item ? s.position : -1);
    play->paused = s.paused;
    if (s.paused)
        play->track.started = 0;
    cv.notify_one();
}
void Monitor::pause(bool paused) {
    std::lock_guard lock(mutex);
    if (paused)
        cancelPlaying();
    if (!play)
        return;
    play->paused = paused;
    auto s = read();
    play->progress.baseline(Listen::Clock::now(), s.item == play->item ? s.position : -1);
    if (!paused && !play->track.started)
        play->track.started = std::time(nullptr);
    cv.notify_one();
}
void Monitor::seek() {
    std::lock_guard lock(mutex);
    if (!play)
        return;
    auto s = read();
    play->progress.baseline(Listen::Clock::now(), s.item == play->item ? s.position : -1);
}
void Monitor::end(uintptr_t item, double hostPlayed, int64_t started) {
    std::lock_guard lock(mutex);
    cancelPlaying();
    if (!play)
        return;
    auto previous = std::move(*play);
    play.reset();
    if (previous.item == item && !previous.queued && previous.progress.eligibleAtEnd(hostPlayed)) {
        if (!previous.track.started)
            previous.track.started = started;
        service.enqueue(previous.track, hostPlayed);
    }
}
void Monitor::clear() {
    std::lock_guard lock(mutex);
    cancelPlaying();
    play.reset();
}
bool Monitor::needsSample() const {
    return play && !play->paused &&
           ((!play->queued && play->progress.timed()) || (nowPlaying && !play->announced));
}
void Monitor::tick() {
    if (!service.accepting()) {
        play.reset();
        return;
    }
    auto s = read();
    auto now = Listen::Clock::now();
    auto& p = *play;
    if (!s.playing || s.item != p.item) {
        p.progress.baseline(now, -1);
        return;
    }
    p.progress.advance(now, s.position);
    if (p.track.started <= 0 && p.progress.listened() > 0)
        p.track.started = std::time(nullptr);
    if (!p.queued && p.progress.scrobbleDue()) {
        p.queued = service.enqueue(p.track, p.progress.listened());
    }
    if (nowPlaying && !p.announced && p.progress.nowPlayingDue(delay)) {
        p.announced = service.playing(p.track);
    }
}
void Monitor::run() {
    std::unique_lock lock(mutex);
    while (!stop) {
        cv.wait(lock, [&] { return stop || needsSample(); });
        if (stop)
            break;
        if (cv.wait_for(lock, 500ms, [&] { return stop || !needsSample(); }))
            continue;
        try {
            tick();
        } catch (const std::exception&) {
            log("Could not update playback. Will check again when the track ends.");
            play->paused = true;
        }
    }
}
} // namespace lfm
