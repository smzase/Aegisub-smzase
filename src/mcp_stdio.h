#pragma once

#include "mcp_tools.h"

#include <boost/asio/io_context.hpp>
#include <functional>
#include <memory>

namespace mcp {
inline constexpr size_t max_request_size = 4 * 1024 * 1024;
using Reply = std::function<void(std::string)>;
using Dispatch = std::function<void(Value, Reply)>;

class StdioListener;
std::shared_ptr<StdioListener> listen_stdio(boost::asio::io_context& io, std::string const& token, Dispatch dispatch);
}
