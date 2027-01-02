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

#include "image_editor_photoshop.h"
#include "image_editor_psd.h"
#include "compat.h"

#include <wx/intl.h>
#include <wx/msgdlg.h>

#ifdef __WXMSW__
#include "image_editor_controls.h"

#include <boost/locale/encoding_utf.hpp>
#include <boost/scope_exit.hpp>
#include <wx/dialog.h>
#include <wx/filename.h>
#include <wx/progdlg.h>
#include <wx/stattext.h>
#include <wx/timer.h>

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "windowscodecs.lib")
#endif
#endif

namespace image_editor::ui {
namespace {

void Report(wxWindow *parent, wxString const& message) {
	wxMessageBox(message, "Adobe Photoshop", wxOK | wxICON_WARNING, parent);
}

#ifdef __WXMSW__
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;

// Photoshop's numeric plug-in menu IDs change when plug-ins are added or
// removed. Use registered Action Manager event names and PiPL EventIDs.
struct PhotoshopTool {
	char const *label;
	wchar_t const *action;
	enum Kind { Filter, Select, Refine, Mask, Fill, Replace } kind = Filter;
	bool SelectionOnly() const { return kind == Select || kind == Refine; }
};

constexpr int first_tool = 25700;
constexpr PhotoshopTool tools[] = {
	{wxTRANSLATE("Filter Gallery"), L"GEfc"},
	{wxTRANSLATE("Adaptive Wide Angle"), L"waiC"},
	{wxTRANSLATE("Camera Raw Filter"), L"Adobe Camera Raw Filter"},
	{wxTRANSLATE("Lens Correction"), L"LnCr"},
	{wxTRANSLATE("Liquify"), L"LqFy"},
	{wxTRANSLATE("Vanishing Point"), L"VnPt"},
	{wxTRANSLATE("Oil Paint"), L"oilPaint"},
	{wxTRANSLATE("Smart Sharpen"), L"smartSharpen"},
	{wxTRANSLATE("Select Subject"), L"autoCutout", PhotoshopTool::Select},
	{wxTRANSLATE("Select Sky"), L"selectSky", PhotoshopTool::Select},
	{wxTRANSLATE("Select and Mask"), L"smartBrushWorkspace", PhotoshopTool::Refine},
	{wxTRANSLATE("Remove Background"), L"removeBackground", PhotoshopTool::Mask},
	{wxTRANSLATE("Content-Aware Fill"), L"cafWorkspace", PhotoshopTool::Fill},
	{wxTRANSLATE("Sky Replacement"), L"skyReplacement", PhotoshopTool::Replace}
};

enum class Problem { Connection, Script, Tool, NoDocument, Closed, Size, NoSelection, SelectionSize,
	TemporaryFile, Image, Source, Cancelled };

struct Failure {
	Problem problem;
	HRESULT hr = S_OK;
	std::wstring detail{};
};

void Check(HRESULT hr, Problem problem) {
	if (FAILED(hr)) throw Failure{problem, hr, {}};
}

struct Apartment {
	Apartment() { Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), Problem::Connection); }
	~Apartment() { CoUninitialize(); }
};

// Photoshop writes the copy by name. Reserve a unique directory so there
// is nothing to overwrite and the final filename already uses the requested suffix.
class TransferFile {
	std::wstring directory;
public:
	std::wstring path;
	std::string selection_name;

	explicit TransferFile(bool layers) {
		wchar_t temp[MAX_PATH + 1]{};
		DWORD length = GetTempPathW(MAX_PATH + 1, temp);
		if (!length || length > MAX_PATH) throw Failure{Problem::TemporaryFile};
		GUID id;
		wchar_t name[40]{};
		Check(CoCreateGuid(&id), Problem::TemporaryFile);
		if (!StringFromGUID2(id, name, 40)) throw Failure{Problem::TemporaryFile};
		selection_name = "Aegisub-" + boost::locale::conv::utf_to_utf<char>(name + 1, name + 9);
		directory = std::wstring(temp) + L"Aegisub-" + name;
		path = directory + (layers ? L"\\layers.psd" : L"\\composite.png");
		if (!CreateDirectoryW(directory.c_str(), nullptr))
			throw Failure{Problem::TemporaryFile, HRESULT_FROM_WIN32(GetLastError())};
	}

	~TransferFile() {
		DeleteFileW(path.c_str());
		RemoveDirectoryW(directory.c_str());
	}
};

// Quote every UTF-16 code unit. Filenames containing a quote, line separator,
// surrogate pair or backslash cannot introduce script syntax.
std::wstring ScriptLiteral(std::wstring const& value) {
	constexpr wchar_t hex[] = L"0123456789abcdef";
	std::wstring quoted = L"\"";
	for (wchar_t ch : value) {
		quoted += L"\\u";
		for (int shift = 12; shift >= 0; shift -= 4) quoted += hex[(ch >> shift) & 15];
	}
	return quoted + L"\"";
}

std::wstring OpenScript(std::wstring const& path) {
	return LR"js((function (file) {
	var oldDialogs = app.displayDialogs;
	try {
		var doc = null;
		for (var i = 0; i < app.documents.length; ++i) {
			var candidate = app.documents[i];
			try {
				if (candidate.fullName.fsName.toLowerCase() == file.fsName.toLowerCase()) {
					doc = candidate;
					break;
				}
			} catch (unsaved) {}
		}
		app.displayDialogs = DialogModes.NO;
		if (doc) app.activeDocument = doc;
		else doc = app.open(file);
		app.bringToFront();
		return "OK:" + doc.name;
	} finally {
		app.displayDialogs = oldDialogs;
	}
})(new File()js" + ScriptLiteral(path) + L"));";
}

// Never hand a file in our temporary directory to the user for editing.
// Even if Photoshop resolves app.open to an existing tab, only close a
// document created by this call whose full path matches the private PSD.
std::wstring EditScript(std::wstring const& path, std::wstring const& name, std::wstring const& channel) {
	return LR"js((function (file, name, channel) {
	var oldDialogs = app.displayDialogs;
	var previous = {}, names = {};
	for (var i = 0; i < app.documents.length; ++i) {
		var doc = app.documents[i];
		if (!doc.id) return "NO_ID";
		previous[doc.id] = true;
		names[doc.name.toLowerCase()] = true;
	}
	var title = name;
	for (var n = 2; names[title.toLowerCase()]; ++n) title = name + " (" + n + ")";
	var input = null, inputId;
	try {
		app.displayDialogs = DialogModes.NO;
		var opened = app.open(file);
		if (!opened.id || previous[opened.id] ||
			opened.fullName.fsName.toLowerCase() != file.fsName.toLowerCase()) return "OPEN_FAILED";
		input = opened;
		inputId = opened.id;
		var edit = input.duplicate(title, false);
		if (!edit.id || edit.id == inputId || previous[edit.id]) return "NO_ID";
		var editId = edit.id;
		if (channel) {
			app.activeDocument = edit;
			if (app.activeDocument.id != editId) return "CLOSED";
			try {
				var alpha = edit.channels.getByName(channel);
				edit.selection.load(alpha, SelectionType.REPLACE);
				alpha.remove();
				edit.activeChannels = edit.componentChannels;
			} catch (error) {
				if (edit.id == editId) edit.close(SaveOptions.DONOTSAVECHANGES);
				throw error;
			}
		}
	} finally {
		try {
			if (input && input.id == inputId) {
				app.activeDocument = input;
				if (app.activeDocument.id == inputId) input.close(SaveOptions.DONOTSAVECHANGES);
			}
		}
		finally { app.displayDialogs = oldDialogs; }
	}
	app.activeDocument = edit;
	if (app.activeDocument.id != editId) return "CLOSED";
	app.bringToFront();
	return "OK:" + editId + ":" + edit.name;
})(new File()js" + ScriptLiteral(path) + L"), " + ScriptLiteral(name) + L", " + ScriptLiteral(channel) + L");";
}

std::wstring TargetScript(std::wstring const& id) {
	if (id.empty()) return L"app.documents.length ? app.activeDocument : null";
	return LR"js((function (id) {
	for (var i = 0; i < app.documents.length; ++i) {
		var doc = app.documents[i];
		if (String(doc.id) === id) return doc;
	}
	return null;
})()js" + ScriptLiteral(id) + L")";
}

std::wstring FocusScript(std::wstring const& id) {
	return LR"js((function (doc) {
	if (!doc) return "CLOSED";
	var id = doc.id;
	app.activeDocument = doc;
	if (app.activeDocument.id != id) return "CLOSED";
	app.bringToFront();
	return "OK:" + doc.name;
})()js" + TargetScript(id) + L");";
}

std::wstring ToolScript(std::wstring const& id, PhotoshopTool const& tool) {
	return LR"js((function (doc, action) {
	if (!doc) return "CLOSED";
	var id = doc.id, oldDialogs = app.displayDialogs;
	app.activeDocument = doc;
	if (app.activeDocument.id != id) return "CLOSED";
	app.bringToFront();
	var s = stringIDToTypeID, c = charIDToTypeID;
	try {
		if (app.activeDocument.id != id) return "CLOSED";
		var options = new ActionDescriptor();
		if (action == "autoCutout" || action == "selectSky" || action == "removeBackground") {
			doc.selection.deselect();
			options.putBoolean(s("sampleAllLayers"), false);
			executeAction(s(action == "selectSky" ? "selectSky" : "autoCutout"), options, DialogModes.NO);
			if (app.activeDocument.id != id) return "CLOSED";
			// A successful command can still produce an empty selection.
			if (!doc.selection.bounds) return "EMPTY_SELECTION";
			if (action == "removeBackground") {
				var mask = new ActionDescriptor(), target = new ActionReference();
				mask.putClass(c("Nw  "), c("Chnl"));
				target.putEnumerated(c("Chnl"), c("Chnl"), c("Msk "));
				mask.putReference(c("At  "), target);
				mask.putEnumerated(c("Usng"), c("UsrM"), c("RvlS"));
				executeAction(c("Mk  "), mask, DialogModes.NO);
			}
		} else {
			app.displayDialogs = DialogModes.ALL;
			executeAction(action.length == 4 ? c(action) : s(action), options, DialogModes.ALL);
		}
		return "OK:";
	} catch (error) {
		if (error.number == 8007 || error.number == -128) return "OK:cancel";
		return String(error.number) + " " + error.message;
	} finally {
		app.displayDialogs = oldDialogs;
	}
})()js" + TargetScript(id) + L", " + ScriptLiteral(tool.action) + L");";
}

std::wstring ScriptFile(std::optional<TransferFile> const& file) {
	return file ? L"new File(" + ScriptLiteral(file->path) + L")" : L"null";
}

std::wstring CaptureScript(std::optional<TransferFile> const& image, std::optional<TransferFile> const& native,
	std::optional<TransferFile> const& selection, std::wstring const& id) {
	return LR"js((function (file, nativeFile, selectionFile, source) {
	if (!source) return "EMPTY";
	var previous = app.activeDocument;
	var sourceId = source.id;
	var oldDialogs = app.displayDialogs;
	var copy = null, copyId;
	try {
		app.displayDialogs = DialogModes.NO;
		app.activeDocument = source;
		if (app.activeDocument.id != sourceId) return "CLOSED";
		var title = source.name;
		if (source.width.as("px") > 8192 || source.height.as("px") > 8192) return "SIZE";
		// A normal duplicate loses the live selection. Copy the selection
		// channel straight into a new, one-channel document instead.
		if (selectionFile) {
			var selected = false;
			try { selected = !!source.selection.bounds; }
			catch (empty) { if (empty.number != 1302) throw empty; }
			if (selected) {
				var existing = {};
				for (var i = 0; i < app.documents.length; ++i) {
					var docId = app.documents[i].id;
					if (!docId) return "NO_ID";
					existing[docId] = true;
				}
				var s = stringIDToTypeID, make = new ActionDescriptor(), ref = new ActionReference();
				make.putClass(s("new"), s("document"));
				ref.putProperty(s("channel"), s("selection"));
				make.putReference(s("using"), ref);
				executeAction(s("make"), make, DialogModes.NO);
				copyId = app.activeDocument.id;
				if (!copyId || existing[copyId]) return "NO_ID";
				copy = app.activeDocument;
				if (copy.mode != DocumentMode.GRAYSCALE) copy.changeMode(ChangeMode.GRAYSCALE);
				if (copy.bitsPerChannel != BitsPerChannelType.EIGHT)
					copy.bitsPerChannel = BitsPerChannelType.EIGHT;
				var maskOptions = new PNGSaveOptions();
				maskOptions.interlaced = false;
				maskOptions.compression = 1;
				copy.saveAs(selectionFile, maskOptions, true, Extension.LOWERCASE);
				if (!file) return "OK:1";
				if (copy.id != copyId) return "CLOSED";
				copy.close(SaveOptions.DONOTSAVECHANGES);
				copy = null;
				app.activeDocument = source;
				if (app.activeDocument.id != sourceId) return "CLOSED";
			} else if (!file) return "NO_SELECTION";
			title = (selected ? "1" : "0") + title;
		}
		var duplicate = source.duplicate();
		if (sourceId && (!duplicate.id || duplicate.id == sourceId || duplicate.id == previous.id)) return "NO_ID";
		copyId = duplicate.id;
		copy = duplicate;
		app.activeDocument = copy;
		if (app.activeDocument.id != copyId) return "CLOSED";
		// Save before changing colour mode or bit depth for the preview.
		if (nativeFile) {
			var nativeOptions = new PhotoshopSaveOptions();
			nativeOptions.layers = true;
			nativeOptions.alphaChannels = true;
			nativeOptions.spotColors = true;
			nativeOptions.embedColorProfile = true;
			nativeOptions.maximizeCompatibility = true;
			copy.saveAs(nativeFile, nativeOptions, true, Extension.LOWERCASE);
		}
		if (copy.mode == DocumentMode.BITMAP || copy.mode == DocumentMode.DUOTONE)
			copy.changeMode(ChangeMode.GRAYSCALE);
		if (copy.mode != DocumentMode.RGB) copy.changeMode(ChangeMode.RGB);
		if (copy.bitsPerChannel != BitsPerChannelType.EIGHT)
			copy.bitsPerChannel = BitsPerChannelType.EIGHT;
		var options;
		if (file.name == "layers.psd") {
			options = new PhotoshopSaveOptions();
			options.layers = true;
			options.alphaChannels = true;
			options.maximizeCompatibility = true;
		} else {
			options = new PNGSaveOptions();
			options.interlaced = false;
			options.compression = 1;
		}
		copy.saveAs(file, options, true, Extension.LOWERCASE);
		return "OK:" + title;
	} finally {
		try {
			if (copy && copy.id == copyId) copy.close(SaveOptions.DONOTSAVECHANGES);
		} finally {
			try { app.activeDocument = previous; }
			finally { app.displayDialogs = oldDialogs; }
		}
	}
})()js" + ScriptFile(image) + L", " + ScriptFile(native) + L", " + ScriptFile(selection) + L", " + TargetScript(id) + L");";
}

ComPtr<IDispatch> Connect() {
	CLSID clsid;
	Check(CLSIDFromProgIDEx(L"Photoshop.Application", &clsid), Problem::Connection);
	ComPtr<IUnknown> active;
	ComPtr<IDispatch> app;
	auto hr = GetActiveObject(clsid, nullptr, &active);
	if (hr == MK_E_UNAVAILABLE)
		Check(CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&app)), Problem::Connection);
	else {
		Check(hr, Problem::Connection);
		Check(active.As(&app), Problem::Connection);
	}
	return app;
}

struct ScriptResult {
	VARIANT value{};
	EXCEPINFO error{};
	~ScriptResult() {
		VariantClear(&value);
		SysFreeString(error.bstrSource);
		SysFreeString(error.bstrDescription);
		SysFreeString(error.bstrHelpFile);
	}
};

// A busy Photoshop may explicitly refuse a COM call during startup or while
// a modal prompt is open. Only retry calls the server did not execute.
template<class Call>
HRESULT InvokeWhenReady(std::atomic_bool const& stop, Call call) {
	auto deadline = std::chrono::steady_clock::now() + 15s;
	for (;;) {
		if (stop) throw Failure{Problem::Cancelled};
		HRESULT hr = call();
		if ((hr != RPC_E_CALL_REJECTED && hr != RPC_E_SERVERCALL_RETRYLATER) ||
			std::chrono::steady_clock::now() >= deadline) return hr;
		std::this_thread::sleep_for(200ms);
	}
}

std::wstring RunScript(IDispatch *app, std::wstring const& script, std::atomic_bool const& stop,
	Problem empty = Problem::NoDocument) {
	wchar_t method[] = L"DoJavaScript";
	LPOLESTR name = method;
	DISPID id;
	Check(InvokeWhenReady(stop, [&] {
		return app->GetIDsOfNames(IID_NULL, &name, 1, LOCALE_USER_DEFAULT, &id);
	}), Problem::Script);
	std::unique_ptr<wchar_t, decltype(&SysFreeString)> source(SysAllocString(script.c_str()), SysFreeString);
	if (!source) throw std::bad_alloc();
	// COM passes arguments backwards. Some versions require explicit markers
	// for the optional arguments and execution mode.
	VARIANTARG args[3]{};
	args[0].vt = args[1].vt = VT_ERROR;
	args[0].scode = args[1].scode = DISP_E_PARAMNOTFOUND;
	args[2].vt = VT_BSTR;
	args[2].bstrVal = source.get();
	DISPPARAMS params{args + 2, nullptr, 1, 0};
	for (;;) {
		ScriptResult result;
		HRESULT hr = InvokeWhenReady(stop, [&] {
			return app->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD,
				&params, &result.value, &result.error, nullptr);
		});
		if (params.cArgs == 1 && (hr == DISP_E_BADPARAMCOUNT || hr == DISP_E_PARAMNOTOPTIONAL)) {
			params = {args, nullptr, 3, 0};
			continue;
		}
		if (FAILED(hr)) {
			if (result.error.pfnDeferredFillIn) result.error.pfnDeferredFillIn(&result.error);
			throw Failure{Problem::Script, hr, result.error.bstrDescription ? result.error.bstrDescription : L""};
		}
		if (result.value.vt != VT_BSTR || !result.value.bstrVal) throw Failure{Problem::Script};
		std::wstring text(result.value.bstrVal);
		if (text == L"EMPTY") throw Failure{empty};
		if (text == L"CLOSED") throw Failure{Problem::Closed};
		if (text == L"SIZE") throw Failure{Problem::Size};
		if (text == L"NO_SELECTION") throw Failure{Problem::NoSelection};
		if (text.compare(0, 3, L"OK:") != 0) throw Failure{Problem::Script, E_FAIL, text};
		return text.substr(3);
	}
}

// Give the wxImage the worker's two allocations without copying the whole
// image on the UI thread. WIC's RGBA format supplies straight alpha.
using Pixels = std::unique_ptr<unsigned char, decltype(&std::free)>;
struct Transfer {
	std::wstring title;
	std::optional<Document> document;
	PhotoshopSource source;
	std::string message;
	UINT width = 0, height = 0;
	Pixels rgb{nullptr, std::free}, alpha{nullptr, std::free};
	std::vector<uint8_t> rgba, selection;
};

enum class PixelLayout { Separate, Interleaved, Selection };

void Decode(std::wstring const& path, Transfer& out, std::atomic_bool const& stop, PixelLayout layout) {
	ComPtr<IWICImagingFactory> factory;
	Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
		IID_PPV_ARGS(&factory)), Problem::Image);
	ComPtr<IWICBitmapDecoder> decoder;
	Check(factory->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
		&decoder), Problem::Image);
	ComPtr<IWICBitmapFrameDecode> frame;
	Check(decoder->GetFrame(0, &frame), Problem::Image);
	UINT width, height;
	Check(frame->GetSize(&width, &height), Problem::Image);
	if (!width || !height || width > 8192 || height > 8192) throw Failure{Problem::Size};
	if (out.width && (out.width != width || out.height != height)) throw Failure{Problem::SelectionSize};
	out.width = width;
	out.height = height;
	ComPtr<IWICFormatConverter> converter;
	Check(factory->CreateFormatConverter(&converter), Problem::Image);
	bool grayscale = layout == PixelLayout::Selection;
	Check(converter->Initialize(frame.Get(), grayscale ? GUID_WICPixelFormat8bppGray : GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
		nullptr, 0, WICBitmapPaletteTypeCustom), Problem::Image);
	UINT count = out.width * out.height;
	UINT stride = out.width * (grayscale ? 1 : 4);
	constexpr UINT band = 64;
	std::vector<unsigned char> pixels;
	if (layout == PixelLayout::Interleaved) out.rgba.resize(count * 4);
	else if (grayscale) out.selection.resize(count);
	else {
		out.rgb.reset(static_cast<unsigned char *>(std::malloc(count * 3)));
		out.alpha.reset(static_cast<unsigned char *>(std::malloc(count)));
		if (!out.rgb || !out.alpha) throw std::bad_alloc();
		pixels.resize(stride * band);
	}
	auto *direct = grayscale ? out.selection.data() : out.rgba.data();
	for (UINT y = 0; y < out.height; y += band) {
		if (stop) throw Failure{Problem::Cancelled};
		UINT rows = (std::min)(band, out.height - y);
		WICRect region{0, int(y), int(out.width), int(rows)};
		auto *destination = layout == PixelLayout::Separate ? pixels.data() : direct + y * stride;
		Check(converter->CopyPixels(&region, stride, rows * stride, destination), Problem::Image);
		if (layout != PixelLayout::Separate) continue;
		auto *rgb = out.rgb.get() + y * out.width * 3;
		auto *alpha = out.alpha.get() + y * out.width;
		for (UINT i = 0; i < rows * out.width; ++i) {
			rgb[3*i] = pixels[4*i];
			rgb[3*i+1] = pixels[4*i+1];
			rgb[3*i+2] = pixels[4*i+2];
			alpha[i] = pixels[4*i+3];
		}
	}
}

enum class CaptureMode { Composite, Layers, WithSource, Selection };

PhotoshopSource ReadNativeSource(std::wstring const& path) {
	std::ifstream file(std::filesystem::path(path), std::ios::binary | std::ios::ate);
	auto size = static_cast<std::streamoff>(file.tellg());
	if (size < 26 || size > static_cast<std::streamoff>(kMaxPhotoshopSourceBytes)) throw Failure{Problem::Source};
	auto bytes = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(size));
	file.seekg(0);
	if (!file.read(reinterpret_cast<char *>(bytes->data()), size) || std::memcmp(bytes->data(), "8BPS\0\1", 6))
		throw Failure{Problem::Source};
	return bytes;
}

Transfer Capture(IDispatch *app, CaptureMode mode, std::atomic_bool const& stop, std::wstring const& id = {}) {
	Transfer out;
	std::optional<TransferFile> copy, native, selection;
	if (mode != CaptureMode::Selection) copy.emplace(mode == CaptureMode::Layers);
	if (mode == CaptureMode::WithSource) native.emplace(true);
	if (!id.empty()) selection.emplace(false);
	out.title = RunScript(app, CaptureScript(copy, native, selection, id), stop,
		id.empty() ? Problem::NoDocument : Problem::Closed);
	if (stop) throw Failure{Problem::Cancelled};
	if (native) out.source = ReadNativeSource(native->path);
	if (mode == CaptureMode::Layers) out.document = ReadPsd(std::filesystem::path(copy->path), false, out.message);
	else if (copy) Decode(copy->path, out, stop, id.empty() ? PixelLayout::Separate : PixelLayout::Interleaved);
	if (selection) {
		if (out.title.empty() || (out.title.front() != L'0' && out.title.front() != L'1')) throw Failure{Problem::Script};
		if (out.title.front() == L'1') {
			Decode(selection->path, out, stop, PixelLayout::Selection);
			if (std::none_of(out.selection.begin(), out.selection.end(), [](uint8_t v) { return v != 0; }))
				throw Failure{Problem::NoSelection};
		}
		out.title.erase(0, 1);
	}
	return out;
}

Transfer Exchange(std::wstring const& input, CaptureMode mode, std::shared_ptr<std::atomic_bool> const& stop) {
	Apartment apartment;
	auto app = Connect();
	if (input.empty()) return Capture(app.Get(), mode, *stop);
	Transfer out;
	CoAllowSetForegroundWindow(app.Get(), nullptr);
	out.title = RunScript(app.Get(), OpenScript(input), *stop);
	return out;
}

wxString Describe(Failure const& failure) {
	wxString message;
	switch (failure.problem) {
	case Problem::Connection:
		message = _("Cannot connect to Adobe Photoshop. Install the desktop app or start it once, then try again.");
		break;
	case Problem::Script:
		message = _("Photoshop could not complete the request. Close any open Photoshop dialogs and try again.");
		break;
	case Problem::Tool:
		message = _("Photoshop could not run this command. You can continue editing the open copy in Photoshop.");
		break;
	case Problem::NoDocument: return _("Open a document in Photoshop first.");
	case Problem::Closed: return _("The Photoshop document for this edit was closed. Start a new edit to try again.");
	case Problem::Size: return _("The Photoshop document exceeds the 8192 pixel limit for width or height.");
	case Problem::NoSelection: return _("Make a selection in the Photoshop document, then try again.");
	case Problem::SelectionSize: return _("To import just the selection, the Photoshop canvas must match the editor's canvas size.");
	case Problem::TemporaryFile: message = _("Could not create a temporary file for Photoshop."); break;
	case Problem::Image: message = _("Could not read the PNG returned by Photoshop."); break;
	case Problem::Source: return _("Cannot read the Photoshop source. The PSD copy must be 512 MiB or smaller.");
	case Problem::Cancelled: return {};
	}
	if (!failure.detail.empty()) message += "\n\n" + wxString(failure.detail).Left(1200);
	else if (FAILED(failure.hr)) message += wxString::Format(" (0x%08lX)", static_cast<unsigned long>(failure.hr));
	return message;
}

// A blocked automation call can outlive the progress dialog. The detached
// worker owns all COM and file resources, and never touches a wx object.
bool Run(wxWindow *parent, std::wstring const& path, Transfer& transfer, CaptureMode mode = CaptureMode::Composite) {
	try {
		auto stop = std::make_shared<std::atomic_bool>(false);
		std::packaged_task<Transfer()> task([path, mode, stop] { return Exchange(path, mode, stop); });
		auto result = task.get_future();
		wxProgressDialog progress("Adobe Photoshop", path.empty() ? _("Reading the active Photoshop document...")
			: _("Opening the document in Photoshop..."), 100, parent, wxPD_APP_MODAL | wxPD_AUTO_HIDE | wxPD_CAN_ABORT);
		std::thread(std::move(task)).detach();
		while (result.wait_for(40ms) != std::future_status::ready) {
			if (!progress.Pulse()) {
				*stop = true;
				return false;
			}
		}
		transfer = result.get();
		return true;
	}
	catch (Failure const& failure) {
		auto message = Describe(failure);
		if (!message.empty()) Report(parent, message);
	}
	catch (std::exception const&) {
		Report(parent, _("Not enough resources to exchange the document with Photoshop."));
	}
	return false;
}

// Document IDs are unique only for the lifetime of one Photoshop process.
// Keep the original COM proxy in the same apartment for all three commands.
// A restart must fail the request instead of looking up a reused ID.
class EditSession {
	HANDLE request;
	std::atomic_bool stop{false};
	std::wstring id;

	void Start(IDispatch *app, std::wstring const& name, bool embedded, PhotoshopTool const *tool) {
		TransferFile input(true);
		std::string warning;
		std::wstring channel;
		if (embedded) {
			auto const& source = document.photoshop_source;
			if (!source || source->size() < 26 || source->size() > kMaxPhotoshopSourceBytes ||
				std::memcmp(source->data(), "8BPS\0\1", 6)) throw Failure{Problem::Source};
			std::ofstream file(std::filesystem::path(input.path), std::ios::binary);
			file.write(reinterpret_cast<char const *>(source->data()), source->size());
			file.close();
			if (!file) throw Failure{Problem::TemporaryFile};
		}
		else {
			// Photoshop doesn't store a live selection in a PSD. Send one
			// extra alpha channel for this edit only, including feathered edges.
			if (document.selection.active && (!tool || (tool->kind != PhotoshopTool::Mask && tool->kind != PhotoshopTool::Select))) {
				auto& key = input.selection_name;
				while (document.saved_selections.contains(key)) key += "_";
				channel = boost::locale::conv::utf_to_utf<wchar_t>(key);
				auto mask = std::make_shared<SelectionMask>();
				mask->width = document.width;
				mask->height = document.height;
				mask->alpha = document.selection.alpha;
				document.saved_selections.emplace(key, std::move(mask));
			}
			if (!WritePsd(std::filesystem::path(input.path), document, warning)) {
				message = std::move(warning);
				throw Failure{Problem::TemporaryFile};
			}
			if (!channel.empty()) document.saved_selections.erase(input.selection_name);
		}
		CoAllowSetForegroundWindow(app, nullptr);
		auto result = RunScript(app, EditScript(input.path, name, channel), stop);
		auto separator = result.find(L':');
		if (!separator || separator == std::wstring::npos) throw Failure{Problem::Script};
		id = result.substr(0, separator);
		title = result.substr(separator + 1);
		message = std::move(warning);
	}

	void Import(Transfer result, bool selection_only, std::string const& previous_layers) {
		if (selection_only) {
			if (static_cast<int>(result.width) != document.width || static_cast<int>(result.height) != document.height)
				throw Failure{Problem::SelectionSize};
			if (document.selection.alpha == result.selection) return;
		}
		else {
			// UpdateFromComposite clears the old selection. Record the new
			// one in the same undo step as the image and embedded source.
			auto preview = std::exchange(document.previewing_filter, true);
			bool updated = document.UpdateFromComposite(boost::locale::conv::utf_to_utf<char>(result.title),
				static_cast<int>(result.width), static_cast<int>(result.height),
				std::move(result.rgba), previous_layers, std::move(result.source));
			document.previewing_filter = preview;
			if (!updated) throw Failure{Problem::Size};
		}
		if (!result.selection.empty()) {
			document.selection.alpha = std::move(result.selection);
			document.selection.UpdateActiveFlag();
		}
		document.PushHistory(selection_only ? "Load Selection" : "Update from Photoshop");
	}

public:
	// State hands ownership of title, message and failure between the worker
	// and the dialog. The dialog only takes the staged document on success.
	enum class State { Opening, RunningTool, Ready, Focusing, Fetching, FetchingSelection, Complete, Failed };
	std::atomic<State> state{State::Opening};
	Document document;
	std::wstring title;
	std::string message;
	std::optional<Failure> failure;

	explicit EditSession(Document const& doc) : document(doc) {
		request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!request) throw Failure{Problem::Connection, HRESULT_FROM_WIN32(GetLastError())};
	}
	~EditSession() { CloseHandle(request); }

	void Request(State command) {
		state = command;
		SetEvent(request);
	}

	void Cancel() {
		stop = true;
		SetEvent(request);
	}

	void Run(std::wstring const& name, bool embedded, std::string const& previous_layers, PhotoshopTool const *tool) {
		try {
			if (stop) return;
			Apartment apartment;
			auto app = Connect();
			if (stop) return;
			Start(app.Get(), name, embedded, tool);
			if (tool && !stop) {
				state = State::RunningTool;
				try {
					RunScript(app.Get(), ToolScript(id, *tool), stop);
				}
				catch (Failure& e) {
					if (e.problem != Problem::Script) throw;
					e.problem = Problem::Tool;
					failure = std::move(e);
				}
			}
			while (!stop) {
				state = State::Ready;
				DWORD index;
				Check(CoWaitForMultipleHandles(COWAIT_DEFAULT, INFINITE, 1, &request, &index), Problem::Connection);
				if (stop) return;
				auto command = state.load();
				failure.reset();
				try {
					if (command == State::Focusing) {
						CoAllowSetForegroundWindow(app.Get(), nullptr);
						title = RunScript(app.Get(), FocusScript(id), stop);
						continue;
					}
					bool selection_only = command == State::FetchingSelection;
					if (!selection_only && command != State::Fetching) throw Failure{Problem::Connection};
					auto result = Capture(app.Get(), selection_only ? CaptureMode::Selection : CaptureMode::WithSource, stop, id);
					if (stop) return;
					Import(std::move(result), selection_only, previous_layers);
					state = State::Complete;
					return;
				}
				catch (Failure& e) {
					// A busy dialog, oversized image or temporary save failure can
					// be corrected in Photoshop, then retried on this exact document.
					if (e.problem == Problem::Closed || e.problem == Problem::Connection ||
						e.hr == RPC_E_DISCONNECTED || e.hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE)) throw;
					failure = std::move(e);
				}
			}
		}
		catch (Failure& e) { failure = std::move(e); }
		catch (...) { failure.reset(); }
		state = State::Failed;
	}
};

bool EditDialog(wxWindow *parent, Document& doc, bool embedded, PhotoshopTool const *tool) {
	using State = EditSession::State;
	wxString heading = _("Edit in Photoshop");
	if (tool) heading += " - " + wxGetTranslation(tool->label);
	wxDialog dialog(parent, wxID_ANY, heading);
	dialog.SetBackgroundColour(kPanelBodyBg);
	dialog.SetForegroundColour(kTextPrimary);
	dialog.SetFont(EditorFont(&dialog, 13));
	ApplyDarkTitleBar(&dialog, kPanelHeaderBg);
	auto *root = new wxBoxSizer(wxVERTICAL);
	auto *body = new wxBoxSizer(wxVERTICAL);
	auto *buttons = new wxBoxSizer(wxHORIZONTAL);
	bool prefer_selection = tool && tool->SelectionOnly();
	auto *focus = new EditorButton(&dialog, wxID_ANY, _("Switch to Photoshop"), ButtonStyle::Outline, wxSize(-1, 28));
	auto *cancel = new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(80, 28));
	auto *fetch = new EditorButton(&dialog, wxID_ANY, _("Import Edits and Keep Source"),
		prefer_selection ? ButtonStyle::Outline : ButtonStyle::Primary, wxSize(-1, 28));
	auto *selection = new EditorButton(&dialog, wxID_ANY, _("Import Selection Only"),
		prefer_selection ? ButtonStyle::Primary : ButtonStyle::Outline, wxSize(-1, 28));
	auto *primary = prefer_selection ? selection : fetch;
	buttons->Add(focus);
	buttons->AddStretchSpacer();
	buttons->Add(cancel, 0, wxLEFT | wxRIGHT, dialog.FromDIP(8));
	buttons->Add(prefer_selection ? fetch : selection, 0, wxRIGHT, dialog.FromDIP(8));
	buttons->Add(primary);
	int width = (std::max)(buttons->CalcMin().x, dialog.FromDIP(452));
	auto *title = new wxStaticText(&dialog, wxID_ANY, _("Opening the document in Photoshop..."), wxDefaultPosition, wxSize(width, -1),
		wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END);
	title->SetFont(dialog.GetFont().Bold());
	title->SetForegroundColour(kTextPrimary);
	body->Add(title, 0, wxEXPAND | wxBOTTOM, dialog.FromDIP(8));
	auto *notes = new wxBoxSizer(wxVERTICAL);
	body->Add(notes, 0, wxEXPAND);
	auto label = [&](wxString const& text) {
		auto *line = new wxStaticText(&dialog, wxID_ANY, text);
		line->SetForegroundColour(kTextPrimary);
		line->Wrap(width);
		notes->Add(line, 0, wxEXPAND | wxBOTTOM, dialog.FromDIP(10));
	};
	if (prefer_selection)
		label(_("Keep the selection active in Photoshop to import it onto the current layers. To bring back layer edits or masks, import the full document."));
	else label(_("Use any Photoshop tool or plug-in. Keep this document open, then return here to import your edits."));
	body->AddSpacer(dialog.FromDIP(8));
	body->Add(buttons, 0, wxEXPAND);
	root->Add(body, 1, wxEXPAND | wxALL, dialog.FromDIP(18));
	dialog.SetSizerAndFit(root);
	dialog.CenterOnParent();

	auto session = std::make_shared<EditSession>(doc);
	wxTimer timer(&dialog);
	auto busy = [&](wxString const& text) {
		title->SetLabelText(text);
		focus->Disable();
		fetch->Disable();
		selection->Disable();
		timer.Start(50);
	};
	focus->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
		if (session->state != State::Ready) return;
		busy(_("Switching to Photoshop..."));
		session->Request(State::Focusing);
	});
	fetch->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
		if (session->state != State::Ready) return;
		busy(_("Importing edits from Photoshop..."));
		session->Request(State::Fetching);
	});
	selection->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
		if (session->state != State::Ready) return;
		busy(_("Importing the selection from Photoshop..."));
		session->Request(State::FetchingSelection);
	});
	dialog.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
		auto state = session->state.load();
		if (state == State::RunningTool) {
			title->SetLabelText(_("Complete the command in Photoshop..."));
			return;
		}
		if (state != State::Ready && state != State::Failed && state != State::Complete) return;
		timer.Stop();
		if (state == State::Failed) {
			auto text = session->failure ? Describe(*session->failure) : _("Not enough resources to exchange the document with Photoshop.");
			if (!session->message.empty()) text = wxGetTranslation(to_wx(session->message));
			if (!text.empty()) Report(&dialog, text);
			dialog.EndModal(wxID_CANCEL);
		}
		else if (state == State::Complete) dialog.EndModal(wxID_OK);
		else {
			if (session->failure) {
				auto text = Describe(*session->failure);
				if (tool && session->failure->problem == Problem::Tool) text = wxGetTranslation(tool->label) + "\n\n" + text;
				Report(&dialog, text);
			}
			if (!session->message.empty()) {
				label(wxGetTranslation(to_wx(session->message)));
				session->message.clear();
				dialog.Fit();
			}
			title->SetLabelText(wxString(session->title));
			focus->Enable();
			fetch->Enable();
			selection->Enable();
			primary->SetDefault();
		}
	}, timer.GetId());
	auto name = to_wx(doc.name);
	for (auto ch : wxFileName::GetForbiddenChars(wxPATH_DOS)) name.Replace(wxString(ch), "_");
	name = name.Left(120) + " - Aegisub";
	busy(_("Opening the document in Photoshop..."));
	BOOST_SCOPE_EXIT_ALL(&) { session->Cancel(); };
	std::thread(&EditSession::Run, session, name.ToStdWstring(), embedded, from_wx(_("Before Photoshop")), tool).detach();
	int choice = dialog.ShowModal();
	timer.Stop();
	if (choice != wxID_OK || session->state != State::Complete) return false;
	doc = std::move(session->document);
	return true;
}
#endif

} // namespace

void AppendPhotoshopTools(wxMenu& menu, Document const *doc) {
#ifdef __WXMSW__
	auto layer = doc ? doc->ActiveLayer() : nullptr;
	bool enabled = layer && !layer->is_reference && !layer->is_group && !layer->IsEmpty() &&
		!layer->IsParametric() && doc->IsLayerVisibleInHierarchy(doc->active_layer);
	for (size_t i = 0; i < std::size(tools); ++i) {
		auto const& tool = tools[i];
		if ((i && tools[i-1].kind == PhotoshopTool::Filter && tool.kind != PhotoshopTool::Filter) || tool.kind == PhotoshopTool::Fill)
			menu.AppendSeparator();
		bool allowed = enabled && (tool.SelectionOnly() || !layer->IsLockedForPaint());
		if (allowed && tool.kind == PhotoshopTool::Fill) allowed = doc->selection.active;
		if (allowed && tool.kind == PhotoshopTool::Mask) allowed = !layer->has_mask;
		menu.Append(first_tool + static_cast<int>(i), wxGetTranslation(tool.label) + "...")->Enable(allowed);
	}
#else
	(void)menu;
	(void)doc;
#endif
}

bool IsPhotoshopTool(int id) {
#ifdef __WXMSW__
	return id >= first_tool && id < first_tool + static_cast<int>(std::size(tools));
#else
	(void)id;
	return false;
#endif
}

bool EditInPhotoshop(wxWindow *parent, Document& doc, bool use_embedded_source,
	std::function<void()> const& refresh, int command) {
#ifdef __WXMSW__
	if (command && !IsPhotoshopTool(command)) return false;
	auto tool = command ? &tools[command - first_tool] : nullptr;
	try {
		if (!EditDialog(parent, doc, use_embedded_source, tool)) return false;
	}
	catch (Failure const& failure) {
		Report(parent, Describe(failure));
		return false;
	}
	catch (std::exception const&) {
		Report(parent, _("Not enough resources to exchange the document with Photoshop."));
		return false;
	}
	if (refresh) refresh();
	return true;
#else
	(void)doc;
	(void)use_embedded_source;
	(void)refresh;
	(void)command;
	Report(parent, _("Direct Photoshop exchange is available on Windows. Use a PSD file to exchange layers."));
	return false;
#endif
}

bool OpenInPhotoshop(wxWindow *parent, wxString const& input_psd) {
#ifdef __WXMSW__
	wxFileName file(input_psd);
	if (input_psd.empty() || !file.MakeAbsolute() || file.GetExt().CmpNoCase("psd") || !file.FileExists()) {
		Report(parent, _("The PSD file could not be found."));
		return false;
	}
	Transfer transfer;
	return Run(parent, file.GetFullPath().ToStdWstring(), transfer);
#else
	(void)input_psd;
	Report(parent, _("Direct Photoshop exchange is available on Windows. Use a PSD file to exchange layers."));
	return false;
#endif
}

std::optional<Document> CapturePhotoshopLayers(wxWindow *parent) {
#ifdef __WXMSW__
	Transfer transfer;
	if (!Run(parent, {}, transfer, CaptureMode::Layers)) return {};
	if (!transfer.message.empty()) Report(parent, wxGetTranslation(to_wx(transfer.message)));
	if (transfer.document) {
		transfer.document->name = from_wx(wxFileName(wxString(transfer.title)).GetName());
		transfer.document->source_path.clear();
	}
	return std::move(transfer.document);
#else
	Report(parent, _("Direct Photoshop exchange is available on Windows. Use a PSD file to exchange layers."));
	return {};
#endif
}

wxImage CapturePhotoshop(wxWindow *parent, wxString& title, PhotoshopSource *source) {
	title.clear();
#ifdef __WXMSW__
	Transfer transfer;
	if (Run(parent, {}, transfer, source ? CaptureMode::WithSource : CaptureMode::Composite)) {
		if (source) *source = std::move(transfer.source);
		title = wxString(transfer.title);
		wxImage image(transfer.width, transfer.height, transfer.rgb.get(), transfer.alpha.get());
		transfer.rgb.release();
		transfer.alpha.release();
		return image;
	}
#else
	(void)source;
	Report(parent, _("Direct Photoshop exchange is available on Windows. Use a PSD file to exchange layers."));
#endif
	return {};
}

} // namespace image_editor::ui
