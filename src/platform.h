#pragma once
#include <string>
namespace platform {
bool browse(const std::string& url);
void notify(const std::string& message);
} // namespace platform
