#include "mcp_server.h"

#include <libaegisub/exception.h>

#include "mcp_stdio.h"

#include "options.h"

#include <libaegisub/dispatch.h>
#include <libaegisub/log.h>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/uuid/random_generator.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <wx/intl.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <thread>

#undef GetMessage

namespace mcp {
namespace {
namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
using tcp = net::ip::tcp;
using Error = boost::system::error_code;
using namespace std::chrono_literals;

class Server;
// Only the wx thread accesses these. Invalidate already queued GUI work when
// the user changes ports, rotates the token, or shuts down the listener.
std::unique_ptr<Server> server;
uint64_t generation = 0;
wxString failure;
bool headless_enabled = false;

struct Connection {
	beast::tcp_stream stream;
	beast::flat_buffer buffer;
	http::request_parser<http::string_body> parser;
	http::response<http::string_body> response;
	bool waiting_for_editor = false;

	explicit Connection(tcp::socket socket) : stream(std::move(socket)) {
		parser.body_limit(max_request_size);
		parser.header_limit(16384);
	}
};

class Server {
	net::io_context io;
	tcp::acceptor acceptor{io};
	std::shared_ptr<StdioListener> stdio_listener;
	std::map<uint64_t, Connection> clients;
	uint64_t next_id = 0;
	uint64_t instance = generation + 1;
	std::string const host;
	std::string authorization;
	std::thread worker;

	void accept() {
		acceptor.async_accept([this](Error ec, tcp::socket socket) {
			if (!ec && clients.size() < 16) {
				auto id = ++next_id;
				auto& client = clients.try_emplace(id, std::move(socket)).first->second;
				client.stream.expires_after(10s);
				http::async_read(client.stream, client.buffer, client.parser, [this, id](Error ec, size_t) {
					if (ec == http::error::body_limit) reply(id, http::status::payload_too_large);
					else if (ec) clients.erase(id);
					else process(id);
				});
			}
			if (ec != net::error::operation_aborted) accept();
		});
	}

	void reply(uint64_t id, http::status status, std::string body = {}) {
		auto& client = clients.at(id);
		client.waiting_for_editor = false;
		auto& response = client.response;
		response.result(status);
		response.keep_alive(false);
		response.set(http::field::cache_control, "no-store");
		if (status == http::status::method_not_allowed) response.set(http::field::allow, "POST");
		if (status == http::status::unauthorized) response.set(http::field::www_authenticate, "Bearer");
		if (!body.empty()) response.set(http::field::content_type, "application/json");
		response.body() = std::move(body);
		response.prepare_payload();
		client.stream.expires_after(15s);
		http::async_write(client.stream, response, [this, id](Error, size_t) { clients.erase(id); });
	}

	void process(uint64_t id) {
		auto const& request = clients.at(id).parser.get();
		if (request.target() != "/mcp") return reply(id, http::status::not_found);
		// This endpoint is for local native clients. Reject cross-origin browser requests.
		if (request.count(http::field::host) != 1 || request[http::field::host] != host || request.count(http::field::origin))
			return reply(id, http::status::forbidden);
		if (request[http::field::authorization] != authorization) return reply(id, http::status::unauthorized);
		if (request.method() != http::verb::post) return reply(id, http::status::method_not_allowed);
		auto type = request[http::field::content_type];
		if (!beast::iequals(type.substr(0, type.find(';')), "application/json"))
			return reply(id, http::status::unsupported_media_type);
		auto version = request["MCP-Protocol-Version"];
		if (!version.empty() && !supported_version({version.data(), version.size()}))
			return reply(id, http::status::bad_request);

		Error ec;
		auto message = json::parse(request.body(), ec);
		if (ec) return reply(id, http::status::bad_request,
			R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})");

		clients.at(id).waiting_for_editor = true;
		dispatch(std::move(message), [this, id](std::string body) {
			if (body.empty()) reply(id, http::status::accepted);
			else reply(id, http::status::ok, std::move(body));
		});
	}

	void dispatch(Value request, Reply respond) {
		// Never wait for the editor on the socket thread. It may be closing or
		// restarting us, and a provider may enter a nested event loop.
		auto message = std::make_shared<Value>(std::move(request));
		agi::dispatch::Main().Async([instance = instance, message, respond = std::move(respond)]() mutable {
			if (!server || instance != generation) return;
			auto result = handle_request(std::move(*message));
			if (!server || instance != generation) return;
			net::post(server->io, [owner = server.get(), instance, result = std::move(result), respond = std::move(respond)] {
				if (instance != owner->instance) return;
				respond(result.is_null() ? std::string{} : json::serialize(result));
			});
		});
	}

public:
	// The wx thread owns the listener. Connection state stays on the IO thread.
	unsigned short const port; // Zero selects local IPC for the stdio child.
	Server(unsigned short port, std::string const& token)
	: host("127.0.0.1:" + std::to_string(port)), authorization("Bearer " + token), port(port) {
		if (!port) {
			stdio_listener = listen_stdio(io, token, [this](Value request, Reply respond) {
				dispatch(std::move(request), std::move(respond));
			});
		}
		else {
			acceptor.open(tcp::v4());
#ifndef _WIN32
			acceptor.set_option(net::socket_base::reuse_address(true));
#endif
			acceptor.bind({net::ip::address_v4::loopback(), port});
			acceptor.listen();
			accept();
		}
		worker = std::thread([this] { io.run(); });
	}

	bool uses_stdio(std::string const& token) const {
		return stdio_listener && authorization == "Bearer " + token;
	}

	void reconfigure(std::string const& token) {
		net::post(io, [this, token, next = generation + 1] {
			authorization = "Bearer " + token;
			instance = next;
			// Queued calls from the previous configuration are now invalid. Finish
			// their connections too, even though their GUI callbacks will be skipped.
			for (auto& [id, client] : clients)
				if (client.waiting_for_editor) reply(id, http::status::service_unavailable);
		});
	}

	~Server() {
		io.stop();
		worker.join();
	}
};
}

std::string generate_token() {
	return boost::uuids::to_string(boost::uuids::random_generator()());
}

void stop() {
	++generation;
	server.reset();
	headless_enabled = false;
	failure.clear();
}

wxString configure(bool enabled, std::string const& transport, bool headless, int64_t port, std::string const& token) {
	if (!enabled) {
		stop();
		return {};
	}
	if (transport == "stdio") port = 0;
	else if (transport != "http") return _("Choose a supported MCP transport.");
	else if (port < 1024 || port > 65535) return _("Choose a port between 1024 and 65535.");
	if (token.empty() || (!port && token.size() > 4096) ||
	    token.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~+/=") != std::string::npos)
		return _("Generate a new MCP token.");
	if (transport == "stdio" && headless) {
		// The client owns the process. The editor must not bind any endpoint.
		stop();
		headless_enabled = true;
		return {};
	}
	// Bind the new endpoint before releasing the previous listener or saving settings.
	try {
		if (!port && server && server->uses_stdio(token)) return {};
		if (port && server && server->port == port) server->reconfigure(token);
		else server = std::make_unique<Server>(static_cast<unsigned short>(port), token);
		++generation;
		headless_enabled = false;
		failure.clear();
		return {};
	}
	catch (std::exception const& e) {
		LOG_E("mcp") << e.what();
		if (!port) return _("Could not start stdio. Check whether another Aegisub instance uses the same token.");
		return _("Could not start the MCP server. Check the port and try again.");
	}
}

void start() {
	if (!OPT_GET("MCP/Enabled")->GetBool()) return;
	auto token = OPT_SET("MCP/Token");
	try {
		if (token->GetString().empty()) {
			token->SetString(generate_token());
			config::opt->Flush();
		}
		failure = configure(true, OPT_GET("MCP/Transport")->GetString(), OPT_GET("MCP/Headless")->GetBool(),
		                    OPT_GET("MCP/Port")->GetInt(), token->GetString());
	}
	catch (agi::Exception const& e) {
		LOG_E("mcp") << e.GetMessage();
		failure = _("Generate a new MCP token.");
	}
	catch (std::exception const& e) {
		LOG_E("mcp") << e.what();
		failure = _("Generate a new MCP token.");
	}
}

wxString status() {
	if (!failure.empty()) return failure;
	if (headless_enabled) return _("Headless mode enabled. The client starts the server.");
	if (server && !server->port) return _("Ready for stdio clients");
	if (server) return wxString::Format(_("Listening on port %d"), int(server->port));
	return _("Server stopped");
}
}
