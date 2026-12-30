// Copyright (c) 2022, arch1t3cht <arch1t3cht@gmail.com>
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

#ifdef WITH_VAPOURSYNTH
#include "include/aegisub/video_provider.h"

#include "compat.h"
#include "options.h"
#include "video_frame.h"

#include <libaegisub/access.h>
#include <libaegisub/background_runner.h>
#include <libaegisub/format.h>
#include <libaegisub/keyframe.h>
#include <libaegisub/log.h>
#include <libaegisub/path.h>
#include <libaegisub/scoped_ptr.h>

#include <algorithm>
#include <exception>
#include <mutex>
#include <wx/translation.h>

#include "vapoursynth_wrap.h"
#include "vapoursynth_common.h"
#include "VSScript4.h"
#include "VSHelper4.h"
#include "VSConstants4.h"

static const char *kf_key = "__aegi_keyframes";
static const char *tc_key = "__aegi_timecodes";
static const char *audio_key = "__aegi_hasaudio";

namespace ycbcr = agi::ycbcr;

namespace {
class VapourSynthVideoProvider: public VideoProvider {
	VapourSynthWrapper vs;
	agi::scoped_holder<VSScript *> script;
	agi::scoped_holder<VSNode *> source_node;
	agi::scoped_holder<VSNode *> prepared_node;
	const VSVideoInfo *vi = nullptr;

	double dar = 0;
	agi::vfr::Framerate fps;
	std::vector<int> keyframes;
	ycbcr::header_colorspace source_colorspace = ycbcr::header_colorspace::unspecified();
	ycbcr::header_colorspace colorspace = ycbcr::header_colorspace::unspecified();
	ycbcr::Header applied_matrix{ycbcr::header_none{}};
	bool hdr = false;
	bool has_audio = false;

	agi::scoped_holder<const VSFrame *, void (*)(const VSFrame *) noexcept> GetVSFrame(VSNode *node, int n);

public:
	VapourSynthVideoProvider(agi::fs::path const& filename, ycbcr::Header colormatrix, agi::BackgroundRunner *br);

	void GetFrame(int n, VideoFrame &frame) override;

	void SetColorSpace(ycbcr::Header matrix) override;

	int GetFrameCount() const override             { return vi->numFrames; }
	agi::vfr::Framerate GetFPS() const override    { return fps; }
	int GetWidth() const override                  { return vi->width; }
	int GetHeight() const override                 { return vi->height; }
	double GetDAR() const override                 { return dar; }
	std::vector<int> GetKeyFrames() const override { return keyframes; }
	ycbcr::header_colorspace GetColorSpace() const override     { return colorspace; }
	ycbcr::header_colorspace GetRealColorSpace() const override { return source_colorspace; }
	bool IsHDRorWCG() const override { return hdr; }
	bool HasAudio() const override                 { return has_audio; }
	bool WantsCaching() const override             { return true; }
	std::string GetDecoderName() const override    { return "VapourSynth"; }
};

VapourSynthVideoProvider::VapourSynthVideoProvider(agi::fs::path const& filename, ycbcr::Header colormatrix, agi::BackgroundRunner *br) try
: vs()
, script(nullptr, vs.GetScriptAPI()->freeScript)
, source_node(nullptr, vs.GetAPI()->freeNode)
, prepared_node(nullptr, vs.GetAPI()->freeNode) {
	std::lock_guard<std::mutex> lock(vs.GetMutex());

	agi::acs::CheckFileRead(filename);
	VSCleanCache();

	int err1 = 0, err2 = 0;
	// createScript takes ownership of the core so no need for a scoped_holder here
	VSCore *core = vs.GetAPI()->createCore(OPT_GET("Provider/VapourSynth/Autoload User Plugins")->GetBool() ? 0 : VSCoreCreationFlags::ccfDisableAutoLoading);
	if (core == nullptr) {
		throw VapourSynthError("Error creating core");
	}
	script = vs.GetScriptAPI()->createScript(core);
	if (script == nullptr) {
		throw VapourSynthError("Error creating script API");
	}
	vs.GetScriptAPI()->evalSetWorkingDir(script, 1);
	std::exception_ptr script_error;
	br->Run([&](agi::ProgressSink *ps) {
		ps->SetTitle(from_wx(_("Executing VapourSynth Script")));
		ps->SetMessage("");
		ps->SetIndeterminate();

		VSLogHandle *logger = vs.GetAPI()->addLogHandler(VSLogToProgressSink, nullptr, ps, core);
		try {
			err1 = OpenScriptOrVideo(vs.GetAPI(), vs.GetScriptAPI(), script, filename, OPT_GET("Provider/Video/VapourSynth/Default Script")->GetString());
		}
		catch (...) {
			script_error = std::current_exception();
		}
		vs.GetAPI()->removeLogHandler(logger, core);
	});
	if (script_error) std::rethrow_exception(script_error);
	if (err1) {
		std::string msg = agi::format("Error executing VapourSynth script: %s", vs.GetScriptAPI()->getError(script));
		throw VapourSynthError(msg);
	}
	source_node = vs.GetScriptAPI()->getOutputNode(script, 0);
	if (source_node == nullptr)
		throw VapourSynthError("No output node set");

	if (vs.GetAPI()->getNodeType(source_node) != mtVideo) {
		throw VapourSynthError("Output node isn't a video node");
	}
	vi = vs.GetAPI()->getVideoInfo(source_node);
	if (vi == nullptr)
		throw VapourSynthError("Couldn't get video info");
	if (!vsh::isConstantVideoFormat(vi))
		throw VapourSynthError("Video doesn't have constant format");

	if (vi->fpsNum > 0 && vi->fpsDen > 0)
		fps = agi::vfr::Framerate(vi->fpsNum, vi->fpsDen);
	else
		fps = 25.0;

	// Get timecodes and/or keyframes if provided
	agi::scoped_holder<VSMap *> clipinfo(vs.GetAPI()->createMap(), vs.GetAPI()->freeMap);
	if (clipinfo == nullptr)
		throw VapourSynthError("Couldn't create map");
	vs.GetScriptAPI()->getVariable(script, kf_key, clipinfo);
	vs.GetScriptAPI()->getVariable(script, tc_key, clipinfo);
	vs.GetScriptAPI()->getVariable(script, audio_key, clipinfo);

	int numkf = vs.GetAPI()->mapNumElements(clipinfo, kf_key);
	int numtc = vs.GetAPI()->mapNumElements(clipinfo, tc_key);

	int64_t audio = vs.GetAPI()->mapGetInt(clipinfo, audio_key, 0, &err1);
	if (!err1)
		has_audio = bool(audio);

	if (numkf > 0) {
		const int64_t *kfs = vs.GetAPI()->mapGetIntArray(clipinfo, kf_key, &err1);
		const char *kfs_path = vs.GetAPI()->mapGetData(clipinfo, kf_key, 0, &err2);
		if (err1 && err2)
			throw VapourSynthError("Error getting keyframes from returned VSMap");

		if (!err1) {
			keyframes.reserve(numkf);
			for (int i = 0; i < numkf; i++)
				keyframes.push_back(int(kfs[i]));
		} else {
			int kfs_path_size = vs.GetAPI()->mapGetDataSize(clipinfo, kf_key, 0, &err1);
			if (err1)
				throw VapourSynthError("Error getting size of keyframes path");

			try {
				keyframes = agi::keyframe::Load(config::path->Decode(std::string(kfs_path, size_t(kfs_path_size))));
			} catch (agi::Exception const& e) {
				LOG_E("vapoursynth/video/keyframes") << "Failed to open keyframes file specified by script: " << e.GetMessage();
			}
		}
	}

	if (numtc != -1 && vi->numFrames > 1) {
		const int64_t *tcs = vs.GetAPI()->mapGetIntArray(clipinfo, tc_key, &err1);
		const char *tcs_path = vs.GetAPI()->mapGetData(clipinfo, tc_key, 0, &err2);
		if (err1 && err2)
			throw VapourSynthError("Error getting timecodes from returned map");

		if (!err1) {
			if (numtc != vi->numFrames)
				throw VapourSynthError("Number of returned timecodes does not match number of frames");

			std::vector<int> timecodes;
			timecodes.reserve(numtc);
			for (int i = 0; i < numtc; i++)
				timecodes.push_back(int(tcs[i]));

			fps = agi::vfr::Framerate(timecodes);
		} else {
			int tcs_path_size = vs.GetAPI()->mapGetDataSize(clipinfo, tc_key, 0, &err1);
			if (err1)
				throw VapourSynthError("Error getting size of keyframes path");

			try {
				fps = agi::vfr::Framerate(config::path->Decode(std::string(tcs_path, size_t(tcs_path_size))));
			} catch (agi::Exception const& e) {
				// Throw an error here unlike with keyframes since the timecodes not being loaded might not be immediately noticeable
				throw VapourSynthError("Failed to open timecodes file specified by script: " + e.GetMessage());
			}
		}
	}

	// Find the first frame Of the video to get some info
	auto frame = GetVSFrame(source_node, 0);

	const VSMap *props = vs.GetAPI()->getFramePropertiesRO(frame);
	if (props == nullptr)
		throw VapourSynthError("Couldn't get frame properties");
	int64_t sarn = vs.GetAPI()->mapGetInt(props, "_SARNum", 0, &err1);
	int64_t sard = vs.GetAPI()->mapGetInt(props, "_SARDen", 0, &err2);
	if (!err1 && !err2 && sarn > 0 && sard > 0) {
		dar = (double(vi->width) * sarn) / (double(vi->height) * sard);
	}

	if (vi->format.colorFamily == cfRGB)
		source_colorspace = {agi::ycbcr_matrix::RGB, agi::ycbcr_range::JPEG};
	else {
		auto range = vs.GetAPI()->mapGetInt(props, "_ColorRange", 0, &err1);
		if (!err1 && (range == VSC_RANGE_FULL || range == VSC_RANGE_LIMITED))
			source_colorspace.range = range == VSC_RANGE_FULL ? agi::ycbcr_range::JPEG : agi::ycbcr_range::MPEG;
		auto matrix = vs.GetAPI()->mapGetInt(props, "_Matrix", 0, &err2);
		if (!err2) source_colorspace.matrix = static_cast<agi::ycbcr_matrix>(matrix);
	}
	auto transfer = vs.GetAPI()->mapGetInt(props, "_Transfer", 0, &err1);
	auto primaries = vs.GetAPI()->mapGetInt(props, "_Primaries", 0, &err2);
	hdr = transfer == VSC_TRANSFER_ST2084 || transfer == VSC_TRANSFER_ARIB_B67 ||
	      primaries == VSC_PRIMARIES_BT2020 || primaries == VSC_PRIMARIES_ST431_2 || primaries == VSC_PRIMARIES_ST432_1;

	SetColorSpace(colormatrix);
}
catch (VapourSynthError const& err) {
	throw VideoOpenError(err.GetMessage());
}

void VapourSynthVideoProvider::SetColorSpace(ycbcr::Header matrix) try {
	if (applied_matrix == matrix && prepared_node != nullptr) return;
	auto cs = source_colorspace;
	if (vi->format.colorFamily == cfYUV)
		matrix.override_colorspace(cs.matrix, cs.range, vi->width, vi->height);
	if (vi->format.colorFamily != cfRGB || vi->format.bitsPerSample != 8) {
		agi::scoped_holder<VSNode *> intermediary(vs.GetAPI()->addNodeRef(source_node), vs.GetAPI()->freeNode);

		if (vi->format.colorFamily == cfYUV && std::holds_alternative<ycbcr::header_colorspace>(matrix.to_effective())) {
			// Override the _Matrix and _Range frame props to force the color space
			VSPlugin *std = vs.GetAPI()->getPluginByID(VSH_STD_PLUGIN_ID, vs.GetScriptAPI()->getCore(script));
			if (std == nullptr)
				throw VapourSynthError("Couldn't find std plugin");

			agi::scoped_holder<VSMap *> args(vs.GetAPI()->createMap(), vs.GetAPI()->freeMap);
			if (args == nullptr)
				throw VapourSynthError("Failed to create argument map");

			vs.GetAPI()->mapSetNode(args, "clip", source_node, maAppend);
			vs.GetAPI()->mapSetInt(args, "_Matrix", static_cast<int>(cs.matrix), maAppend);
			vs.GetAPI()->mapSetInt(args, "_ColorRange", cs.range == agi::ycbcr_range::JPEG ? VSC_RANGE_FULL : VSC_RANGE_LIMITED, maAppend);

			agi::scoped_holder result(vs.GetAPI()->invoke(std, "SetFrameProps", args), vs.GetAPI()->freeMap);
			const char *error = vs.GetAPI()->mapGetError(result);
			if (error) {
				throw VideoOpenError(agi::format("Failed set color space frame props: %s", error));
			}
			int err;
			intermediary = vs.GetAPI()->mapGetNode(result, "clip", 0, &err);
			if (err) {
				throw VideoOpenError("Failed to get SetFrameProps output node");
			}
		}

		// Convert to RGB24 format
		VSPlugin *resize = vs.GetAPI()->getPluginByID(VSH_RESIZE_PLUGIN_ID, vs.GetScriptAPI()->getCore(script));
		if (resize == nullptr)
			throw VapourSynthError("Couldn't find resize plugin");

		agi::scoped_holder<VSMap *> args(vs.GetAPI()->createMap(), vs.GetAPI()->freeMap);
		if (args == nullptr)
			throw VapourSynthError("Failed to create argument map");

		vs.GetAPI()->mapSetNode(args, "clip", intermediary, maAppend);
		vs.GetAPI()->mapSetInt(args, "format", pfRGB24, maAppend);

		// Set defaults for the colorspace parameters.
		// If the video node has frame props (like if the video is tagged with
		// some color space), these will override these arguments.
		if (vi->format.colorFamily == cfYUV) {
			vs.GetAPI()->mapSetInt(args, "matrix_in", static_cast<int>(cs.matrix), maAppend);
			vs.GetAPI()->mapSetInt(args, "range_in", cs.range == agi::ycbcr_range::JPEG ? VSC_RANGE_FULL : VSC_RANGE_LIMITED, maAppend);
			vs.GetAPI()->mapSetInt(args, "chromaloc_in", VSC_CHROMA_LEFT, maAppend);
		}

		agi::scoped_holder result(vs.GetAPI()->invoke(resize, "Bicubic", args), vs.GetAPI()->freeMap);
		const char *error = vs.GetAPI()->mapGetError(result);
		if (error) {
			throw VideoOpenError(agi::format("Failed to convert to RGB24: %s", error));
		}
		int err;
		agi::scoped_holder next(vs.GetAPI()->mapGetNode(result, "clip", 0, &err), vs.GetAPI()->freeNode);
		if (err) {
			throw VideoOpenError("Failed to get resize output node");
		}

		// Finally, try to get the first frame again, so if the filter does crash, it happens before loading finishes
		GetVSFrame(next, 0);
		prepared_node = vs.GetAPI()->addNodeRef(next);
	} else {
		prepared_node = vs.GetAPI()->addNodeRef(source_node);
	}
	colorspace = cs;
	applied_matrix = matrix;
}
catch (VapourSynthError const& err) {
	throw VideoOpenError(err.GetMessage());
}

agi::scoped_holder<const VSFrame *, void (*)(const VSFrame *) noexcept> VapourSynthVideoProvider::GetVSFrame(VSNode *node, int n) {
	char errorMsg[1024];
	const VSFrame *frame = vs.GetAPI()->getFrame(n, node, errorMsg, sizeof(errorMsg));
	if (frame == nullptr) {
		throw VapourSynthError(agi::format("Error getting frame: %s", errorMsg));
	}
	return agi::scoped_holder(frame, vs.GetAPI()->freeFrame);
}

void VapourSynthVideoProvider::GetFrame(int n, VideoFrame &out) try {
	n = std::clamp(n, 0, GetFrameCount() - 1);
	std::lock_guard<std::mutex> lock(vs.GetMutex());

	auto frame = GetVSFrame(prepared_node, n);

	const VSVideoFormat *format = vs.GetAPI()->getVideoFrameFormat(frame);
	if (format->colorFamily != cfRGB || format->numPlanes != 3 || format->bitsPerSample != 8 || format->subSamplingH != 0 || format->subSamplingW != 0) {
		throw VapourSynthError("Frame not in RGB24 format");
	}

	out.width = vs.GetAPI()->getFrameWidth(frame, 0);
	out.height = vs.GetAPI()->getFrameHeight(frame, 0);
	out.pitch = out.width * 4;
	out.flipped = false;

	out.data.resize(size_t(out.pitch) * out.height);

	for (int p = 0; p < format->numPlanes; p++) {
		ptrdiff_t stride = vs.GetAPI()->getStride(frame, p);
		const uint8_t *readPtr = vs.GetAPI()->getReadPtr(frame, p);
		uint8_t *writePtr = &out.data[2 - p];
		int rows = vs.GetAPI()->getFrameHeight(frame, p);
		int cols = vs.GetAPI()->getFrameWidth(frame, p);

		for (int row = 0; row < rows; row++) {
			const uint8_t *rowPtr = readPtr;
			uint8_t *rowWritePtr = writePtr;
			for (int col = 0; col < cols; col++) {
				*rowWritePtr = *rowPtr++;
				rowWritePtr += 4;
			}
			readPtr += stride;
			writePtr += out.pitch;
		}
	}
}
catch (VapourSynthError const& err) {
	throw VideoDecodeError(err.GetMessage());
}

}

std::unique_ptr<VideoProvider> CreateVapourSynthVideoProvider(agi::fs::path const& path, ycbcr::Header colormatrix, agi::BackgroundRunner *br) {
	return std::make_unique<VapourSynthVideoProvider>(path, colormatrix, br);
}
#endif // WITH_VAPOURSYNTH
