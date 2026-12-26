#include "platform.h"
#include <gio/gio.h>
namespace platform {
bool browse(const std::string& url) {
    return g_app_info_launch_default_for_uri(url.c_str(), nullptr, nullptr);
}
void notify(const std::string& message) {
    // The full status is also written to the DeaDBeeF log.
    const char* args[] = {"notify-send", "Last.fm Scrobbler 2", message.c_str(), nullptr};
    g_spawn_async(nullptr, const_cast<char**>(args), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr,
                  nullptr, nullptr);
}
} // namespace platform
