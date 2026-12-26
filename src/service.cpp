#include "service.h"
#include <algorithm>
#include <utility>
using namespace std::chrono_literals;
namespace lfm {
Service::Service(const std::string& path, Hooks callbacks, Settings initial, Session restored)
    : queue(path), hooks(std::move(callbacks)), settings(std::move(initial)),
      session(std::move(restored)), worker(&Service::run, this) {}
Service::~Service() {
    {
        std::lock_guard lock(mutex);
        stop = true;
    }
    cv.notify_one();
    worker.join();
}
bool Service::active() const {
    return !connecting && settings.enabled && !settings.conflict && settings.app.valid() &&
           !session.key.empty() && !session.user.empty();
}
void Service::report(std::string text) {
    message = std::move(text);
    hooks.log(message);
}
void Service::reset() {
    ++revision;
    connecting = false;
    token.clear();
    current.reset();
    flush = {};
    delay = 5;
    cv.notify_one();
}
void Service::configure(Settings next) {
    std::lock_guard lock(mutex);
    if (settings.app.key != next.app.key || settings.app.secret != next.app.secret) {
        reset();
        session = {};
        hooks.save(next.app, session);
        message = "Credentials changed. Connect again.";
    } else if (settings.enabled != next.enabled || settings.conflict != next.conflict) {
        flush = {};
        delay = 5;
        current.reset();
    }
    if (!next.nowPlaying)
        current.reset();
    settings = std::move(next);
    cv.notify_one();
}
void Service::connect() {
    std::lock_guard lock(mutex);
    reset();
    if (!settings.app.valid()) {
        report("Enter the API key and shared secret in plugin settings.");
        return;
    }
    connecting = true;
    poll = {};
    report("Requesting authorization...");
}
void Service::disconnect() {
    std::lock_guard lock(mutex);
    reset();
    session = {};
    hooks.save(settings.app, session);
    report("Disconnected. Pending tracks retained.");
}
void Service::retry() {
    std::lock_guard lock(mutex);
    flush = {};
    delay = 5;
    cv.notify_one();
}
void Service::playing(std::optional<Track> t) {
    std::lock_guard lock(mutex);
    if (active() && settings.nowPlaying)
        current = std::move(t);
    else
        current.reset();
    cv.notify_one();
}
void Service::finished(const Track& t) {
    std::lock_guard lock(mutex);
    if (!active())
        return;
    queue.push(session.user, t);
    if (flush == Time::max() && delay == 5)
        flush = {};
    cv.notify_one();
}
std::string Service::status() {
    std::lock_guard lock(mutex);
    std::string description =
        session.user.empty()
            ? "Not connected"
            : session.user + " | Pending: " + std::to_string(queue.count(session.user));
    if (settings.conflict)
        description += " | Paused: disable the built-in scrobbler";
    else if (!settings.enabled)
        description += " | Scrobbling disabled";
    if (!message.empty())
        description += "\n" + message;
    return description;
}

void Service::run() {
    std::unique_lock lock(mutex);
    while (!stop) {
        Job job;
        auto now = Clock::now();
        if (connecting && now >= poll)
            job = token.empty() ? Job::Token : Job::Session;
        else if (active() && current)
            job = Job::Playing;
        else if (active() && now >= flush)
            job = Job::Batch;
        else {
            auto deadline =
                std::min(connecting ? poll : Time::max(), active() ? flush : Time::max());
            if (deadline == Time::max())
                cv.wait(lock);
            else
                cv.wait_until(lock, deadline);
            continue;
        }
        auto generation = revision;
        auto app = settings.app;
        try {
            Params params;
            Batch batch;
            if (job == Job::Token)
                params = {{"method", "auth.getToken"}};
            else if (job == Job::Session) {
                if (now >= expires)
                    throw Error("Authorization timed out. Connect again.", 0, false);
                params = {{"method", "auth.getSession"}, {"token", token}};
            } else if (job == Job::Playing) {
                auto track = std::exchange(current, std::nullopt);
                params = nowPlaying(*track);
                params["sk"] = session.key;
            } else {
                batch = queue.next(session.user);
                if (batch.ids.empty()) {
                    flush = Time::max();
                    delay = 5;
                    continue;
                }
                params = scrobbles(batch.tracks);
                params["sk"] = session.key;
            }
            lock.unlock();
            auto xml = hooks.send(sign(params, app, hooks.md5), stop);
            auto reply = parse(xml, params.at("method"), batch.ids.size());
            lock.lock();
            // The server may have committed these rows during a local account switch.
            if (job == Job::Batch)
                queue.acknowledge(batch, reply.ignored);
            if (stop || revision != generation)
                continue;
            if (job == Job::Token) {
                token = reply.token;
                auto url = authorizationUrl(app, token);
                lock.unlock();
                bool opened = hooks.openBrowser(url);
                lock.lock();
                if (stop || revision != generation)
                    continue;
                if (!opened)
                    throw Error("Could not open the browser.", 0, false);
                report("Approve access in the browser.");
                poll = Clock::now() + 2s;
                expires = Clock::now() + 5min;
            } else if (job == Job::Session) {
                reset();
                session = reply.session;
                hooks.save(app, session);
                report("Connected to Last.fm.");
            } else {
                if (job == Job::Batch) {
                    delay = 5;
                    flush = {};
                }
                auto rejected = 0;
                for (auto code : reply.ignored) {
                    if (!code)
                        continue;
                    ++rejected;
                    if (job == Job::Batch && code >= 4)
                        flush = Clock::now() + 15min;
                    report(std::string(job == Job::Batch ? "Scrobble" : "Now Playing") +
                           " ignored (code " + std::to_string(code) + ").");
                }
                if (job == Job::Batch && !rejected)
                    report("Accepted " + std::to_string(batch.ids.size()) + " scrobble(s).");
            }
        } catch (const std::exception& e) {
            if (!lock.owns_lock())
                lock.lock();
            if (stop || generation != revision)
                continue;
            auto err = dynamic_cast<const Error*>(&e);
            int code = err ? err->code : 0;
            bool transient = !err || err->retry;
            if (job == Job::Session && (code == 14 || transient) && Clock::now() < expires) {
                poll = Clock::now() + (code == 14 ? 3s : 10s);
                continue;
            }
            if (job == Job::Token || job == Job::Session) {
                connecting = false;
                token.clear();
            } else if (code == 9) {
                reset();
                session = {};
                hooks.save(app, session);
                report("Invalid session. Connect again.");
                continue;
            } else if (job == Job::Batch) {
                if (transient) {
                    flush = Clock::now() + std::chrono::seconds(delay);
                    delay = std::min(delay * 2, 900);
                } else {
                    delay = -1;
                    flush = Time::max();
                }
            }
            std::string reason = err ? err->what() : "Internal scrobbler error";
            if (code)
                reason += " (" + std::to_string(code) + ")";
            if (job == Job::Batch)
                reason += transient ? ". Will retry." : ". Queue paused. Check settings and retry.";
            report(reason);
        }
    }
}
} // namespace lfm
