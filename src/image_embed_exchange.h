// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

#pragma once

#include "imagemask_codec.h"

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <zlib.h>

// One request and one response per invocation, exchanged by sibling binaries
// from the same build. Only the editor knows about layers, PSD or Photoshop.
namespace image_embed {

struct Request {
	int parent_pid = 0;
	int width = 1920, height = 1080, display = 0;
	std::string language, locale_dir, user_dir, name, project;
	int frame_width = 0, frame_height = 0;
	std::vector<unsigned char> frame;
	std::vector<std::string> drawings;
	imagemask::StyleHint style;
};

struct Result {
	bool replace = false;
	std::string name, project;
	std::vector<std::string> drawings;
};

// The suffix binds an immutable local project revision to exactly the ASS
// drawings it produced. Ignore the link after edits to the drawing commands.
inline std::string DrawingId(std::vector<std::string> const& lines) {
	uLong value = 0;
	for (auto const& line : lines) {
		value = crc32(value, reinterpret_cast<Bytef const *>(line.data()), static_cast<uInt>(line.size()));
		value = crc32(value, reinterpret_cast<Bytef const *>("\n"), 1);
	}
	return std::to_string(value);
}

inline bool Matches(std::string const& key, std::vector<std::string> const& lines) {
	return key.size() > 33 && key.size() <= 43 && key.find_first_not_of("0123456789abcdef") == 32 &&
		key.substr(32) == "-" + DrawingId(lines);
}

class Writer {
	std::ofstream file;
public:
	explicit Writer(std::filesystem::path const& path) {
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.open(path, std::ios::binary | std::ios::trunc);
	}
	template<typename T> void Number(T value) { file.write(reinterpret_cast<char const *>(&value), sizeof(value)); }
	void Text(std::string const& text) {
		Number<uint32_t>(static_cast<uint32_t>(text.size()));
		file.write(text.data(), text.size());
	}
	void Lines(std::vector<std::string> const& lines) {
		Number<uint32_t>(static_cast<uint32_t>(lines.size()));
		for (auto const& line : lines) Text(line);
	}
	void Write(Request const& req) {
		Text("Aegisub image request 2");
		Number(req.parent_pid);
		Number(req.width);
		Number(req.height);
		Number(req.display);
		Text(req.language);
		Text(req.locale_dir);
		Text(req.user_dir);
		Text(req.name);
		Text(req.project);
		Number(req.style.alignment);
		Number(req.style.outline_w);
		Number(req.style.shadow_w);
		Number(req.style.scalex);
		Number(req.style.scaley);
		Number(req.style.angle);
		Number(req.style.spacing);
		Number(req.style.borderstyle);
		Number(req.frame_width);
		Number(req.frame_height);
		if (!req.frame.empty()) file.write(reinterpret_cast<char const *>(req.frame.data()), req.frame.size());
		Lines(req.drawings);
		file.close();
	}
	void Write(Result const& result) {
		Text("Aegisub image result 1");
		Number<int>(result.replace);
		Text(result.name);
		Text(result.project);
		Lines(result.drawings);
		file.close();
	}
};

class Reader {
	std::ifstream file;
	std::streamoff remaining;
	static void Require(bool valid) {
		if (!valid) throw std::runtime_error("Invalid image editor exchange file");
	}
	template<typename T> T Number() {
		T value;
		file.read(reinterpret_cast<char *>(&value), sizeof(value));
		remaining -= sizeof(value);
		return value;
	}
	std::string Text() {
		auto size = Number<uint32_t>();
		Require(size <= 64 * 1024 * 1024 && size <= remaining);
		std::string text(size, '\0');
		file.read(text.data(), size);
		remaining -= size;
		return text;
	}
	void Lines(std::vector<std::string>& lines) {
		auto count = Number<uint32_t>();
		Require(count <= 2'000'000 && count * 4 <= remaining);
		lines.reserve(count);
		for (uint32_t i = 0; i < count; ++i) lines.push_back(Text());
		Require(remaining == 0);
	}
public:
	explicit Reader(std::filesystem::path const& path) {
		file.exceptions(std::ios::failbit | std::ios::badbit);
		file.open(path, std::ios::binary | std::ios::ate);
		remaining = file.tellg();
		file.seekg(0);
	}
	Request ReadRequest() {
		Require(Text() == "Aegisub image request 2");
		Request req;
		req.parent_pid = Number<int>();
		Require(req.parent_pid > 0);
		req.width = Number<int>();
		req.height = Number<int>();
		req.display = Number<int>();
		Require(req.width > 0 && req.height > 0);
		req.language = Text();
		req.locale_dir = Text();
		req.user_dir = Text();
		req.name = Text();
		req.project = Text();
		req.style.alignment = Number<int>();
		req.style.outline_w = Number<double>();
		req.style.shadow_w = Number<double>();
		req.style.scalex = Number<double>();
		req.style.scaley = Number<double>();
		req.style.angle = Number<double>();
		req.style.spacing = Number<double>();
		req.style.borderstyle = Number<int>();
		req.frame_width = Number<int>();
		req.frame_height = Number<int>();
		Require(req.frame_width >= 0 && req.frame_width <= 16384 && req.frame_height >= 0 && req.frame_height <= 16384);
		auto size = int64_t(req.frame_width) * req.frame_height * 3;
		Require(size <= remaining);
		req.frame.resize(static_cast<size_t>(size));
		if (size) file.read(reinterpret_cast<char *>(req.frame.data()), size);
		remaining -= size;
		Lines(req.drawings);
		return req;
	}
	Result ReadResult() {
		Require(Text() == "Aegisub image result 1");
		Result result;
		result.replace = Number<int>() != 0;
		result.name = Text();
		result.project = Text();
		Lines(result.drawings);
		Require(!result.drawings.empty() && (result.project.empty() || Matches(result.project, result.drawings)));
		return result;
	}
};

} // namespace image_embed
