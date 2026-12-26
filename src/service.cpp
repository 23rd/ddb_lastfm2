#include "service.h"
#include <algorithm>
#include <ctime>
#include <utility>
using namespace std::chrono_literals;
namespace lfm {
Service::Service(const std::string& path, Hooks callbacks, Settings initial, Session restored)
    : queue(path), journal(path), hooks(std::move(callbacks)), settings(std::move(initial)),
      session(std::move(restored)) {
    auto until = queue.resumeAt();
    auto wall = std::time(nullptr);
    if (until > wall)
        pacing.defer(Clock::now(), std::chrono::seconds(until - wall), false);
    journal.enable(settings.audit && settings.enabled && !settings.conflict);
    journal.write(session.user, "open");
    worker = std::thread(&Service::run, this);
}
Service::~Service() {
    {
        std::lock_guard lock(mutex);
        stop = true;
    }
    cv.notify_one();
    worker.join();
    journal.write(session.user, "close");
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
    bool audit = next.audit && next.enabled && !next.conflict;
    if (journal.active() != audit) {
        if (!audit)
            journal.write(session.user, "close");
        journal.enable(audit);
        if (audit)
            journal.write(session.user, "open");
    }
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
    if (connecting)
        return;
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
bool Service::accepting() {
    std::lock_guard lock(mutex);
    return active();
}
bool Service::playing(const Track& t) {
    std::lock_guard lock(mutex);
    if (!active() || !settings.nowPlaying)
        return false;
    current = t;
    cv.notify_one();
    return true;
}
bool Service::cancelPlaying() {
    std::lock_guard lock(mutex);
    bool pending = current.has_value();
    current.reset();
    cv.notify_one();
    return pending;
}
bool Service::enqueue(const Track& t, double played) {
    std::lock_guard lock(mutex);
    if (!active() || t.started <= 0)
        return false;
    auto row = queue.push(session.user, t);
    journal.write(session.user, row ? "queued" : "coalesced", t, t.duration, played, row);
    if (flush == Time::max() && delay == 5)
        flush = {};
    cv.notify_one();
    return true;
}
int64_t Service::observe(const char* event, const Track& track, double duration, double played) {
    std::lock_guard lock(mutex);
    return journal.write(session.user, event, track, duration, played);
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
    auto remaining = pacing.remaining(Clock::now());
    if (remaining > 0s)
        description += " | API cooldown: " + std::to_string(remaining.count()) + " s";
    description += "\nRequests since launch — Now Playing: " + std::to_string(updates) +
                   " | Batches: " + std::to_string(batches) +
                   " | Auth: " + std::to_string(authorizations);
    if (journal.active())
        description += journal.failed() ? "\nPlayback log incomplete. Check disk access."
                                        : "\nPlayback log active (7 days)";
    if (!message.empty())
        description += "\n" + message;
    return description;
}

void Service::run() {
    std::unique_lock lock(mutex);
    while (!stop) {
        Job job;
        auto now = Clock::now();
        auto auth = connecting ? std::max(poll, pacing.earliest()) : Time::max();
        auto playing = active() && current ? pacing.earliest(true) : Time::max();
        auto batchDue = active() ? std::max(flush, pacing.earliest()) : Time::max();
        if (connecting && !token.empty() && now >= expires) {
            connecting = false;
            token.clear();
            report("Authorization timed out. Connect again.");
            continue;
        }
        if (now >= auth)
            job = token.empty() ? Job::Token : Job::Session;
        else if (now >= playing)
            job = Job::Playing;
        else if (now >= batchDue)
            job = Job::Batch;
        else {
            auto deadline = std::min({auth, playing, batchDue});
            if (connecting && !token.empty())
                deadline = std::min(deadline, expires);
            if (deadline == Time::max())
                cv.wait(lock);
            else
                cv.wait_until(lock, deadline);
            continue;
        }
        auto generation = revision;
        auto app = settings.app;
        Batch batch;
        auto user = session.user;
        int64_t attempt = 0;
        auto record = [&](const char* event, int code, const Reply* reply = nullptr) {
            if (!attempt)
                return;
            for (size_t i = 0; i < batch.tracks.size(); ++i) {
                auto& t = batch.tracks[i];
                auto result = reply ? reply->ignored[i] : code;
                journal.write(user, event, t, t.duration, 0, batch.ids[i], result, attempt);
            }
        };
        try {
            Params params;
            if (job == Job::Token)
                params = {{"method", "auth.getToken"}};
            else if (job == Job::Session) {
                params = {{"method", "auth.getSession"}, {"token", token}};
            } else if (job == Job::Playing) {
                auto track = std::exchange(current, std::nullopt);
                params = nowPlaying(*track);
                batch.tracks.push_back(std::move(*track));
                batch.ids.push_back(0);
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
            if (job == Job::Playing)
                ++updates;
            else if (job == Job::Batch)
                ++batches;
            else
                ++authorizations;
            if (!batch.tracks.empty() && journal.active()) {
                attempt =
                    journal.write(user, job == Job::Playing ? "now_request" : "batch_request");
                record("attempt", 0);
            }
            pacing.start(Clock::now(), job == Job::Playing);
            lock.unlock();
            auto xml = hooks.send(sign(params, app, hooks.md5), stop);
            auto reply = parse(xml, params.at("method"), batch.ids.size());
            lock.lock();
            record("reply", 0, &reply);
            attempt = 0;
            pacing.success();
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
                pollDelay = 3;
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
                if (job == Job::Playing && !rejected)
                    hooks.log("Now Playing accepted.");
                if (job == Job::Batch && !rejected)
                    report("Accepted " + std::to_string(batch.ids.size()) + " scrobble(s).");
            }
        } catch (const std::exception& e) {
            if (!lock.owns_lock())
                lock.lock();
            auto err = dynamic_cast<const Error*>(&e);
            int code = err ? err->code : 0;
            bool transient = !err || err->retry;
            record("error", code);
            bool limited = code == 29 || code == 429;
            if (limited || (err && err->retryAfter > 0)) {
                auto at = Clock::now();
                pacing.defer(at, std::chrono::seconds(err->retryAfter), limited);
                try {
                    queue.deferUntil(std::time(nullptr) + pacing.remaining(at).count() + 1);
                } catch (const Error&) {
                    hooks.log("Could not persist API cooldown.");
                }
            }
            if (stop || generation != revision)
                continue;
            if (job == Job::Session && (code == 14 || transient) && Clock::now() < expires) {
                poll = Clock::now() + std::chrono::seconds(code == 14 ? pollDelay : 10);
                pollDelay = std::min(pollDelay + 2, 10);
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
