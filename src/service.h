#pragma once
#include "journal.h"
#include "pacing.h"
#include "queue.h"
#include <chrono>
#include <condition_variable>
#include <optional>
#include <thread>

namespace lfm {
struct Hooks {
    Digest md5;
    std::function<bool(const std::string&)> openBrowser;
    std::function<void(const Credentials&, const Session&)> save;
    std::function<void(const std::string&)> log;
    Transport send = post;
};
struct Settings {
    Credentials app;
    bool enabled = false;
    bool nowPlaying = true;
    bool conflict = false;
    bool audit = false;
};

class Service {
  public:
    Service(const std::string& path, Hooks callbacks, Settings initial, Session restored);
    ~Service();
    void configure(Settings settings);
    void connect();
    void disconnect();
    void retry();
    bool accepting();
    bool playing(const Track& track);
    bool cancelPlaying();
    bool enqueue(const Track& track, double played = 0);
    std::string status();
    int64_t observe(const char* event, const Track& track = {}, double duration = 0,
                    double played = 0);

  private:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    enum class Job { Token, Session, Playing, Batch };
    bool active() const;
    void reset();
    void report(std::string text);
    void run();
    Queue queue;
    Journal journal;
    Hooks hooks;
    Settings settings;
    Session session;
    std::mutex mutex;
    std::condition_variable cv;
    std::atomic_bool stop{false};
    unsigned revision = 0;
    std::optional<Track> current;
    std::string token, message;
    bool connecting = false;
    Time poll{}, expires{}, flush{};
    Pacing pacing;
    uint64_t updates = 0, batches = 0, authorizations = 0;
    int delay = 5;
    int pollDelay = 3;
    std::thread worker;
};
} // namespace lfm
