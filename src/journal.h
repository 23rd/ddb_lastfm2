#pragma once
#include "api.h"

struct sqlite3;
struct sqlite3_stmt;
namespace lfm {
// Called under Service's mutex. Diagnostics must never change delivery.
class Journal {
  public:
    explicit Journal(const std::string& queuePath);
    ~Journal();
    Journal(const Journal&) = delete;
    Journal& operator=(const Journal&) = delete;
    void enable(bool on) noexcept;
    bool active() const {
        return enabled;
    }
    bool failed() const {
        return broken;
    }
    int64_t write(const std::string& user, const char* kind, const Track& track = {},
                  double duration = 0, double played = 0, int64_t row = 0, int code = 0,
                  int64_t attempt = 0) noexcept;

  private:
    void close() noexcept;
    std::string path;
    sqlite3* db = nullptr;
    sqlite3_stmt* append = nullptr;
    int64_t purgeAt = 0;
    bool enabled = false, broken = false;
};
} // namespace lfm
