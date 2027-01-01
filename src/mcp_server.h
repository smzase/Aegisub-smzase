#pragma once

#include <cstdint>
#include <string>

class wxString;

namespace mcp {
void start();
wxString configure(bool enabled, std::string const& transport, int64_t port, std::string const& token);
void stop();
wxString status();
std::string generate_token();
int run_stdio();
std::string stdio_config(std::string const& executable, std::string const& token);
}
