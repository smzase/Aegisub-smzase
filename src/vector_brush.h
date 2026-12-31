// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "spline.h"

/// Union/subtract a round stroke in the same coordinate space as the spline.
bool PaintVectorStroke(Spline& spline, std::vector<Vector2D> const& points, float radius, bool erase);
