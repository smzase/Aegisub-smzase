#pragma once

#define BOOST_JSON_NO_LIB
#define BOOST_JSON_STATIC_LINK
#include <boost/json.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace agi { struct Context; }
namespace agi::fs { class path; }

namespace mcp {
namespace json = boost::json;
using Object = json::object;
using Array = json::array;
using Value = json::value;

enum class Access { Read, Edit, Files, EditFiles };

struct Tool {
	char const *name;
	char const *description;
	Access access;
	Object schema;
	Object (*call)(agi::Context& c, Object const& args);
};

using Tools = std::vector<Tool>;

// The dispatcher validates against these schemas before calling a tool.
Object schema(Object properties = {}, Array required = {});
Object str(char const *description);
Object integer(char const *description, int minimum = 0, int maximum = 2147483647);
Object boolean(char const *description);
Object arrayOf(Object items, int maximum = 1000);

std::string get_string(Object const& args, char const *key, std::string fallback = {});
int get_int(Object const& args, char const *key, int fallback = 0);
bool get_bool(Object const& args, char const *key, bool fallback = false);
agi::fs::path local_path(std::string const& input);
agi::fs::path output_path(std::string const& input, bool overwrite = false);
void write_new_file(agi::fs::path const& path, std::string_view bytes);

void add_line_tools(Tools& tools);
void add_style_tools(Tools& tools);
void add_media_tools(Tools& tools);
void add_project_tools(Tools& tools);

Tools const& tools();
agi::Context *headless_project();
inline bool headless() { return headless_project() != nullptr; }
bool allowed(Access access);
Object invoke(Tool const& tool, Value arguments);
Value handle_request(Value request);
bool supported_version(std::string_view version);
}
