#include "mcp_server.h"

#include <libaegisub/exception.h>

#include "mcp_stdio.h"

#include "audio_controller.h"
#include "command/command.h"
#include "include/aegisub/context.h"
#include "libresrc/libresrc.h"
#include "options.h"
#include "project.h"
#include "subs_controller.h"
#include "video_controller.h"

#include <libaegisub/dispatch.h>
#include <libaegisub/io.h>
#include <libaegisub/log.h>
#include <libaegisub/path.h>
#include <libaegisub/util.h>

#include <boost/scope_exit.hpp>
#include <wx/app.h>
#include <wx/init.h>
#include <wx/log.h>

#include <iostream>
#include <stdexcept>

#undef GetMessage

namespace mcp {
namespace {
agi::Context *project = nullptr;

// Do not merge the desktop profile (autosave, script paths, etc.) into a
// worker. Recheck MCP permissions before each request, even on a long-lived
// session. Only import the preferred native decoders at startup.
void authorize(agi::fs::path const& profile, std::string const& token, bool startup = false) {
	auto input = agi::io::Open(profile);
	auto config = json::parse(*input);
	auto policy = config.as_object().if_contains("MCP");
	auto matches = [policy](char const *key, Value const& expected) {
		auto value = policy && policy->is_object() ? policy->as_object().if_contains(key) : nullptr;
		return value && *value == expected;
	};
	// Accept legacy standalone profiles until the editor next saves them.
	bool standalone = matches("Transport", "headless") || (matches("Transport", "stdio") && matches("Headless", true));
	if (token.empty() || token.size() > 4096 || !matches("Enabled", true) || !standalone || !matches("Token", Value(token)))
		throw std::runtime_error("Enable MCP and check Headless mode under stdio in Aegisub preferences, then check AEGISUB_MCP_TOKEN.");
	for (auto name : {"Allow Editing", "Allow Files"}) {
		auto option = OPT_SET(std::string("MCP/") + name);
		bool enabled = matches(name, true);
		if (option->GetBool() != enabled) option->SetBool(enabled);
	}
	if (startup) {
		for (auto kind : {"Video", "Audio"}) {
			auto section = config.as_object().if_contains(kind);
			if (!section || !section->is_object()) continue;
			auto decoder = section->as_object().if_contains("Provider");
			if (decoder && (*decoder == "BestSource" || *decoder == "FFmpegSource"))
				OPT_SET(std::string(kind) + "/Provider")->SetString(std::string(decoder->as_string()));
		}
	}
}

int serve() {
	// Use wx's console traits for images and text. Do not create an
	// AegisubApp, a hidden FrameMain, a GUI event loop or a display connection.
	wxAppConsole::SetInitializerFunction(nullptr);
	wxInitializer wx;
	if (!wx) throw std::runtime_error("Could not initialize wxBase");
	delete wxLog::SetActiveTarget(new wxLogStderr);
	agi::util::InitLocale();
	agi::dispatch::Init([](agi::dispatch::Thunk task) {
		// Standalone providers have no GUI callbacks. Do not let an exception
		// forwarded by a worker escape the dispatch thread.
		try { task(); }
		catch (...) { std::cerr << "Aegisub background operation failed.\n"; }
	});
	agi::log::LogSink log;
	agi::log::log = &log;
	agi::Path paths;
	config::path = &paths;
	auto profile = config::InitPaths();
	agi::Options options({}, GET_DEFAULT_CONFIG(default_config), agi::Options::FLUSH_SKIP);
	config::opt = &options;
	// A private blank project should not import styles from the user's catalog.
	for (auto format : {"ASS", "SRT", "TTXT", "TXT"})
		OPT_SET(std::string("Subtitle Format/") + format + "/Default Style Catalog")->SetString("");
	// Audio timing commands need the active range, but no waveform overlays.
	OPT_SET("Audio/Display/Draw/Video Position")->SetBool(false);
	OPT_SET("Audio/Display/Draw/Keyframes in Dialogue Mode")->SetBool(false);
	OPT_SET("Audio/Inactive Lines Display Mode")->SetInt(0);
	auto token = agi::util::GetEnv("AEGISUB_MCP_TOKEN").value_or("");
	authorize(profile, token, true);
	cmd::init_builtin_commands();
	BOOST_SCOPE_EXIT_ALL(&) { cmd::clear(); };
	agi::Context context(true);
	context.project_id = 1;
	context.project->CloseSubtitles(false);
	project = &context;
	BOOST_SCOPE_EXIT_ALL(&) { project = nullptr; };
	int status = serve_stdio([&](std::string_view line) -> std::string {
		authorize(profile, token);
		context.videoController->UpdatePlayback();
		if (!OPT_GET("MCP/Allow Editing")->GetBool()) {
			context.videoController->Stop();
			context.audioController->Stop();
		}
		boost::system::error_code ec;
		auto request = json::parse(line, ec);
		if (ec) return R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})";
		auto result = handle_request(std::move(request));
		return result.is_null() ? std::string{} : json::serialize(result);
	});
	if (context.subsController->IsModified())
		std::cerr << "Discarding unsaved subtitles at the end of the headless session.\n";
	return status;
}
}

agi::Context *headless_project() { return project; }

int run_headless() {
	try { return serve(); }
	catch (agi::Exception const& e) { std::cerr << "Aegisub headless: " << e.GetMessage() << '\n'; }
	catch (std::exception const& e) { std::cerr << "Aegisub headless: " << e.what() << '\n'; }
	catch (...) { std::cerr << "Aegisub headless: unexpected error.\n"; }
	return 1;
}
}
