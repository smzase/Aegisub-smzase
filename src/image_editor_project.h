// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_doc.h"

#include <cstddef>
#include <string_view>

namespace image_editor {

inline constexpr std::string_view kProjectMagic = "AEGIPROJ";
inline constexpr std::size_t kMaxProjectBytes = 769 * 1024 * 1024;

// The file path and reference frame belong to the host. Opening a project
// starts a fresh undo history. Invalid or oversized input returns an empty result.
std::vector<uint8_t> SerializeProject(Document const& document);
std::optional<Document> DeserializeProject(std::span<uint8_t const> data);

// Actions store the same validated layer effects as a saved project.
std::vector<uint8_t> SerializeLayerEffects(LayerEffects const& effects);
std::optional<LayerEffects> DeserializeLayerEffects(std::span<uint8_t const> data);

} // namespace image_editor
