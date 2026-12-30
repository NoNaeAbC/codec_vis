#include "test_check.hpp"
#include "../codec_gui_x265.hpp"
#include "raw_image_conversion.hpp"
#include "image_probe.hpp"
#include <limits>
#include "raw_image_utils.hpp"

#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace codec_gui::gui {
namespace {

RawImage make_gray10_image() {
	RawImage image;
	image.width = 2;
	image.height = 1;
	image.format = PixelFormat::Gray10LE;
	image.planes[0].strideBytes = 4;
	image.planes[0].bytes = {
		0x00, 0x00,
		0xff, 0x03,
	};
	return image;
}

RawImage make_yuv420_neutral_image() {
	RawImage image;
	image.width = 2;
	image.height = 2;
	image.format = PixelFormat::YUV420P8;
	image.planes[0].strideBytes = 2;
	image.planes[1].strideBytes = 1;
	image.planes[2].strideBytes = 1;
	image.planes[0].bytes = {16, 235, 81, 145};
	image.planes[1].bytes = {128};
	image.planes[2].bytes = {128};
	return image;
}

RawImage make_gray14_image() {
	RawImage image;
	image.width = 3;
	image.height = 1;
	image.format = PixelFormat::Gray14LE;
	image.color.range = ColorRange::Full; // This fixture tests UNORM endpoint preservation.
	image.planes[0].strideBytes = 6;
	image.planes[0].bytes = {0x00, 0x00, 0x00, 0x20, 0xff, 0x3f};
	return image;
}

} // namespace
} // namespace codec_gui::gui

int main() {
	using namespace codec_gui;
	using namespace codec_gui::gui;

	LinearBt2020Image pattern{2, 2, {}};
	pattern.planes[0] = {0, 1, 2, 1};
	pattern.planes[1] = {0, 0, 0, 0};
	pattern.planes[2] = {0, 0, 0, -1};
	const ImageProbeReference native(pattern, 1);
	CODEC_VIS_CHECK(native.matches(0, native.sample(0, .25f, .25f)));
	CODEC_VIS_CHECK(native.matches(2, native.sample(0, .25f, .75f)));
	CODEC_VIS_CHECK(!native.matches(0, native.sample(0, .25f, .75f)));
	CODEC_VIS_CHECK(!native.matches(native.sample(2, .75f, .75f), native.sample(0, .75f, .75f)));
	CODEC_VIS_CHECK(!native.matches(std::numeric_limits<float>::quiet_NaN(), 0));
	const ImageProbeReference half(pattern, 2);
	CODEC_VIS_CHECK(half.matches(1, half.sample(0, .5f, .5f)));
	CODEC_VIS_CHECK(half.matches(-.25f, half.sample(2, .5f, .5f)));
	const ImageProbeReference mixed(pattern, std::sqrt(2.f));
	CODEC_VIS_CHECK(mixed.matches(.5f, mixed.sample(0, .25f, .25f)));

	const std::vector<uint8_t> gray = raw_image_to_rgba8(make_gray10_image());
	CODEC_VIS_CHECK(gray.size() == 8);
	CODEC_VIS_CHECK(gray[0] == 0);
	CODEC_VIS_CHECK(gray[1] == 0);
	CODEC_VIS_CHECK(gray[2] == 0);
	CODEC_VIS_CHECK(gray[3] == 255);
	CODEC_VIS_CHECK(gray[4] == 255);
	CODEC_VIS_CHECK(gray[5] == 255);
	CODEC_VIS_CHECK(gray[6] == 255);
	CODEC_VIS_CHECK(gray[7] == 255);

	const std::vector<uint8_t> yuv = raw_image_to_rgba8(make_yuv420_neutral_image());
	CODEC_VIS_CHECK(yuv.size() == 16);
	CODEC_VIS_CHECK(yuv[0] == 0);
	CODEC_VIS_CHECK(yuv[1] == 0);
	CODEC_VIS_CHECK(yuv[2] == 0);
	CODEC_VIS_CHECK(yuv[4] == 255);
	CODEC_VIS_CHECK(yuv[5] == 255);
	CODEC_VIS_CHECK(yuv[6] == 255);
	CODEC_VIS_CHECK(yuv[8] > 70 && yuv[8] < 80);
	CODEC_VIS_CHECK(yuv[9] > 70 && yuv[9] < 80);
	CODEC_VIS_CHECK(yuv[10] > 70 && yuv[10] < 80);
	CODEC_VIS_CHECK(yuv[12] > 145 && yuv[12] < 155);
	CODEC_VIS_CHECK(yuv[13] > 145 && yuv[13] < 155);
	CODEC_VIS_CHECK(yuv[14] > 145 && yuv[14] < 155);

	const RawImage gray12 = convert_raw_image_format(make_gray14_image(), PixelFormat::Gray12LE);
	CODEC_VIS_CHECK(gray12.format == PixelFormat::Gray12LE);
	CODEC_VIS_CHECK(gray12.planes[0].bytes == std::vector<uint8_t>({0x00, 0x00, 0x00, 0x08, 0xff, 0x0f}));
	const RawImage roundTrip14 = convert_raw_image_format(gray12, PixelFormat::Gray14LE);
	CODEC_VIS_CHECK(roundTrip14.planes[0].bytes[0] == 0 && roundTrip14.planes[0].bytes[1] == 0);
	const auto midpoint = static_cast<uint16_t>(roundTrip14.planes[0].bytes[2] | (roundTrip14.planes[0].bytes[3] << 8u));
	CODEC_VIS_CHECK(midpoint >= 8190 && midpoint <= 8194);
	CODEC_VIS_CHECK(roundTrip14.planes[0].bytes[4] == 0xff && roundTrip14.planes[0].bytes[5] == 0x3f);

	// H.273 eqs. 30-38. Widening must preserve reference black, white
	// and neutral chroma. In full range only the excursions scale by 1023/255.
	auto neutral = make_yuv420_neutral_image();
	neutral.color = {ColorPrimaries::BT709, TransferCharacteristics::BT601,
	                 MatrixCoefficients::BT601, ColorRange::Limited, {}};
	for (auto range : {ColorRange::Limited, ColorRange::Full}) {
		neutral.color.range = range;
		const auto expanded = transform_raw_image(neutral, PixelFormat::YUV420P10LE, {.target=neutral.color});
		CODEC_VIS_CHECK(sample_at(expanded.planes[1],0,0,2) == 512);
		CODEC_VIS_CHECK(sample_at(expanded.planes[2],0,0,2) == 512);
		CODEC_VIS_CHECK(sample_at(expanded.planes[0],1,0,2) == (range == ColorRange::Full ? 943u : 940u));
	}

	// Table 4 and eqs. 45-47: pure red into limited-range BT.601.
	RawImage red;
	red.width = red.height = 1;
	red.format = PixelFormat::RGBP8;
	red.color = {ColorPrimaries::BT709, TransferCharacteristics::BT601,
	             MatrixCoefficients::Identity, ColorRange::Full, {}};
	for (auto& plane : red.planes) { plane.strideBytes = 1; plane.bytes = {0}; }
	red.planes[0].bytes = {255};
	for (int code : {5,6}) {
		auto target = red.color;
		target.matrix = MatrixCoefficients(code);
		target.range = ColorRange::Limited;
		const auto encoded = transform_raw_image(red, PixelFormat::YUV444P8, {.target=target});
		CODEC_VIS_CHECK(encoded.planes[0].bytes[0] == 81);
		CODEC_VIS_CHECK(encoded.planes[1].bytes[0] == 90);
		CODEC_VIS_CHECK(encoded.planes[2].bytes[0] == 240);
	}

	RawImage wide = make_yuv420_neutral_image();
	wide.color = {.primaries=ColorPrimaries::BT2020, .transfer=TransferCharacteristics::PQ, .matrix=MatrixCoefficients::BT2020NonConstant, .range=ColorRange::Limited, .chroma420Location=Chroma420SampleLocation::TopLeft};
	ColorTransformOptions transform;
	transform.target = {.primaries=ColorPrimaries::BT709, .transfer=TransferCharacteristics::SRGB, .matrix=MatrixCoefficients::BT709, .range=ColorRange::Limited, .chroma420Location=Chroma420SampleLocation::LeftCenter};
	bool rejectedImplicitMapping = false;
	try {
		(void)transform_raw_image(wide, PixelFormat::YUV420P12LE, transform);
	} catch (const std::invalid_argument&) {
		rejectedImplicitMapping = true;
	}
	CODEC_VIS_CHECK(rejectedImplicitMapping);
	transform.toneMap = ToneMapMode::Reinhard;
	const RawImage mapped = transform_raw_image(wide, PixelFormat::YUV420P12LE, transform);
	CODEC_VIS_CHECK(mapped.format == PixelFormat::YUV420P12LE);
	CODEC_VIS_CHECK(mapped.color.primaries == ColorPrimaries::BT709);
	CODEC_VIS_CHECK(mapped.color.transfer == TransferCharacteristics::SRGB);

	return 0;
}
