#pragma once

#include <cstdint>
#include <string>

class wxString;

namespace mcp {
void start();
wxString configure(bool enabled, int64_t port, std::string const& token);
void stop();
wxString status();
std::string generate_token();
}
