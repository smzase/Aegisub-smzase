// Copyright (c) 2011, Thomas Goyne <plorkyeran@aegisub.org>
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
//
// Aegisub Project http://www.aegisub.org/

#include "command.h"

#include "../dialog_image_embed.h"
#include "../frame_main.h"
#include "../include/aegisub/context.h"
#include "../libresrc/libresrc.h"
#include "../project.h"
#include "../video_controller.h"
#include "../video_display.h"
#include "../visual_tool_clip.h"
#include "../visual_tool_cross.h"
#include "../visual_tool_drag.h"
#include "../visual_tool_perspective.h"
#include "../visual_tool_rotatexy.h"
#include "../visual_tool_rotatez.h"
#include "../visual_tool_scale.h"
#include "../visual_tool_shape.h"
#include "../visual_tool_transform.h"
#include "../visual_tool_vector_clip.h"


namespace {
	using cmd::Command;

	template<class T>
	struct visual_tool_command : public Command {
		CMD_TYPE(COMMAND_VALIDATE | COMMAND_RADIO)

		bool Validate(const agi::Context *c) override {
			return !!c->project->VideoProvider();
		}

		bool IsActive(const agi::Context *c) override {
			return c->videoDisplay && c->videoDisplay->ToolIsType(typeid(T));
		}

		void operator()(agi::Context *c) override {
			c->videoDisplay->SetTool(std::make_unique<T>(c->videoDisplay, c));
		}
	};

	template<VisualToolVectorClipMode M>
	struct visual_tool_vclip_command : public Command {
		CMD_TYPE(COMMAND_VALIDATE | COMMAND_RADIO)

		bool Validate(const agi::Context *c) override {
			return !!c->project->VideoProvider();
		}

		bool IsVectorTool(const agi::Context *c) const {
			return c->videoDisplay && (c->videoDisplay->ToolIsType(typeid(VisualToolVectorClip)) ||
				c->videoDisplay->ToolIsType(typeid(VisualToolDrawing)));
		}

		bool IsActive(const agi::Context *c) override {
			return IsVectorTool(c) && c->videoDisplay->GetSubTool() == M;
		}

		void operator()(agi::Context *c) override {
			if (!IsVectorTool(c)) c->videoDisplay->SetTool(std::make_unique<VisualToolVectorClip>(c->videoDisplay, c));
			c->videoDisplay->SetSubTool(M);
		}
	};

	template<VisualToolPerspectiveSetting M>
	struct visual_tool_persp_setting : public Command {
		CMD_TYPE(COMMAND_VALIDATE | COMMAND_TOGGLE)

		bool Validate(const agi::Context *c) override {
			return c->videoDisplay && c->videoDisplay->ToolIsType(typeid(VisualToolPerspective));
		}

		virtual const bool CheckActive(int subtool) {
			return subtool & M;
		}

		virtual const int UpdateSubTool(int subtool) {
			return subtool ^ M;
		}

		bool IsActive(const agi::Context *c) override {
			return Validate(c) && CheckActive(c->videoDisplay->GetSubTool());
		}

		void operator()(agi::Context *c) override {
			if (!c->videoDisplay->ToolIsType(typeid(VisualToolPerspective)))
				c->videoDisplay->SetTool(std::make_unique<VisualToolPerspective>(c->videoDisplay, c));
			c->videoDisplay->SetSubTool(UpdateSubTool(c->videoDisplay->GetSubTool()));
		}
	};

	struct visual_mode_cross final : public visual_tool_command<VisualToolCross> {
		CMD_NAME("video/tool/cross")
		CMD_ICON(visual_standard)
		STR_MENU("Standard")
		STR_DISP("Standard")
		STR_HELP("Standard mode, double click sets position")
	};

	struct visual_mode_drag final : public visual_tool_command<VisualToolDrag> {
		CMD_NAME("video/tool/drag")
		CMD_ICON(visual_move)
		STR_MENU("Drag")
		STR_DISP("Drag")
		STR_HELP("Drag subtitles")
	};

	struct visual_mode_rotate_z final : public visual_tool_command<VisualToolRotateZ> {
		CMD_NAME("video/tool/rotate/z")
		CMD_ICON(visual_rotatez)
		STR_MENU("Rotate Z")
		STR_DISP("Rotate Z")
		STR_HELP("Rotate subtitles on their Z axis")
	};

	struct visual_mode_rotate_xy final : public visual_tool_command<VisualToolRotateXY> {
		CMD_NAME("video/tool/rotate/xy")
		CMD_ICON(visual_rotatexy)
		STR_MENU("Rotate XY")
		STR_DISP("Rotate XY")
		STR_HELP("Rotate subtitles on their X and Y axes")
	};

	struct visual_mode_perspective final : public visual_tool_command<VisualToolPerspective> {
		CMD_NAME("video/tool/perspective")
		CMD_ICON(visual_perspective)
		STR_MENU("Apply 3D Perspective")
		STR_DISP("Apply 3D Perspective")
		STR_HELP("Rotate and shear subtitles to make them fit a given quad's perspective")
	};

	struct visual_mode_scale final : public visual_tool_command<VisualToolScale> {
		CMD_NAME("video/tool/scale")
		CMD_ICON(visual_scale)
		STR_MENU("Scale")
		STR_DISP("Scale")
		STR_HELP("Scale subtitles on X and Y axes")
	};

	struct visual_mode_clip final : public visual_tool_command<VisualToolClip> {
		CMD_NAME("video/tool/clip")
		CMD_ICON(visual_clip)
		STR_MENU("Clip")
		STR_DISP("Clip")
		STR_HELP("Clip subtitles to a rectangle")
	};

	struct visual_mode_vector_clip final : public visual_tool_command<VisualToolVectorClip> {
		CMD_NAME("video/tool/vector_clip")
		CMD_ICON(visual_vector_clip)
		STR_MENU("Vector Clip")
		STR_DISP("Vector Clip")
		STR_HELP("Clip subtitles to a vectorial area")
	};

	// Match the existing visual tools' blue fills, brown paths and red nodes.
	wxBitmapBundle vector_icon([[maybe_unused]] const char *paths, [[maybe_unused]] int height, [[maybe_unused]] wxBitmapBundle fallback) {
#ifdef wxHAS_SVG
		auto svg = std::string(R"(<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 32 32">)") + paths + "</svg>";
		return wxBitmapBundle::FromSVG(svg.c_str(), wxSize(height, height));
#else
		return fallback;
#endif
	}

	struct visual_mode_drawing final : public visual_tool_command<VisualToolDrawing> {
		CMD_NAME("video/tool/mask_edit")
		STR_MENU("Edit ASS Drawing")
		STR_DISP("Edit ASS Drawing")
		STR_HELP("Edit the active line's ASS drawing")
		wxBitmapBundle Icon(int height, wxLayoutDirection = wxLayout_LeftToRight) const override {
			return vector_icon(R"(<path d="M4 25Q4 3 24 5L18 25Z" fill="#aad5ff" stroke="#803000" stroke-width="2"/>
				<path d="M2 23h5v5H2zM21 3h5v5h-5z" fill="white" stroke="red" stroke-width="2"/>
				<path d="M14 27l2-6L27 10l4 4-11 11z" fill="#ffce62" stroke="#803000" stroke-width="1.5"/>)", height, GETBUNDLE(visual_vector_clip_drag, height));
		}
	};

	struct visual_mode_transform final : public visual_tool_command<VisualToolTransform> {
		CMD_NAME("video/tool/transform")
		// A standalone menu action, not a toolbar radio group. wxWidgets
		// preselects a lone radio item and ignores clicks on it.
		CMD_TYPE(COMMAND_VALIDATE)
		STR_MENU("Free Transform")
		STR_DISP("Free Transform")
		STR_HELP("Transform selected text and drawings in the video")
		wxBitmapBundle Icon(int height, wxLayoutDirection = wxLayout_LeftToRight) const override {
			return vector_icon(R"(<path d="M4 12L18 8L24 24L8 28Z" fill="#aad5ff" stroke="#803000" stroke-width="2"/>
				<path d="M4 12L24 24M18 8L8 28" fill="none" stroke="#356295" stroke-width="1.5"/>
				<path d="M2 10h4v4H2zM16 6h4v4h-4zM22 22h4v4h-4zM6 26h4v4H6z" fill="white" stroke="red" stroke-width="2"/>
				<path d="M13 4Q23 -1 28 10" fill="none" stroke="#166699" stroke-width="3"/>
				<path d="M22 10L31 6L30 15Z" fill="#166699"/>)", height, GETBUNDLE(visual_scale, height));
		}
		void operator()(agi::Context *c) override {
			if (!Validate(c) || !c->videoDisplay) return;
			c->videoController->Stop();
			c->frame->SetDisplayMode(1, -1);
			if (!IsActive(c)) visual_tool_command<VisualToolTransform>::operator()(c);
			else c->videoDisplay->SetSubTool(0);
			c->videoDisplay->SetFocus();
		}
	};

	struct typesetting_image_embed final : public Command {
		CMD_NAME("typesetting/image_embed")
		CMD_TYPE(COMMAND_VALIDATE)
		STR_MENU("Image Embed")
		STR_DISP("Image Embed")
		STR_HELP("Open the Photoshop-style image editor and embed the result into subtitles")
		wxBitmapBundle Icon(int height, wxLayoutDirection = wxLayout_LeftToRight) const override {
			return vector_icon(R"(<rect x="3" y="5" width="26" height="22" rx="3" fill="#001e36" stroke="#31a8ff" stroke-width="2"/>
				<circle cx="11" cy="12" r="2.6" fill="#ffce62"/>
				<path d="M5 24l7-8 5 5 4-4 6 7z" fill="#31a8ff"/>)", height, GETBUNDLE(visual_scale, height));
		}
		bool Validate(const agi::Context *c) override {
			return c && c->ass;
		}
		void operator()(agi::Context *c) override {
			if (!Validate(c)) return;
			typesetting::ShowImageEmbedDialog(c);
		}
	};

	struct visual_mode_shape final : public visual_tool_command<VisualToolShape> {
		CMD_NAME("video/tool/shape")
		STR_MENU("Add Shape")
		STR_DISP("Add Shape")
		STR_HELP("Draw a shape and add it as an ASS drawing")
		wxBitmapBundle Icon(int height, wxLayoutDirection = wxLayout_LeftToRight) const override {
			return vector_icon(R"(<path d="M3 4h17v17H3z" fill="#aad5ff" stroke="#803000" stroke-width="2"/>
				<circle cx="19" cy="19" r="10" fill="#aad5ff" stroke="#803000" stroke-width="2"/>
				<path d="M19 13v12m-6-6h12" stroke="red" stroke-width="3"/>)", height, GETBUNDLE(visual_perspective_plane, height));
		}
	};

	// Perspective settings
	struct visual_mode_perspective_plane final : public visual_tool_persp_setting<PERSP_OUTER> {
		CMD_NAME("video/tool/perspective/plane")
		CMD_ICON(visual_perspective_plane)
		STR_MENU("Show Surrounding Plane")
		STR_DISP("Show Surrounding Plane")
		STR_HELP("Toggles showing a second quad for the ambient 3D plane.")
	};

	// Perspective settings
	struct visual_mode_perspective_lock_inner final : public visual_tool_persp_setting<PERSP_LOCK_OUTER> {
		CMD_NAME("video/tool/perspective/lock_outer")
		CMD_ICON(visual_perspective_lock_outer)
		STR_MENU("Lock Outer Quad")
		STR_DISP("Lock Outer Quad")
		STR_HELP("When the surrounding plane is also visible, switches which quad is locked. If inactive, the inner quad can only be resized without changing the perspective plane. If active, this holds for the outer quad instead.")

		bool Validate(const agi::Context *c) override {
			return c->videoDisplay && c->videoDisplay->ToolIsType(typeid(VisualToolPerspective)) && (c->videoDisplay->GetSubTool() & PERSP_OUTER);
		}
	};

	struct visual_mode_perspective_grid final : public visual_tool_persp_setting<PERSP_GRID> {
		CMD_NAME("video/tool/perspective/grid")
		CMD_ICON(visual_perspective_grid)
		STR_MENU("Show Grid")
		STR_DISP("Show Grid")
		STR_HELP("Toggles showing a 3D grid in the visual perspective tool")
	};

	struct visual_mode_perspective_orgmode_center : public visual_tool_persp_setting<PERSP_ORGMODE_CENTER> {
		CMD_NAME("video/tool/perspective/orgmode/center")
		CMD_ICON(visual_perspective_orgmode_center)
		STR_MENU("\\org Mode: Center")
		STR_DISP("\\org Mode: Center")
		STR_HELP("Puts \\org at the center of the perspective quad")

		const bool CheckActive(int subtool) override {
			return (subtool & PERSP_ORGMODE) == PERSP_ORGMODE_CENTER;
		}

		const int UpdateSubTool(int subtool) override {
			return (subtool & ~PERSP_ORGMODE) | PERSP_ORGMODE_CENTER;
		}
	};

	struct visual_mode_perspective_orgmode_nofax : public visual_tool_persp_setting<PERSP_ORGMODE_NOFAX> {
		CMD_NAME("video/tool/perspective/orgmode/nofax")
		CMD_ICON(visual_perspective_orgmode_nofax)
		STR_MENU("\\org Mode: No \\fax")
		STR_DISP("\\org Mode: No \\fax")
		STR_HELP("Finds a value for \\org where \\fax can be zero, if possible. Use this mode if your event contains line breaks.")

		const bool CheckActive(int subtool) override {
			return (subtool & PERSP_ORGMODE) == PERSP_ORGMODE_NOFAX;
		}

		const int UpdateSubTool(int subtool) override {
			return (subtool & ~PERSP_ORGMODE) | PERSP_ORGMODE_NOFAX;
		}
	};

	struct visual_mode_perspective_orgmode_keep : public visual_tool_persp_setting<PERSP_ORGMODE_KEEP> {
		CMD_NAME("video/tool/perspective/orgmode/keep")
		CMD_ICON(visual_perspective_orgmode_keep)
		STR_MENU("\\org Mode: Keep")
		STR_DISP("\\org Mode: Keep")
		STR_HELP("Fixes the position of \\org")

		const bool CheckActive(int subtool) override {
			return (subtool & PERSP_ORGMODE) == PERSP_ORGMODE_KEEP;
		}

		const int UpdateSubTool(int subtool) override {
			return (subtool & ~PERSP_ORGMODE) | PERSP_ORGMODE_KEEP;
		}
	};

	struct visual_mode_perspective_orgmode_cycle : public visual_tool_persp_setting<PERSP_ORGMODE> {
		CMD_NAME("video/tool/perspective/orgmode/cycle")
		STR_MENU("Cycle \\org mode")
		STR_DISP("Cycle \\org mode")
		STR_HELP("Cycles through the three \\org modes")

		const bool CheckActive(int subtool) override {
			return false;
		}

		const int UpdateSubTool(int subtool) override {
			int newtool = 0;
			switch (subtool & PERSP_ORGMODE) {
				case PERSP_ORGMODE_CENTER:
					newtool = PERSP_ORGMODE_NOFAX;
					break;
				case PERSP_ORGMODE_NOFAX:
					newtool = PERSP_ORGMODE_KEEP;
					break;
				case PERSP_ORGMODE_KEEP:
					newtool = PERSP_ORGMODE_CENTER;
					break;
				default:
					break;
			}
			return (subtool & ~PERSP_ORGMODE) | newtool;
		}
	};

	// Vector clip tools
	struct visual_mode_vclip_brush final : public visual_tool_vclip_command<VCLIP_BRUSH> {
		CMD_NAME("video/tool/vclip/brush")
		STR_MENU("Brush")
		STR_DISP("Brush")
		STR_HELP("Brush")
		wxBitmapBundle Icon(int height, wxLayoutDirection = wxLayout_LeftToRight) const override {
			return vector_icon(R"(<path d="M2 28Q5 27 6 21Q8 15 14 18L17 22Q16 30 2 28Z" fill="#aad5ff" stroke="#803000" stroke-width="2"/>
				<path d="M11 16L26 2Q31 1 30 6L17 22Z" fill="#ffc675" stroke="#803000" stroke-width="2"/>
				<path d="M6 3v10M1 8h10" stroke="red" stroke-width="2.5"/>)", height, GETBUNDLE(styling_toolbutton, height));
		}
	};
	struct visual_mode_vclip_append final : public visual_tool_vclip_command<VCLIP_APPEND> {
		CMD_NAME("video/tool/vclip/append")
		STR_MENU("Append a control point")
		STR_DISP("Append a control point")
		STR_HELP("Append a control point to start a new contour")
		wxBitmapBundle Icon(int height, wxLayoutDirection = wxLayout_LeftToRight) const override {
			return vector_icon(R"(<path d="M3 25L11 9L19 25Z" fill="#aad5ff" stroke="#803000" stroke-width="2"/>
				<path d="M22 5h6v6h-6z" fill="white" stroke="red" stroke-width="2"/>
				<path d="M25 16v12m-6-6h12" stroke="red" stroke-width="2.5"/>)", height, GETBUNDLE(visual_vector_clip_line, height));
		}
	};

	struct visual_mode_vclip_drag final : public visual_tool_vclip_command<VCLIP_DRAG> {
		CMD_NAME("video/tool/vclip/drag")
		CMD_ICON(visual_vector_clip_drag)
		STR_MENU("Drag")
		STR_DISP("Drag")
		STR_HELP("Drag control points")
	};

	struct visual_mode_vclip_line final : public visual_tool_vclip_command<VCLIP_LINE> {
		CMD_NAME("video/tool/vclip/line")
		CMD_ICON(visual_vector_clip_line)
		STR_MENU("Line")
		STR_DISP("Line")
		STR_HELP("Append a line")
	};
	struct visual_mode_vclip_bicubic final : public visual_tool_vclip_command<VCLIP_BICUBIC> {
		CMD_NAME("video/tool/vclip/bicubic")
		CMD_ICON(visual_vector_clip_bicubic)
		STR_MENU("Bicubic")
		STR_DISP("Bicubic")
		STR_HELP("Append a bezier bicubic curve")
	};
	struct visual_mode_vclip_convert final : public visual_tool_vclip_command<VCLIP_CONVERT> {
		CMD_NAME("video/tool/vclip/convert")
		CMD_ICON(visual_vector_clip_convert)
		STR_MENU("Convert")
		STR_DISP("Convert")
		STR_HELP("Convert a segment between line and bicubic")
	};
	struct visual_mode_vclip_insert final : public visual_tool_vclip_command<VCLIP_INSERT> {
		CMD_NAME("video/tool/vclip/insert")
		CMD_ICON(visual_vector_clip_insert)
		STR_MENU("Insert")
		STR_DISP("Insert")
		STR_HELP("Insert a control point")
	};
	struct visual_mode_vclip_remove final : public visual_tool_vclip_command<VCLIP_REMOVE> {
		CMD_NAME("video/tool/vclip/remove")
		CMD_ICON(visual_vector_clip_remove)
		STR_MENU("Remove")
		STR_DISP("Remove")
		STR_HELP("Remove a control point")
	};
	struct visual_mode_vclip_freehand final : public visual_tool_vclip_command<VCLIP_FREEHAND> {
		CMD_NAME("video/tool/vclip/freehand")
		CMD_ICON(visual_vector_clip_freehand)
		STR_MENU("Freehand")
		STR_DISP("Freehand")
		STR_HELP("Draw a freehand shape")
	};
	struct visual_mode_vclip_freehand_smooth final : public visual_tool_vclip_command<VCLIP_FREEHAND_SMOOTH> {
		CMD_NAME("video/tool/vclip/freehand_smooth")
		CMD_ICON(visual_vector_clip_freehand_smooth)
		STR_MENU("Freehand smooth")
		STR_DISP("Freehand smooth")
		STR_HELP("Draw a smoothed freehand shape")
	};
}

namespace cmd {
	void init_visual_tools() {
		reg(std::make_unique<visual_mode_cross>());
		reg(std::make_unique<visual_mode_drag>());
		reg(std::make_unique<visual_mode_rotate_z>());
		reg(std::make_unique<visual_mode_rotate_xy>());
		reg(std::make_unique<visual_mode_perspective>());
		reg(std::make_unique<visual_mode_scale>());
		reg(std::make_unique<visual_mode_clip>());
		reg(std::make_unique<visual_mode_vector_clip>());
		reg(std::make_unique<visual_mode_drawing>());
		reg(std::make_unique<visual_mode_shape>());
		reg(std::make_unique<visual_mode_transform>());
		reg(std::make_unique<typesetting_image_embed>());

		reg(std::make_unique<visual_mode_vclip_drag>());
		reg(std::make_unique<visual_mode_vclip_line>());
		reg(std::make_unique<visual_mode_vclip_bicubic>());
		reg(std::make_unique<visual_mode_vclip_brush>());
		reg(std::make_unique<visual_mode_vclip_append>());
		reg(std::make_unique<visual_mode_vclip_convert>());
		reg(std::make_unique<visual_mode_vclip_insert>());
		reg(std::make_unique<visual_mode_vclip_remove>());
		reg(std::make_unique<visual_mode_vclip_freehand>());
		reg(std::make_unique<visual_mode_vclip_freehand_smooth>());

		reg(std::make_unique<visual_mode_perspective_plane>());
		reg(std::make_unique<visual_mode_perspective_lock_inner>());
		reg(std::make_unique<visual_mode_perspective_grid>());
		reg(std::make_unique<visual_mode_perspective_orgmode_center>());
		reg(std::make_unique<visual_mode_perspective_orgmode_nofax>());
		reg(std::make_unique<visual_mode_perspective_orgmode_keep>());
		reg(std::make_unique<visual_mode_perspective_orgmode_cycle>());
	}
}
