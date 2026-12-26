#pragma once
#include "api.h"
#include <memory>
#include <mutex>

struct sqlite3;
namespace lfm {
struct Batch {
    std::vector<int64_t> ids;
    std::vector<Track> tracks;
};
class Queue {
  public:
    explicit Queue(const std::string& path);
    int64_t push(const std::string& user, const Track& track);
    Batch next(const std::string& user);
    int64_t resumeAt();
    void deferUntil(int64_t timestamp);
    int count(const std::string& user);
    void acknowledge(const Batch& batch, const std::vector<int>& codes);

  private:
    std::mutex mutex;
    std::unique_ptr<sqlite3, int (*)(sqlite3*)> db;
};
} // namespace lfm
