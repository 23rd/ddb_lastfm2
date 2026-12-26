#pragma once
#include "listen.h"
#include "service.h"
#include <utility>

namespace lfm {
struct Sample {
    uintptr_t item;
    double position;
    bool playing;
    bool paused = false;
};

// Only this thread polls the host. A slow Last.fm request cannot delay
// recording a qualified play to SQLite.
class Monitor {
  public:
    using Read = std::function<Sample()>;
    Monitor(Service& service, Read read, std::function<void(const std::string&)> log);
    ~Monitor();
    void configure(bool nowPlaying, int delay);
    void start(uintptr_t item, Track track, double duration);
    void pause(bool paused);
    void seek();
    void end(uintptr_t item, double hostPlayed, int64_t started);
    void clear();

  private:
    struct Play {
        Play(uintptr_t id, Track metadata, double duration)
            : item(id), track(std::move(metadata)), progress(duration) {}
        uintptr_t item;
        Track track;
        Listen progress;
        bool queued = false, announced = false, paused = false;
    };
    void run();
    void tick();
    bool needsSample() const;
    void cancelPlaying();

    Service& service;
    Read read;
    std::function<void(const std::string&)> log;
    std::optional<Play> play;
    int delay = 5;
    bool nowPlaying = true, stop = false;
    std::mutex mutex;
    std::condition_variable cv;
    std::thread thread;
};
} // namespace lfm
