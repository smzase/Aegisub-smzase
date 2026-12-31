// Copyright (c) 2026, Muteki Aegisub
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

// Adapted from croni1012/Aegisub (6663f3d).
/// @file text_to_shape.h
/// @brief Turning the text of a line into an ASS drawing
///
/// Only a drawing can be reshaped, so anything that bends or distorts text has to
/// come through here first. The conversion is one way: the font ends up baked into
/// the outline and the text stops being text.

#pragma once

#include "vector2d.h"

#include <utility>
#include <string>
#include <vector>

namespace agi { struct Context; }
class AssDialogue;

namespace text_to_shape {

/// Whether this build can convert text at all. There is one backend so far, the
/// Windows one, so elsewhere the answer is no rather than a wrong shape.
bool Available();

/// Why this line cannot be converted, or an empty string if it can.
///
/// The conversion is deliberately narrow to begin with, and says which case it is
/// rather than producing a shape that only looks nearly right.
std::string WhyNot(const agi::Context *c, AssDialogue *line);

/// What a line would say once its text became a drawing.
struct Converted {
	AssDialogue *line = nullptr;
	std::string text;
};

std::vector<Converted> ConvertLines(const agi::Context *c,
	std::vector<AssDialogue *> const& lines, std::vector<std::string>& refusals);

bool MeasureText(const agi::Context *c, AssDialogue *line, Vector2D& size);

struct Placement {
	Vector2D at;           ///< where the line is on the frame on screen
	Vector2D first;        ///< the first end of the run, or where it stands if it does not move
	Vector2D second;
	int from = 0;          ///< the two times, in milliseconds from the start of the line
	int to = 0;
	bool timed = false;    ///< whether the line named the times itself
	bool moving = false;   ///< whether the line said \move at all
	bool told = false;     ///< whether it said where it is at all; without it the alignment does
};

/// Read that off a line. `told` is false for a line that says neither \pos nor \move, and then it
/// is for the caller to fill in where the alignment and the margins put it.
Placement WherePlaced(const agi::Context *c, AssDialogue *line);

/// The tag that puts a line's run back, given where its two ends have got to: \move for a line that
/// moves, and \pos for one that does not. The name and the value apart, for a caller that writes
/// its tags one at a time.
std::pair<std::string, std::string> PlacementOverride(Placement const& placed,
                                                      Vector2D first, Vector2D second);

} // namespace text_to_shape
