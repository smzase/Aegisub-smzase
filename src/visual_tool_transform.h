// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "typesetting_transform.h"
#include "visual_tool.h"

#include <wx/weakref.h>

class TransformBar;

class VisualToolTransform final : public VisualToolBase {
	using Mode = typesetting::Mode;
	using Transform = typesetting::Transform;
	struct Source;
	struct Step { Transform value; wxString label; };
	friend class TransformBar;
	wxWeakRef<TransformBar> bar;
	std::vector<Source> sources;
	std::vector<Step> history;
	int current = 0;
	Transform state, before;
	Vector2D minimum, extent;
	Vector2D grab_uv;
	Mode mode = Mode::Free;
	int handle = -1;
	bool linked = true, preview = false, finishing = false;
	wxString status;

	void Reset();
	void ClearPreview();
	void Update();
	bool PrepareWarp();
	bool Build();
	void Finish(bool apply);
	void Action(int id);
	void Record(wxString const& label);
	void Restore(int index);
	void ShowHistory(wxWindow *button);
	void ChangeField(int index, float value, bool record = true);
	float Value(int index) const;
	Vector2D Map(Vector2D p) const;
	Vector2D SideHandle(int edge, bool axis) const;
	int Hit(Vector2D p);
	void Drag(Vector2D point, bool shift, bool alt);
	void OnFileChanged() override;
	void OnFrameChanged() override;
	void OnLineChanged() override;
	void OnMouseEvent(wxMouseEvent& event) override;
	bool OnKeyEvent(wxKeyEvent& event) override;
	void PrependContextMenu(wxMenu& menu) override;
	bool AlwaysShow() const override { return true; }
	void Draw() override;
public:
	VisualToolTransform(VideoDisplay *display, agi::Context *context);
	~VisualToolTransform() override;
	void SetToolbar(wxToolBar *tb) override;
	void SetSubTool(int mode) override;
	int GetSubTool() override { return int(mode); }
};
