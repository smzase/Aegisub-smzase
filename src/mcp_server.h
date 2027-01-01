#pragma once

#include <cstdint>
#include <string>

class wxString;

namespace mcp {
void start();
wxString configure(bool enabled, std::string const& transport, bool headless, int64_t port, std::string const& token);
void stop();
wxString status();
std::string generate_token();
int run_stdio();
int run_headless();
std::string stdio_config(std::string const& executable, std::string const& token, bool headless);
}
