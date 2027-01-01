#include "mcp_tools.h"

#include "include/aegisub/context.h"
#include "main.h"
#include "options.h"
#include "subs_controller.h"

#include <boost/scope_exit.hpp>
#include <wx/window.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace mcp {
Object schema(Object properties, Array required) {
	Object result{{"type", "object"}, {"properties", std::move(properties)}, {"additionalProperties", false}};
	if (!required.empty()) result["required"] = std::move(required);
	return result;
}

Object str(char const *description) {
	return {{"type", "string"}, {"description", description}};
}

Object integer(char const *description, int minimum, int maximum) {
	return {{"type", "integer"}, {"description", description}, {"minimum", minimum}, {"maximum", maximum}};
}

Object boolean(char const *description) {
	return {{"type", "boolean"}, {"description", description}};
}

Object arrayOf(Object items, int maximum) {
	return {{"type", "array"}, {"items", std::move(items)}, {"minItems", 1}, {"maxItems", maximum}};
}

std::string get_string(Object const& args, char const *key, std::string fallback) {
	if (auto value = args.if_contains(key)) return std::string(value->as_string());
	return fallback;
}

int get_int(Object const& args, char const *key, int fallback) {
	if (auto value = args.if_contains(key)) return value->to_number<int>();
	return fallback;
}

bool get_bool(Object const& args, char const *key, bool fallback) {
	if (auto value = args.if_contains(key)) return value->as_bool();
	return fallback;
}

namespace {
// Validate only the JSON Schema keywords used by the built-in tools.
void validate(Object const& rule, Value const& value, std::string const& path) {
	auto const& type = rule.at("type").as_string();
	if (type == "object" && value.is_object()) {
		auto const& obj = value.as_object();
		auto const& fields = rule.at("properties").as_object();
		if (auto required = rule.if_contains("required")) {
			for (auto const& name : required->as_array()) {
				if (!obj.contains(name.as_string()))
					throw std::invalid_argument(path + "." + std::string(name.as_string()) + " is required");
			}
		}
		for (auto const& [name, member] : obj) {
			auto field = fields.if_contains(name);
			if (!field) throw std::invalid_argument("Unknown argument " + path + "." + std::string(name));
			validate(field->as_object(), member, path + "." + std::string(name));
		}
	}
	else if (type == "array" && value.is_array()) {
		auto const& items = value.as_array();
		if (std::ssize(items) < get_int(rule, "minItems") || std::ssize(items) > get_int(rule, "maxItems"))
			throw std::invalid_argument(path + " has an invalid number of items");
		for (size_t i = 0; i < items.size(); ++i)
			validate(rule.at("items").as_object(), items[i], path + "[" + std::to_string(i) + "]");
	}
	else if (type == "string" && value.is_string()) {
		if (value.as_string().find_first_of(json::string_view("\0\r\n", 3)) != json::string::npos)
			throw std::invalid_argument(path + " must be a single line. Use ASS \\N for line breaks.");
	}
	else if ((type == "integer" && (value.is_int64() || value.is_uint64())) || (type == "number" && value.is_number())) {
		double number = value.to_number<double>();
		auto min = rule.if_contains("minimum"), max = rule.if_contains("maximum");
		if (!std::isfinite(number) || (min && number < min->to_number<double>()) || (max && number > max->to_number<double>()))
			throw std::invalid_argument(path + " is out of range");
	}
	else if (type != "boolean" || !value.is_bool())
		throw std::invalid_argument(path + " must be of type " + std::string(type));

	if (auto options = rule.if_contains("enum")) {
		auto const& choices = options->as_array();
		if (std::find(choices.begin(), choices.end(), value) == choices.end())
			throw std::invalid_argument(path + " must be one of " + json::serialize(choices));
	}
}

std::vector<agi::Context *> project_contexts() {
	if (auto project = headless_project()) return {project};
	return wxGetApp().ProjectContexts();
}

Object list_projects(agi::Context& active, Object const&) {
	Array projects;
	for (auto c : project_contexts()) {
		projects.emplace_back(Object{{"project_id", c->project_id}, {"active", c == &active},
			{"revision", c->subsController->Revision()}, {"modified", c->subsController->IsModified()},
			{"path", c->subsController->FilePath().string()}});
	}
	return {{"projects", std::move(projects)}};
}
}

Tools const& tools() {
	static Tools const registry = [] {
		Tools result;
		add_project_tools(result);
		add_line_tools(result);
		add_style_tools(result);
		add_media_tools(result);
		for (auto& tool : result) {
			auto& properties = tool.schema.at("properties").as_object();
			properties["project_id"] = integer("Project from list_projects (default: active project)", 1);
			if (tool.access != Access::Read)
				properties["expected_revision"] = integer("Reject changes if the subtitle revision has changed since reading");
		}
		result.push_back({"list_projects", "List open projects, their project IDs and subtitle revisions.",
			Access::Read, schema(), list_projects});
		return result;
	}();
	return registry;
}

bool allowed(Access access) {
	switch (access) {
		case Access::Read: return true;
		case Access::Edit: return OPT_GET("MCP/Allow Editing")->GetBool();
		case Access::Files: return OPT_GET("MCP/Allow Files")->GetBool();
		case Access::EditFiles: return allowed(Access::Edit) && allowed(Access::Files);
	}
	return false;
}

Object invoke(Tool const& tool, Value arguments) {
	// A file loader may run a nested wx event loop. Never re-enter the editor.
	static bool busy = false;
	if (busy) throw std::runtime_error("Aegisub is processing another request");
	if (!allowed(tool.access)) throw std::runtime_error("Access disabled in Aegisub MCP preferences");
	validate(tool.schema, arguments, "arguments");
	auto& args = arguments.as_object();
	auto projects = project_contexts();
	if (projects.empty()) throw std::runtime_error("No open project");
	int id = get_int(args, "project_id", projects.front()->project_id);
	auto it = std::find_if(projects.begin(), projects.end(), [id](auto c) { return c->project_id == id; });
	if (it == projects.end()) throw std::invalid_argument("Unknown project_id");
	auto& c = **it;
	if (!c.headless && !c.parent->IsEnabled()) throw std::runtime_error("Finish the open Aegisub dialog first");
	int revision = c.subsController->Revision();
	if (get_int(args, "expected_revision", revision) != revision)
		throw std::invalid_argument("Subtitle revision changed. Read the project again before editing.");
	args.erase("project_id");
	args.erase("expected_revision");
	busy = true;
	BOOST_SCOPE_EXIT_ALL(&) { busy = false; };
	auto guard = c.subsController->SuspendAutoSaveOnChange();
	auto result = tool.call(c, args);
	result["project_id"] = id;
	result["revision"] = c.subsController->Revision();
	return result;
}
}
