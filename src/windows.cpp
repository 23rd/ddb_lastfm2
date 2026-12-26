#include "platform.h"
#include <shellapi.h>
#include <windows.h>
namespace platform {
bool browse(const std::string& url) {
    return reinterpret_cast<INT_PTR>(
               ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
}
void notify(const std::string& message) {
    int n = MultiByteToWideChar(CP_UTF8, 0, message.c_str(), -1, nullptr, 0);
    std::wstring text(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, message.c_str(), -1, text.data(), n);
    MessageBoxW(nullptr, text.c_str(), L"Last.fm Scrobbler 2", MB_OK | MB_ICONINFORMATION);
}
} // namespace platform
