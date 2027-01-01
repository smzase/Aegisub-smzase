#include "mcp_server.h"
#include "mcp_stdio.h"

#include <libaegisub/util.h>

#include <boost/asio/read_until.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/write.hpp>
#include <boost/uuid/name_generator_sha1.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <limits>
#include <map>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <boost/asio/windows/overlapped_ptr.hpp>
#include <boost/asio/windows/stream_handle.hpp>
#include <fcntl.h>
#include <io.h>
#else
#include <boost/asio/local/stream_protocol.hpp>
#include <cerrno>
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace mcp {
namespace {
namespace net = boost::asio;
using Error = boost::system::error_code;
#ifdef _WIN32
using Stream = net::windows::stream_handle;
#else
using Local = net::local::stream_protocol;
using Stream = Local::socket;
#endif

// Derive a stable rendezvous name without exposing the bearer token in the
// pipe name, filesystem or process arguments. Authenticate separately below.
std::string endpoint(std::string const& token) {
	boost::uuids::name_generator_sha1 name(boost::uuids::uuid{});
	auto id = boost::uuids::to_string(name(token));
#ifdef _WIN32
	return R"(\\.\pipe\aegisub-mcp-)" + id;
#else
	return "/tmp/aegisub-mcp-" + std::to_string(geteuid()) + "/" + id;
#endif
}

struct Session {
	Stream stream;
	net::steady_timer timeout;
	std::string input, output;
	bool authenticated = false;

	explicit Session(Stream socket) : stream(std::move(socket)), timeout(stream.get_executor()) { }
};

#ifdef _WIN32
void assign_pipe(Stream& stream, HANDLE pipe) {
	if (pipe == INVALID_HANDLE_VALUE) throw std::system_error(GetLastError(), std::system_category());
	Error ec;
	stream.assign(pipe, ec);
	if (ec) {
		CloseHandle(pipe);
		throw boost::system::system_error(ec);
	}
}

void connect_pipe(Stream& stream, std::string const& path) {
	// Another client may be connecting while the editor creates the next instance.
	for (int attempt = 0; attempt < 16; ++attempt) {
		auto pipe = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
		                        FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
		if (pipe != INVALID_HANDLE_VALUE) return assign_pipe(stream, pipe);
		if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeA(path.c_str(), 1000))
			throw std::system_error(GetLastError(), std::system_category());
	}
	throw std::runtime_error("All stdio connections are busy");
}
#else
void check_socket_directory(std::string const& path, bool create) {
	auto dir = path.substr(0, path.rfind('/'));
	if (create && mkdir(dir.c_str(), 0700) && errno != EEXIST)
		throw std::system_error(errno, std::generic_category());
	struct stat st{};
	if (lstat(dir.c_str(), &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077))
		throw std::runtime_error("Expected a private MCP socket directory");
}
#endif
}

// The editor owns the local endpoint. Each client launches a short-lived
// copy of the executable with --mcp-stdio, without creating a second project.
class StdioListener {
	net::io_context& io;
	std::string const token;
	std::string const path;
	Dispatch dispatch;
	std::map<uint64_t, Session> sessions;
	uint64_t next_id = 0;
#ifdef _WIN32
	Stream pending{io};
	net::steady_timer retry{io};

	void accept_next() {
		try {
			accept();
		}
		catch (std::exception const&) {
			// A transient failure creating a new pipe must not terminate the
			// editor or interrupt clients already working on a project.
			retry.expires_after(std::chrono::seconds(1));
			retry.async_wait([this](Error ec) { if (!ec) accept_next(); });
		}
	}

	void accept(bool first = false) {
		DWORD flags = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
		if (first) flags |= FILE_FLAG_FIRST_PIPE_INSTANCE;
		auto pipe = CreateNamedPipeA(path.c_str(), flags, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
		                             PIPE_UNLIMITED_INSTANCES, 65536, 65536, 0, nullptr);
		assign_pipe(pending, pipe);
		net::windows::overlapped_ptr op(io, [this](Error ec, size_t) {
			auto connected = std::move(pending);
			accept_next();
			if (!ec) start(std::move(connected));
		});
		if (ConnectNamedPipe(pipe, op.get())) {
			op.release();
			return;
		}
		auto error = GetLastError();
		if (error == ERROR_IO_PENDING) op.release();
		else if (error == ERROR_PIPE_CONNECTED) op.complete({}, 0);
		else op.complete(Error(error, net::error::get_system_category()), 0);
	}
#else
	Local::acceptor acceptor{io};

	void accept() {
		acceptor.async_accept([this](Error ec, Stream stream) {
			if (!ec) start(std::move(stream));
			if (ec != net::error::operation_aborted) accept();
		});
	}
#endif

	void start(Stream socket) {
		if (sessions.size() >= 16) return;
		auto id = ++next_id;
		auto& session = sessions.try_emplace(id, std::move(socket)).first->second;
		session.timeout.expires_after(std::chrono::seconds(10));
		session.timeout.async_wait([this, id](Error ec) {
			auto it = sessions.find(id);
			if (!ec && it != sessions.end() && !it->second.authenticated) {
				Error ignored;
				it->second.stream.close(ignored);
			}
		});
		read(id);
	}

	void read(uint64_t id) {
		auto& session = sessions.at(id);
		auto limit = session.authenticated ? max_request_size + 1 : token.size() + 1;
		net::async_read_until(session.stream, net::dynamic_buffer(session.input, limit), '\n',
			[this, id](Error ec, size_t count) {
				if (ec) {
					sessions.erase(id);
					return;
				}
				auto& client = sessions.at(id);
				std::string_view line(client.input.data(), count - 1);
				if (!client.authenticated) {
					if (line != token) {
						sessions.erase(id);
						return;
					}
					client.timeout.cancel();
					client.authenticated = true;
					client.input.erase(0, count);
					return write(id, "ok");
				}
				auto request = json::parse(line, ec);
				client.input.erase(0, count);
				if (ec) return write(id, R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})");
				dispatch(std::move(request), [this, id](std::string result) { write(id, std::move(result)); });
			});
	}

	void write(uint64_t id, std::string response) {
		auto& client = sessions.at(id);
		// An empty line acknowledges a notification only on the private channel.
		response += '\n';
		client.output = std::move(response);
		net::async_write(client.stream, net::buffer(client.output), [this, id](Error ec, size_t) {
			if (ec) sessions.erase(id);
			else read(id);
		});
	}

public:
	StdioListener(net::io_context& io, std::string const& token, Dispatch dispatch)
	: io(io), token(token), path(endpoint(token)), dispatch(std::move(dispatch)) {
#ifdef _WIN32
		accept(true);
#else
		check_socket_directory(path, true);
		Local::endpoint address(path);
		acceptor.open();
		Error ec;
		acceptor.bind(address, ec);
		if (ec == net::error::address_in_use) {
			// Recover a stale socket after an unclean exit.
			Stream probe(io);
			probe.connect(address, ec);
			if (ec != net::error::connection_refused) throw std::runtime_error("MCP socket already in use");
			unlink(path.c_str());
			acceptor.bind(address);
		}
		else if (ec) throw boost::system::system_error(ec);
		acceptor.listen();
		accept();
#endif
	}

	~StdioListener() {
#ifndef _WIN32
		unlink(path.c_str());
#endif
	}
};

std::shared_ptr<StdioListener> listen_stdio(net::io_context& io, std::string const& token, Dispatch dispatch) {
	return std::make_shared<StdioListener>(io, token, std::move(dispatch));
}

std::string stdio_config(std::string const& executable, std::string const& token, bool headless) {
	return "[mcp_servers.aegisub]\ncommand = " + json::serialize(json::string(executable)) +
	       "\nargs = [\"" + (headless ? "--mcp-headless" : "--mcp-stdio") +
	       "\"]\nenv = { AEGISUB_MCP_TOKEN = " + json::serialize(json::string(token)) + " }\n";
}

int serve_stdio(std::function<std::string(std::string_view)> const& handle) {
#ifdef _WIN32
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
#else
	std::signal(SIGPIPE, SIG_IGN);
#endif
	// Allow a trailing carriage return as well as the terminating NUL.
	std::vector<char> line(max_request_size + 2);
	while (std::cin) {
		std::cin.getline(line.data(), line.size());
		if (std::cin.bad()) return 1;
		if (std::cin.eof() && !std::cin.gcount()) break;
		std::string_view input(line.data(), std::cin.gcount() - (std::cin.good() ? 1 : 0));
		if (input.ends_with('\r')) input.remove_suffix(1);
		bool oversized = std::cin.fail() || input.size() > max_request_size;
		if (std::cin.fail()) {
			std::cin.clear();
			std::cin.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
		}
		if (oversized) {
			std::cout << R"({"jsonrpc":"2.0","id":null,"error":{"code":-32600,"message":"Request exceeds 4 MiB"}})" << std::endl;
			continue;
		}
		if (input.empty()) continue;
		auto reply = handle(input);
		if (!reply.empty() && !(std::cout << reply << std::endl)) return 1;
	}
	return 0;
}

int run_stdio() {
	try {
		auto token = agi::util::GetEnv("AEGISUB_MCP_TOKEN").value_or("");
		if (token.empty() || token.size() > 4096 || token.find_first_of("\r\n") != std::string::npos) {
			std::cerr << "Set AEGISUB_MCP_TOKEN using the token from Aegisub MCP preferences.\n";
			return 1;
		}
		net::io_context io;
		Stream stream(io);
		auto path = endpoint(token);
#ifdef _WIN32
		connect_pipe(stream, path);
#else
		std::signal(SIGPIPE, SIG_IGN);
		check_socket_directory(path, false);
		stream.connect(Local::endpoint(path));
#endif
		auto exchange = [&](std::string_view line) {
			std::array<net::const_buffer, 2> buffers{net::buffer(line), net::buffer("\n", 1)};
			net::write(stream, buffers);
			std::string reply;
			net::read_until(stream, net::dynamic_buffer(reply), '\n');
			reply.pop_back();
			return reply;
		};
		if (exchange(token) != "ok") throw std::runtime_error("Authentication failed");
		return serve_stdio(exchange);
	}
	catch (std::exception const& e) {
		std::cerr << "Could not communicate with Aegisub. Open the editor, enable stdio and check the token. " << e.what() << '\n';
		return 1;
	}
}
}
