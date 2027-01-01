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

/// @file video_provider_bestsource.cpp
/// @brief BestSource-based video provider
/// @ingroup video_input bestsource
///

#ifdef WITH_BESTSOURCE
#include "include/aegisub/video_provider.h"

#include "bestsource_common.h"

#include "videosource.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/mathematics.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include "options.h"
#include "compat.h"
#include "video_frame.h"
namespace agi { class BackgroundRunner; }

#include <libaegisub/fs.h>
#include <libaegisub/path.h>
#include <libaegisub/dispatch.h>
#include <algorithm>
#include <limits>
#include <wx/msgdlg.h>
#include <libaegisub/background_runner.h>
#include <libaegisub/log.h>
#include <libaegisub/format.h>
#include <libaegisub/scoped_ptr.h>

namespace ycbcr = agi::ycbcr;

namespace {

/// @class BSVideoProvider
/// @brief Implements video loading through BestSource.
class BSVideoProvider final : public VideoProvider {
	std::map<std::string, std::string> bsopts;
	bool apply_rff;

	std::unique_ptr<BestVideoSource> bs;
	BSVideoProperties properties;

	std::vector<int> Keyframes;
	agi::vfr::Framerate Timecodes;
	AVPixelFormat pixfmt;
	ycbcr::Header matrix{ycbcr::header_none{}};
	ycbcr::header_colorspace source_colorspace;
	bool hdr = false;
	bool has_audio = false;

	bool is_linear = false;
	bool interactive;

	agi::scoped_holder<SwsContext *> sws_context;

public:
	BSVideoProvider(agi::fs::path const& filename, ycbcr::Header colormatrix, agi::BackgroundRunner *br, int& track);

	void GetFrame(int n, VideoFrame &out) override;

	void SetColorSpace(ycbcr::Header value) override { matrix = value; }

	int GetFrameCount() const override { return static_cast<int>(apply_rff ? properties.NumRFFFrames : properties.NumFrames); }

	int GetWidth() const override { return properties.Width; };
	int GetHeight() const override { return properties.Height; };
	double GetDAR() const override {
		if (properties.SAR.Num <= 0 || properties.SAR.Den <= 0) return 0;
		return double(properties.Width) * properties.SAR.Num / (double(properties.Height) * properties.SAR.Den);
	}

	agi::vfr::Framerate GetFPS() const override { return Timecodes; };
	ycbcr::header_colorspace GetColorSpace() const override {
		auto cs = source_colorspace;
		matrix.override_colorspace(cs.matrix, cs.range, properties.Width, properties.Height);
		return cs;
	}
	ycbcr::header_colorspace GetRealColorSpace() const override { return source_colorspace; }
	bool IsHDRorWCG() const override { return hdr; }
	std::vector<int> GetKeyFrames() const override { return Keyframes; };
	std::string GetDecoderName() const override { return "BestSource"; };
	bool WantsCaching() const override { return false; };
	bool HasAudio() const override { return has_audio; };
};

BSVideoProvider::BSVideoProvider(agi::fs::path const& filename, ycbcr::Header colormatrix, agi::BackgroundRunner *br, int& track) try
: apply_rff(OPT_GET("Provider/Video/BestSource/Apply RFF")->GetBool())
, interactive(br->IsInteractive())
, sws_context(nullptr, sws_freeContext)
{
	if (interactive) provider_bs::CleanBSCache();

	auto tracks = provider_bs::ListTracks(filename);
	has_audio = std::ranges::any_of(tracks, [](auto const& item) { return item.kind == "audio"; });
	track = media::SelectTrack(tracks, "video", track, interactive);
	if (track < 0)
		throw VideoNotSupported("no video tracks found");

	auto cache = interactive ? provider_bs::GetCacheFile(filename) : agi::fs::path{};
	auto threads = OPT_GET("Provider/Video/BestSource/Threads")->GetInt();
	provider_bs::Index(br, from_wx(_("Decoding the full track to ensure perfect frame accuracy. This will take a while!")), [&](auto const& progress) {
		bs = std::make_unique<BestVideoSource>(filename, "", 0, track, 0,
		                                       threads, interactive ? bcmAutoAbsolutePath : bcmDisable, cache, &bsopts, progress);
	});

	if (bs->GetFormatSets().size() != 1)
		throw VideoOpenError("Variable video format");
	bs->SelectFormatSet(0);
	bs->SetMaxCacheSize(OPT_GET("Provider/Video/BestSource/Max Cache Size")->GetInt() << 20);
	bs->SetSeekPreRoll(OPT_GET("Provider/Video/BestSource/Seek Preroll")->GetInt());

	properties = bs->GetVideoProperties();

	apply_rff = apply_rff && properties.NumRFFFrames > 0 && properties.NumRFFFrames != properties.NumFrames;
	if (properties.NumFrames <= 0 || properties.NumFrames > std::numeric_limits<int>::max() ||
	    (apply_rff && properties.NumRFFFrames > std::numeric_limits<int>::max()))
		throw VideoOpenError("Invalid BestSource frame count");

	std::vector<int> timecodes;
	timecodes.reserve(properties.NumFrames);
	br->Run([&](agi::ProgressSink *ps) {
		ps->SetTitle(from_wx(_("Scanning")));
		ps->SetMessage(from_wx(_("Reading timecodes and frame/sample data")));
		int64_t fields = 0;
		for (int n = 0; n < properties.NumFrames; ++n) {
			const auto& info = bs->GetFrameInfo(n);
			if (info.KeyFrame)
				Keyframes.push_back(apply_rff ? static_cast<int>(fields / 2) : n);
			fields += 2 + info.RepeatPict;

			if (!apply_rff && info.PTS != AV_NOPTS_VALUE && properties.TimeBase.Den)
				timecodes.push_back(av_rescale_q(info.PTS, {properties.TimeBase.Num, properties.TimeBase.Den}, {1, 1000}));
			if (n % 256 == 0) {
				if (ps->IsCancelled()) return;
				ps->SetProgress(n, properties.NumFrames);
			}
		}
	});
	if (std::ssize(timecodes) == properties.NumFrames && timecodes.size() >= 2 && timecodes.front() != timecodes.back())
		Timecodes = agi::vfr::Framerate(std::move(timecodes));
	else if (properties.FPS.Num > 0 && properties.FPS.Den > 0)
		Timecodes = agi::vfr::Framerate(properties.FPS.Num, properties.FPS.Den);
	else
		Timecodes = 25.0;

	// Decode the first frame to get the color space and pixel format
	std::unique_ptr<BestVideoFrame> frame(bs->GetFrame(0));
	if (!frame) throw VideoOpenError("Could not decode the first frame");
	auto avframe = frame->GetAVFrame();
	if (avframe->width <= 0 || avframe->height <= 0 || avframe->width > std::numeric_limits<int>::max() / 4 ||
	    avframe->width != properties.Width || avframe->height != properties.Height)
		throw VideoOpenError("Invalid BestSource frame dimensions");
	source_colorspace = {static_cast<agi::ycbcr_matrix>(avframe->colorspace), static_cast<agi::ycbcr_range>(avframe->color_range)};
	hdr = avframe->color_trc == AVCOL_TRC_SMPTE2084 || avframe->color_trc == AVCOL_TRC_ARIB_STD_B67 ||
	      avframe->color_primaries == AVCOL_PRI_BT2020 || avframe->color_primaries == AVCOL_PRI_SMPTE431 ||
	      avframe->color_primaries == AVCOL_PRI_SMPTE432 || frame->DolbyVisionRPUSize;
	pixfmt = (AVPixelFormat) avframe->format;

	sws_context = sws_getContext(
			properties.Width, properties.Height, pixfmt,
			properties.Width, properties.Height, AV_PIX_FMT_BGR0,
			SWS_FULL_CHR_H_INT | SWS_FULL_CHR_H_INP | SWS_ACCURATE_RND | SWS_BICUBIC, nullptr, nullptr, nullptr);

	if (sws_context == nullptr) {
		throw VideoOpenError("Cannot convert frame to RGB!");
	}

	SetColorSpace(colormatrix);
}
catch (std::exception const& err) {
	throw VideoOpenError(agi::format("Failed to create BestVideoSource: %s", err.what()));
}

void BSVideoProvider::GetFrame(int n, VideoFrame &out) try {
	n = std::clamp(n, 0, GetFrameCount() - 1);
	std::unique_ptr<BestVideoFrame> bsframe(apply_rff ? bs->GetFrameWithRFF(n) : bs->GetFrame(n));
	if (bsframe == nullptr) {
		throw VideoDecodeError("Couldn't read frame!");
	}

	if (interactive && !is_linear && bs->GetLinearDecodingState()) {
		agi::dispatch::Main().Async([] {
			wxMessageBox(_("BestSource had to fall back to linear decoding. Seeking through the video will be very slow now. You may want to try a different video provider, but note that those are not guaranteed to be frame-exact."), _("Warning"), wxOK | wxICON_WARNING | wxCENTER);
		});

		is_linear = true;
	}

	const AVFrame *frame = bsframe->GetAVFrame();

	auto cs = static_cast<agi::ycbcr_matrix>(frame->colorspace);
	auto cr = static_cast<agi::ycbcr_range>(frame->color_range);
	matrix.override_colorspace(cs, cr, properties.Width, properties.Height);
	const int *coefficients = sws_getCoefficients(static_cast<int>(cs));

	if (frame->format != pixfmt || frame->width != properties.Width || frame->height != properties.Height)
		throw VideoDecodeError("Video has variable format!");

	sws_setColorspaceDetails(sws_context,
		coefficients, cr == agi::ycbcr_range::JPEG,
		coefficients, cr == agi::ycbcr_range::JPEG,
		0, 1 << 16, 1 << 16);

	out.data.resize(size_t(frame->width) * frame->height * 4);
	uint8_t *data[4] = {out.data.data()};
	int stride[4] = {frame->width * 4};
	if (sws_scale(sws_context, frame->data, frame->linesize, 0, frame->height, data, stride) != frame->height)
		throw VideoDecodeError("Failed to convert frame to RGB");

	out.width = frame->width;
	out.height = frame->height;
	out.pitch = stride[0];
	out.flipped = false;
}
catch (BestSourceException const& err) {
	throw VideoDecodeError(err.what());
}

}

std::unique_ptr<VideoProvider> CreateBSVideoProvider(agi::fs::path const& path, ycbcr::Header colormatrix, agi::BackgroundRunner *br, int& track) {
	return std::make_unique<BSVideoProvider>(path, colormatrix, br, track);
}

#endif /* WITH_BESTSOURCE */
