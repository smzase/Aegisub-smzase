// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_menu.h"

#include "image_editor_controls.h"

#include <wx/weakref.h>

#ifdef __WXMSW__
#include <commctrl.h>
#endif

namespace image_editor::ui {
namespace {

bool Available(EditorButton *button) {
	return button && !button->IsBeingDeleted() && button->IsShownOnScreen() && button->IsEnabled();
}

#ifdef __WXMSW__
// wx dispatches the chosen command (which can itself open a modal window)
// before PopupMenu returns. Limit interception to the native menu loop.
class MenuLoop {
	inline static thread_local MenuLoop *active = nullptr;
	HWND owner;
	HHOOK hook = nullptr;
	HMENU root = nullptr;
	int children = 0;
	bool opens_submenu = false;
	std::vector<EditorButton*> const& buttons;
	int current;
	wxWeakRef<EditorButton> selected;
	wxRect bar;
	POINT& cursor;
	int next = -1;

	void Stop() {
		if (hook) {
			::UnhookWindowsHookEx(hook);
			hook = nullptr;
			active = nullptr;
		}
		if (owner) {
			::RemoveWindowSubclass(owner, WindowProc, reinterpret_cast<UINT_PTR>(this));
			owner = nullptr;
		}
		if (selected) {
			selected->SetSelected(false);
			selected.Release();
		}
	}

	static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
		auto& loop = *reinterpret_cast<MenuLoop *>(id);
		switch (message) {
			case WM_INITMENUPOPUP:
				if (loop.root) ++loop.children;
				else {
					loop.root = reinterpret_cast<HMENU>(wp);
					loop.hook = ::SetWindowsHookExW(WH_MSGFILTER, Filter, nullptr, ::GetCurrentThreadId());
					if (loop.hook) active = &loop;
				}
				break;
			case WM_UNINITMENUPOPUP:
				if (loop.children && reinterpret_cast<HMENU>(wp) != loop.root) --loop.children;
				break;
			case WM_MENUSELECT:
				if (reinterpret_cast<HMENU>(lp) == loop.root)
					loop.opens_submenu = (HIWORD(wp) & (MF_POPUP | MF_DISABLED | MF_GRAYED)) == MF_POPUP;
				break;
			case WM_EXITMENULOOP:
			case WM_NCDESTROY:
				loop.Stop();
				break;
		}
		return ::DefSubclassProc(hwnd, message, wp, lp);
	}

	int TitleAt(POINT pt) const {
		if (!bar.Contains(pt.x, pt.y)) return -1;
		// Account for popups opening upwards over a title near the screen edge.
		auto hwnd = ::WindowFromPoint(pt);
		for (int i = 0; i < int(buttons.size()); ++i)
			if (buttons[i] && buttons[i]->GetHandle() == hwnd) return i;
		return -1;
	}

	int Adjacent(int step) const {
		int count = int(buttons.size());
		for (int i = (current + step + count) % count; i != current; i = (i + step + count) % count)
			if (Available(buttons[i])) return i;
		return -1;
	}

	bool Handle(MSG const& msg) {
		int target;
		switch (msg.message) {
			case WM_MOUSEMOVE:
			case WM_NCMOUSEMOVE:
				// Switching with the keyboard can generate a stationary mouse move.
				if (cursor.x == msg.pt.x && cursor.y == msg.pt.y) return false;
				cursor = msg.pt;
				target = TitleAt(msg.pt);
				if (target == current) return false;
				break;
			case WM_LBUTTONDOWN:
			case WM_LBUTTONDBLCLK:
				target = TitleAt(msg.pt);
				break;
			case WM_KEYDOWN:
				// Let Windows enter/leave child menus and handle Escape and Alt.
				if (children || (msg.wParam != VK_LEFT && msg.wParam != VK_RIGHT)) return false;
				if (msg.wParam == VK_RIGHT && opens_submenu) return false;
				target = Adjacent(msg.wParam == VK_LEFT ? -1 : 1);
				break;
			default:
				return false;
		}
		if (target < 0 || !::EndMenu()) return false;
		next = target == current ? -1 : target;
		return true;
	}

	static LRESULT CALLBACK Filter(int code, WPARAM wp, LPARAM lp) {
		// Consume the down message here so closing a title cannot open it again.
		if (code == MSGF_MENU && active && active->Handle(*reinterpret_cast<MSG const *>(lp))) return TRUE;
		return ::CallNextHookEx(nullptr, code, wp, lp);
	}

public:
	MenuLoop(wxWindow *window, std::vector<EditorButton*> const& titles, int index, POINT& last_position)
	: owner(static_cast<HWND>(window->GetHandle())), buttons(titles), current(index), selected(titles[index]),
	  bar(selected->GetParent()->GetScreenRect()), cursor(last_position) {
		selected->SetSelected(true);
		selected->Update();
		if (active || !::SetWindowSubclass(owner, WindowProc, reinterpret_cast<UINT_PTR>(this), 0)) owner = nullptr;
	}
	~MenuLoop() { Stop(); }
	int Next() const { return next; }
};
#endif

} // namespace

void TrackEditorMenu(wxWindow *owner, std::vector<EditorButton*> const& buttons, int index,
	std::function<void(int, wxPoint)> const& show) {
	if (!show) return;
	wxWeakRef<wxWindow> window(owner);
#ifdef __WXMSW__
	POINT cursor{};
	::GetCursorPos(&cursor);
#endif
	while (window && !window->IsBeingDeleted() && index >= 0 && index < int(buttons.size()) && Available(buttons[index])) {
		auto *title = buttons[index];
		wxPoint position = title->GetScreenPosition() + wxPoint(0, title->GetSize().y);
#ifdef __WXMSW__
		MenuLoop loop(owner, buttons, index, cursor);
		show(index, position);
		index = loop.Next();
#else
		show(index, position);
		return;
#endif
	}
}

} // namespace image_editor::ui
