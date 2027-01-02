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

#include "image_editor_more_filters.h"

#include "image_editor_controls.h"

#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/image.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/utils.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <utility>

namespace image_editor::ui::filters {
namespace {

enum Brush { Warp, Reconstruct, Smooth, Twirl, Pucker, Bloat, PushLeft, FreezeMask, ThawMask, Hand, Zoom };

struct Tool {
	int key;
	char const *name;
	char const *path;
};

constexpr Tool brushes[] = {
	{'W', wxTRANSLATE("Forward Warp Tool (W)"), R"(<path d="M3 4c4 0 6 2 6 6s2 6 6 6h5m-4-4 4 4-4 4M3 10c3 0 2 10 9 10"/>)"},
	{'R', wxTRANSLATE("Reconstruct Tool (R)"), R"(<path d="M4 11a8 8 0 1 1 2 6M4 5v6h6M12 7v5l3 2"/>)"},
	{'E', wxTRANSLATE("Smooth Tool (E)"), R"(<path d="M3 8l4-5 5 5 5-5 4 5M3 14q4-6 9 0t9 0M3 20h18"/>)"},
	{'C', wxTRANSLATE("Twirl Clockwise Tool (C)"), R"(<path d="M21 12a9 9 0 1 0-9 9 7 7 0 1 0-7-7 5 5 0 1 0 5-5q-4 1-1 5M17 10l4 3 1-5"/>)"},
	{'S', wxTRANSLATE("Pucker Tool (S)"), R"(<path d="M3 3l6 6V5m0 4H5m16-6-6 6V5m0 4h4M3 21l6-6v4m0-4H5m16 6-6-6v4m0-4h4"/>)"},
	{'B', wxTRANSLATE("Bloat Tool (B)"), R"(<path d="M9 9L3 3v4m0-4h4m8 6 6-6v4m0-4h-4M9 15l-6 6v-4m0 4h4m8-6 6 6v-4m0 4h-4"/>)"},
	{'O', wxTRANSLATE("Push Left Tool (O)"), R"(<path d="M4 3v18m16-9H8m6-6-6 6 6 6"/>)"},
	{'F', wxTRANSLATE("Freeze Mask Tool (F)"), R"(<path d="M4 11h16v10H4zM8 11V7a4 4 0 1 1 8 0v4m-4 4v2"/>)"},
	{'D', wxTRANSLATE("Thaw Mask Tool (D)"), R"(<path d="M4 11h16v10H4zM8 11V7a4 4 0 1 1 8 0m-4 8v2"/>)"},
	{'H', wxTRANSLATE("Hand Tool (H)"), nullptr},
	{'Z', wxTRANSLATE("Zoom Tool (Z)"), nullptr}
};

struct Node {
	float x = 0, y = 0, frozen = 0;
	bool operator==(Node const&) const = default;
};

Node Lerp(Node a, Node b, float fraction) {
	return {std::lerp(a.x, b.x, fraction), std::lerp(a.y, b.y, fraction), std::lerp(a.frozen, b.frozen, fraction)};
}

struct Change {
	size_t index;
	Node previous;
};

// The mesh stores inverse displacement, not resampled pixels. A stroke
// composes the old mapping with the new brush transform. Reconstruct moves
// it back to the identity. Only the final mapping samples the original RGBA.
class Mesh {
	int columns, rows;
	std::vector<Node> nodes;
	std::vector<uint8_t> touched;
	std::vector<Change> stroke;
	std::deque<std::vector<Change>> undo, redo;
	size_t saved = 0;

	Node Get(int x, int y) const {
		x = std::clamp(x, 0, columns - 1);
		y = std::clamp(y, 0, rows - 1);
		return nodes[static_cast<size_t>(y) * columns + x];
	}

	void Set(size_t index, Node next) {
		if (nodes[index] == next) return;
		if (!touched[index]) {
			stroke.push_back({index, nodes[index]});
			touched[index] = 1;
		}
		nodes[index] = next;
	}

	Node MoveNode(int x, int y, Node node, Brush brush, float dx, float dy, float falloff,
		float shift_x, float shift_y, bool reverse) const {
		if (brush == FreezeMask || brush == ThawMask) {
			bool freeze = (brush == FreezeMask) != reverse;
			node.frozen = std::clamp(node.frozen + (freeze ? falloff : -falloff), 0.f, 1.f);
			return node;
		}
		float strength = falloff * (1.f - node.frozen);
		if (strength == 0.f) return node;
		if (brush == Reconstruct) return Lerp(node, {0, 0, node.frozen}, strength);
		if (brush == Smooth) {
			auto a = Lerp(Get(x - 1, y), Get(x + 1, y), .5f);
			auto b = Lerp(Get(x, y - 1), Get(x, y + 1), .5f);
			auto center = Lerp(a, b, .5f);
			center.frozen = node.frozen;
			return Lerp(node, center, strength);
		}
		if (reverse) strength = -strength;
		float u = -shift_x * strength, v = -shift_y * strength;
		if (brush == PushLeft) {
			u = -shift_y * strength;
			v = shift_x * strength;
		}
		if (brush == Twirl) {
			float theta = -.22f * strength;
			u = dx * (std::cos(theta) - 1) - dy * std::sin(theta);
			v = dy * (std::cos(theta) - 1) + dx * std::sin(theta);
		}
		if (brush == Pucker || brush == Bloat) {
			float scale = (brush == Pucker ? .18f : -.18f) * strength;
			u = dx * scale;
			v = dy * scale;
		}
		auto source = Sample(x * step + u, y * step + v);
		return {source.x + u, source.y + v, node.frozen};
	}

public:
	float step;

	Mesh(int w, int h) {
		step = std::max(1.f, std::max(w, h) / 1400.f);
		columns = 1 + static_cast<int>(std::ceil(w / step));
		rows = 1 + static_cast<int>(std::ceil(h / step));
		nodes.resize(static_cast<size_t>(columns) * rows);
		touched.resize(nodes.size());
	}

	Node Sample(float x, float y) const {
		x = std::clamp(x / step, 0.f, static_cast<float>(columns - 1));
		y = std::clamp(y / step, 0.f, static_cast<float>(rows - 1));
		int ix = static_cast<int>(x), iy = static_cast<int>(y);
		if (ix == x && iy == y) return Get(ix, iy);
		auto top = Lerp(Get(ix, iy), Get(ix + 1, iy), x - ix);
		auto bottom = Lerp(Get(ix, iy + 1), Get(ix + 1, iy + 1), x - ix);
		return Lerp(top, bottom, y - iy);
	}

	void Dab(Brush brush, PointF point, PointF movement, float radius, float density, float pressure, bool reverse) {
		int left = std::max(0, static_cast<int>((point.x - radius) / step));
		int top = std::max(0, static_cast<int>((point.y - radius) / step));
		int right = std::min(columns - 1, static_cast<int>((point.x + radius) / step));
		int bottom = std::min(rows - 1, static_cast<int>((point.y + radius) / step));
		if (right < left || bottom < top) return;
		std::vector<Change> updates;
		updates.reserve(static_cast<size_t>(bottom - top + 1) * (right - left + 1));
		for (int y = top; y <= bottom; ++y) {
			for (int x = left; x <= right; ++x) {
				float dx = x * step - point.x, dy = y * step - point.y;
				float d2 = dx * dx + dy * dy;
				if (d2 >= radius * radius) continue;
				float fade = std::min(1.f, (1 - std::sqrt(d2) / radius) / std::max(.001f, 1 - density));
				float falloff = pressure * fade * fade * (3 - 2 * fade);
				size_t index = static_cast<size_t>(y) * columns + x;
				auto next = MoveNode(x, y, nodes[index], brush, dx, dy, falloff, movement.x, movement.y, reverse);
				if (next != nodes[index]) updates.push_back({index, next});
			}
		}
		for (auto const& change : updates) Set(change.index, change.previous);
	}

	void Finish() {
		if (stroke.empty()) return;
		for (auto const& change : stroke) touched[change.index] = 0;
		redo.clear();
		saved += stroke.size();
		undo.push_back(std::move(stroke));
		stroke.clear();
		while (undo.size() > 1 && (undo.size() > 48 || saved > 64 * 1024 * 1024 / sizeof(Change))) {
			saved -= undo.front().size();
			undo.pop_front();
		}
	}

	bool CanUndo() const { return !undo.empty(); }
	bool CanRedo() const { return !redo.empty(); }

	void Undo(bool forward) {
		auto& from = forward ? redo : undo;
		auto& to = forward ? undo : redo;
		if (from.empty()) return;
		for (auto& change : from.back()) std::swap(change.previous, nodes[change.index]);
		if (forward) saved += from.back().size();
		else saved -= from.back().size();
		to.push_back(std::move(from.back()));
		from.pop_back();
	}

	void Clear(bool shape, bool invert) {
		for (size_t i = 0; i < nodes.size(); ++i) {
			auto next = nodes[i];
			if (shape) next.x = next.y = 0;
			else next.frozen = invert ? 1.f - next.frozen : 0.f;
			Set(i, next);
		}
		Finish();
	}
};

class LiquifyDialog final : public wxDialog {
	Target& target;
	Mesh mesh;
	Brush brush = Warp;
	wxPanel *canvas = nullptr;
	wxScrolledWindow *properties = nullptr;
	wxStaticText *status = nullptr, *zoom_label = nullptr;
	std::vector<EditorButton *> tools;
	EditorButton *undo_button = nullptr, *redo_button = nullptr;
	EditorCheck *preview = nullptr, *show_mask = nullptr, *show_mesh = nullptr;
	EditorNumber *size_field = nullptr;
	EditorSlider *size_slider = nullptr;
	int diameter = 100, density = 40, pressure = 60, rate = 65;
	float zoom = 1.f;
	PointF origin, previous;
	wxPoint cursor{-1, -1}, grab;
	wxBitmap cache;
	wxRect dirty;
	bool brushing = false, panning = false, reverse = false;
	wxTimer hold{this};

	PointF Position(wxPoint p) const {
		return {(p.x - origin.x) / zoom - .5f, (p.y - origin.y) / zoom - .5f};
	}

	void Invalidate() {
		dirty = wxRect(canvas->GetClientSize());
		canvas->Refresh(false);
	}

	void Select(Brush next) {
		if (brushing || panning) return;
		brush = next;
		for (size_t i = 0; i < tools.size(); ++i) tools[i]->SetSelected(i == static_cast<size_t>(brush));
		status->SetLabel(wxGetTranslation(brushes[brush].name));
		canvas->SetCursor(wxCursor(brush == Hand ? wxCURSOR_HAND : brush == Zoom ? wxCURSOR_MAGNIFIER : wxCURSOR_CROSS));
		canvas->SetFocus();
		canvas->Refresh(false);
	}

	void SetZoom(float value, wxPoint center, bool fit = false) {
		auto point = Position(center);
		zoom = std::clamp(value, .005f, 32.f);
		if (fit) {
			point.x = (target.layer.width - 1) * .5f;
			point.y = (target.layer.height - 1) * .5f;
		}
		origin = {center.x - (point.x + .5f) * zoom, center.y - (point.y + .5f) * zoom};
		zoom_label->SetLabel(wxString::Format("%.1f%%", zoom * 100));
		Invalidate();
	}

	void FitImage() {
		auto area = canvas->GetClientSize();
		float factor = std::min((area.x - static_cast<float>(FromDIP(32))) / target.layer.width, (area.y - static_cast<float>(FromDIP(32))) / target.layer.height);
		SetZoom(std::min(1.f, factor), wxPoint(area.x / 2, area.y / 2), true);
	}

	void HistoryButtons() {
		undo_button->Enable(mesh.CanUndo());
		redo_button->Enable(mesh.CanRedo());
	}

	void Undo(bool forward) {
		if (brushing || panning) return;
		mesh.Undo(forward);
		HistoryButtons();
		Invalidate();
	}

	void SetDiameter(int value) {
		diameter = std::clamp(value, 2, 1500);
		size_field->SetValue(diameter);
		size_slider->SetValue(diameter);
		canvas->Refresh(false);
	}

	RGBA Result(int x, int y, Node node) const {
		if (node.x == 0 && node.y == 0) return target.Pixel(x, y);
		return target.Blend(x, y, target.Sample(x + node.x, y + node.y));
	}

	void UpdateCache() {
		auto area = canvas->GetClientSize();
		if (area.x <= 0 || area.y <= 0) return;
		if (!cache.IsOk() || cache.GetSize() != area) {
			cache = wxBitmap(area.x, area.y, 24);
			dirty = wxRect(area);
		}
		dirty.Intersect(wxRect(area));
		if (dirty.IsEmpty()) return;
		wxImage tile(dirty.width, dirty.height, false);
		auto pixel = tile.GetData();
		int checker = std::max(1, FromDIP(8));
		bool show = preview->GetValue(), freeze = show_mask->GetValue();
		for (int y = dirty.y; y <= dirty.GetBottom(); ++y) {
			for (int x = dirty.x; x <= dirty.GetRight(); ++x) {
				int sx = static_cast<int>(std::floor((x + .5f - origin.x) / zoom));
				int sy = static_cast<int>(std::floor((y + .5f - origin.y) / zoom));
				if (sx < 0 || sy < 0 || sx >= target.layer.width || sy >= target.layer.height) {
					*pixel++ = kPasteboardBg.Red(); *pixel++ = kPasteboardBg.Green(); *pixel++ = kPasteboardBg.Blue();
					continue;
				}
				auto node = mesh.Sample(static_cast<float>(sx), static_cast<float>(sy));
				auto result = show ? Result(sx, sy, node) : target.Pixel(sx, sy);
				int backdrop = ((x / checker + y / checker) & 1) ? 202 : 242;
				float overlay = freeze ? node.frozen * .58f : 0;
				if (freeze && target.selection.active)
					overlay = std::max(overlay, .45f * (1 - target.selection.Sample(sx + target.layer.x, sy + target.layer.y) / 255.f));
				auto blend = [&](int color, float tint) {
					int flat = (color * result.a + backdrop * (255 - result.a) + 127) / 255;
					return static_cast<uint8_t>(flat + (tint - flat) * overlay);
				};
				*pixel++ = blend(result.r, 255);
				*pixel++ = blend(result.g, 28);
				*pixel++ = blend(result.b, 20);
			}
		}
		wxMemoryDC memory(cache);
		memory.DrawBitmap(wxBitmap(tile), dirty.x, dirty.y);
		dirty = {};
	}

	void DrawMesh(wxDC& dc) const {
		auto area = canvas->GetClientSize();
		int interval = std::max(2, static_cast<int>(FromDIP(26) / zoom));
		int left = std::max(0, static_cast<int>(-origin.x / zoom) / interval * interval);
		int top = std::max(0, static_cast<int>(-origin.y / zoom) / interval * interval);
		int right = std::min(target.layer.width, static_cast<int>((area.x - origin.x) / zoom) + interval);
		int bottom = std::min(target.layer.height, static_cast<int>((area.y - origin.y) / zoom) + interval);
		auto point = [&](int x, int y) {
			auto node = mesh.Sample(static_cast<float>(x), static_cast<float>(y));
			return wxPoint(static_cast<int>(origin.x + (x - node.x) * zoom), static_cast<int>(origin.y + (y - node.y) * zoom));
		};
		dc.SetPen(wxPen(wxColour(30, 175, 230)));
		for (int y = top; y < bottom; y += interval) {
			for (int x = left; x < right; x += interval) {
				auto here = point(x, y);
				if (x + interval <= target.layer.width) dc.DrawLine(here, point(x + interval, y));
				if (y + interval <= target.layer.height) dc.DrawLine(here, point(x, y + interval));
			}
		}
	}

	void Paint(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(canvas);
		UpdateCache();
		if (cache.IsOk()) dc.DrawBitmap(cache, 0, 0);
		if (show_mesh->GetValue() && preview->GetValue()) DrawMesh(dc);
		if (cursor.x < 0 || panning || brush == Hand || brush == Zoom) return;
		int radius = std::max(2, static_cast<int>(diameter * zoom * .5f));
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.SetPen(*wxBLACK_PEN);
		dc.DrawCircle(cursor, radius + 1);
		dc.SetPen(*wxWHITE_PEN);
		dc.DrawCircle(cursor, radius);
	}

	void Dab(PointF point, PointF movement, float gain) {
		float radius = std::max(mesh.step, diameter * .5f);
		mesh.Dab(brush, point, movement, radius, density * .01f, pressure * .01f * gain, reverse);
		int sx = static_cast<int>(origin.x + (point.x + .5f) * zoom);
		int sy = static_cast<int>(origin.y + (point.y + .5f) * zoom);
		int padding = static_cast<int>((radius + mesh.step * 2) * zoom) + 3;
		dirty.Union(wxRect(sx - padding, sy - padding, padding * 2 + 1, padding * 2 + 1));
		canvas->Refresh(false);
	}

	void Begin(wxMouseEvent& e) {
		if (brushing || panning) return;
		canvas->SetFocus();
		cursor = grab = e.GetPosition();
		if (e.MiddleDown() || brush == Hand || wxGetKeyState(WXK_SPACE)) panning = true;
		else if (brush == Zoom) {
			SetZoom(zoom * (e.AltDown() ? .5f : 2.f), cursor);
			return;
		}
		else {
			brushing = true;
			reverse = e.AltDown();
			previous = Position(cursor);
			if (brush != Warp && brush != PushLeft) {
				Dab(previous, {}, 1);
				if (rate && brush != FreezeMask && brush != ThawMask) hold.Start(30);
			}
		}
		canvas->CaptureMouse();
	}

	void Motion(wxMouseEvent& e) {
		cursor = e.GetPosition();
		if (panning) {
			origin.x += cursor.x - grab.x;
			origin.y += cursor.y - grab.y;
			grab = cursor;
			Invalidate();
			return;
		}
		if (!brushing) { canvas->Refresh(false); return; }
		reverse = e.AltDown();
		auto current = Position(cursor);
		float dx = current.x - previous.x, dy = current.y - previous.y;
		float distance = std::sqrt(dx * dx + dy * dy);
		if (distance < .01f) return;
		// Interpolate quick strokes so event coalescing does not leave gaps.
		int count = std::clamp(static_cast<int>(std::ceil(distance / std::max(1.f, diameter * .13f))), 1, 128);
		for (int i = 0; i < count; ++i) {
			float t = (i + .5f) / count;
			Dab({previous.x + dx * t, previous.y + dy * t}, {dx / count, dy / count}, 1);
		}
		previous = current;
	}

	void End() {
		hold.Stop();
		brushing = panning = false;
		mesh.Finish();
		if (canvas->HasCapture()) canvas->ReleaseMouse();
		HistoryButtons();
		canvas->Refresh(false);
	}

	void Keys(wxKeyEvent& e) {
		int key = e.GetKeyCode();
		if (dynamic_cast<wxTextCtrl *>(FindFocus())) { e.Skip(); return; }
		if (e.CmdDown()) {
			if (key == 'Z') Undo(e.ShiftDown());
			else if (key == '0') FitImage();
			else if (key == '1') {
				auto area = canvas->GetClientSize();
				SetZoom(1, wxPoint(area.x / 2, area.y / 2));
			}
			else e.Skip();
			return;
		}
		if (key == '[' || key == ']') {
			int step = std::max(1, diameter / 10);
			SetDiameter(diameter + (key == '[' ? -step : step));
			return;
		}
		if (key == 'P') { preview->SetValue(!preview->GetValue()); Invalidate(); return; }
		for (size_t i = 0; i < tools.size(); ++i) {
			if (key == brushes[i].key) { Select(static_cast<Brush>(i)); return; }
		}
		e.Skip();
	}

	wxSizer *BuildToolbar() {
		auto column = new wxBoxSizer(wxVERTICAL);
		for (auto const& item : brushes) {
			auto tool = static_cast<Brush>(tools.size());
			if (tool == FreezeMask || tool == Hand) column->AddSpacer(FromDIP(10));
			wxBitmap icon;
			if (item.path) {
				std::string group = R"(<g fill="none" stroke="#e6e6e6" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">)";
				group += item.path;
				group += "</g>";
				icon = MakeSvgIcon(group.c_str(), FromDIP(18));
			}
			else icon = MakeToolIcon(tool == Hand ? ToolId::Hand : ToolId::Zoom, FromDIP(18));
			auto button = IconButton(this, icon, wxGetTranslation(item.name), wxSize(30, 29));
			button->Bind(wxEVT_BUTTON, [this, tool](wxCommandEvent&) { Select(tool); });
			tools.push_back(button);
			column->Add(button);
		}
		return column;
	}

	void Section(wxSizer *column, wxString const& title) {
		auto header = new wxStaticText(properties, wxID_ANY, title);
		header->SetFont(properties->GetFont().Bold());
		header->SetForegroundColour(kTextPrimary);
		column->Add(header, 0, wxEXPAND | wxBOTTOM | wxTOP, FromDIP(10));
	}

	void BrushSetting(wxSizer *column, wxString const& name, int& value, int low, int high) {
		auto row = new wxBoxSizer(wxHORIZONTAL);
		auto label = new wxStaticText(properties, wxID_ANY, name);
		label->SetForegroundColour(kTextPrimary);
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL);
		row->AddStretchSpacer();
		auto field = new EditorNumber(properties, low, high, value, wxSize(58, 20));
		auto slider = new EditorSlider(properties, value, low, high);
		field->SetName(name);
		slider->SetName(name);
		field->Bind(wxEVT_SPINCTRL, [this, &value, field, slider](wxSpinEvent&) {
			value = field->GetValue();
			slider->SetValue(value);
			canvas->Refresh(false);
		});
		slider->Bind(wxEVT_SLIDER, [this, &value, field, slider](wxCommandEvent&) {
			value = slider->GetValue();
			field->SetValue(value);
			canvas->Refresh(false);
		});
		if (&value == &diameter) { size_slider = slider; size_field = field; }
		row->Add(field, 0, wxALIGN_CENTER_VERTICAL);
		column->Add(row, 0, wxEXPAND);
		column->Add(slider, 0, wxEXPAND | wxBOTTOM, FromDIP(3));
	}

	EditorCheck *Check(wxSizer *column, wxString const& title, bool initial) {
		auto check = new EditorCheck(properties, wxID_ANY, title);
		check->SetValue(initial);
		check->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Invalidate(); });
		column->Add(check, 0, wxBOTTOM, FromDIP(5));
		return check;
	}

	wxSizer *BuildSidebar() {
		auto side = new wxBoxSizer(wxVERTICAL);
		properties = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(246, 320)), wxVSCROLL | wxBORDER_NONE);
		properties->SetScrollRate(0, FromDIP(15));
		properties->SetBackgroundColour(kPanelBodyBg);
		properties->SetForegroundColour(kTextPrimary);
		properties->SetFont(GetFont());
		auto column = new wxBoxSizer(wxVERTICAL);
		Section(column, _("Brush Tool Options"));
		BrushSetting(column, _("Size"), diameter, 2, 1500);
		BrushSetting(column, _("Density"), density, 0, 100);
		BrushSetting(column, _("Pressure"), pressure, 0, 100);
		BrushSetting(column, _("Rate"), rate, 0, 100);
		Section(column, _("Mask Options"));
		auto masks = new wxBoxSizer(wxHORIZONTAL);
		auto add_clear = [this](wxSizer *row, wxString const& title, bool shape, bool invert) {
			auto button = new EditorButton(properties, wxID_ANY, title, ButtonStyle::Outline, wxSize(-1, 25));
			button->Bind(wxEVT_BUTTON, [this, shape, invert](wxCommandEvent&) {
				mesh.Clear(shape, invert);
				HistoryButtons();
				Invalidate();
			});
			row->Add(button, 1, wxEXPAND);
		};
		add_clear(masks, _("Clear Mask"), false, false);
		masks->AddSpacer(FromDIP(6));
		add_clear(masks, _("Invert Mask"), false, true);
		column->Add(masks, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		Section(column, _("View Options"));
		show_mesh = Check(column, _("Show Mesh"), false);
		show_mask = Check(column, _("Show Mask"), true);
		Section(column, _("Brush Reconstruct Options"));
		auto history = new wxBoxSizer(wxHORIZONTAL);
		undo_button = new EditorButton(properties, wxID_ANY, _("Undo"), ButtonStyle::Outline, wxSize(-1, 25));
		redo_button = new EditorButton(properties, wxID_ANY, _("Redo"), ButtonStyle::Outline, wxSize(-1, 25));
		undo_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Undo(false); });
		redo_button->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Undo(true); });
		history->Add(undo_button, 1);
		history->AddSpacer(FromDIP(6));
		history->Add(redo_button, 1);
		column->Add(history, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		auto reset = new wxBoxSizer(wxHORIZONTAL);
		add_clear(reset, _("Restore All"), true, false);
		column->Add(reset, 0, wxEXPAND | wxBOTTOM, FromDIP(12));
		HistoryButtons();
		auto inset = new wxBoxSizer(wxVERTICAL);
		inset->Add(column, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(10));
		properties->SetSizer(inset);
		side->Add(properties, 1, wxEXPAND);
		preview = new EditorCheck(this, wxID_ANY, _("Preview"));
		preview->SetValue(true);
		preview->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Invalidate(); });
		side->Add(preview, 0, wxALL, FromDIP(10));
		auto buttons = new wxBoxSizer(wxHORIZONTAL);
		auto cancel = new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(90, 28));
		auto ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(90, 28));
		ok->SetDefault();
		buttons->Add(cancel, 1);
		buttons->AddSpacer(FromDIP(10));
		buttons->Add(ok, 1);
		side->Add(buttons, 0, wxEXPAND | wxBOTTOM | wxLEFT | wxRIGHT, FromDIP(10));
		return side;
	}

	wxSizer *BuildViewport() {
		auto middle = new wxBoxSizer(wxVERTICAL);
		canvas = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS | wxBORDER_NONE);
		canvas->SetBackgroundStyle(wxBG_STYLE_PAINT);
		canvas->SetBackgroundColour(kPasteboardBg);
		canvas->Bind(wxEVT_PAINT, &LiquifyDialog::Paint, this);
		canvas->Bind(wxEVT_LEFT_DOWN, &LiquifyDialog::Begin, this);
		canvas->Bind(wxEVT_MIDDLE_DOWN, &LiquifyDialog::Begin, this);
		canvas->Bind(wxEVT_MOTION, &LiquifyDialog::Motion, this);
		canvas->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) { if (brushing) Motion(e); End(); });
		canvas->Bind(wxEVT_MIDDLE_UP, [this](wxMouseEvent&) { End(); });
		canvas->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { End(); });
		canvas->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
			if (!brushing && !panning) SetZoom(zoom * (e.GetWheelRotation() > 0 ? 1.25f : .8f), e.GetPosition());
		});
		canvas->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) {
			if (!canvas->HasCapture()) { cursor = {-1, -1}; canvas->Refresh(false); }
		});
		canvas->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { Invalidate(); e.Skip(); });
		middle->Add(canvas, 1, wxEXPAND);
		auto footer = new wxBoxSizer(wxHORIZONTAL);
		zoom_label = new wxStaticText(this, wxID_ANY, "100.0%", wxDefaultPosition, FromDIP(wxSize(64, 20)), wxALIGN_CENTER | wxST_NO_AUTORESIZE);
		zoom_label->SetForegroundColour(kTextPrimary);
		footer->Add(zoom_label, 0, wxALIGN_CENTER_VERTICAL);
		auto fit = new EditorButton(this, wxID_ANY, _("Fit on Screen"), ButtonStyle::Flat);
		fit->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { FitImage(); });
		footer->Add(fit, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
		status = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END);
		status->SetForegroundColour(kTextMuted);
		footer->Add(status, 1, wxALIGN_CENTER_VERTICAL);
		middle->Add(footer, 0, wxEXPAND | wxTOP, FromDIP(4));
		return middle;
	}

public:
	LiquifyDialog(wxWindow *parent, Target& src)
	: wxDialog(parent, wxID_ANY, _("Liquify"), wxDefaultPosition, wxDefaultSize,
		wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMAXIMIZE_BOX)
	, target(src), mesh(src.layer.width, src.layer.height) {
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(parent, 12));
		ApplyDarkTitleBar(this, kPanelHeaderBg);
		diameter = std::clamp(std::min(src.layer.width, src.layer.height) / 5, 8, 300);
		auto root = new wxBoxSizer(wxHORIZONTAL);
		root->Add(BuildToolbar(), 0, wxALL, FromDIP(5));
		root->Add(BuildViewport(), 1, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(4));
		root->Add(BuildSidebar(), 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(5));
		SetSizer(root);
		SetMinClientSize(FromDIP(wxSize(560, 390)));
		auto area = wxDisplay(parent).GetClientArea();
		SetClientSize(std::min(FromDIP(1200), area.width - FromDIP(60)), std::min(FromDIP(805), area.height - FromDIP(90)));
		Layout();
		CenterOnParent();
		Select(Warp);
		FitImage();
		Bind(wxEVT_CHAR_HOOK, &LiquifyDialog::Keys, this);
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
			if (brushing) Dab(previous, {}, .01f * rate);
		});
	}

	bool Run() {
		bool apply = ShowModal() == wxID_OK;
		End();
		if (!apply) return false;
		for (int y = 0; y < target.layer.height; ++y) {
			for (int x = 0; x < target.layer.width; ++x) {
				auto displacement = mesh.Sample(static_cast<float>(x), static_cast<float>(y));
				if (displacement.x != 0 || displacement.y != 0)
					target.Store(x, y, Result(x, y, displacement));
			}
		}
		return true;
	}
};

} // namespace

bool ShowLiquify(wxWindow *parent, Target& target) {
	return LiquifyDialog(parent, target).Run();
}

} // namespace image_editor::ui::filters
