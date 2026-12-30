#pragma once

#include "raw_image_utils.hpp"
#include <array>

namespace codec_gui::gui::test {

// Independent H.273 (07/2024) reference pixels at (1,1). Numeric code points
// deliberately exercise the values a decoder supplies. Expected linear BT.2020
// was calculated offline by solving the forward Y'PbPr system (eqs. 45-47)
// after undoing eqs. 27-38, bisecting the Table 3 curves with continuous
// value/slope (§8.2), and solving for RGB from the Table 2 xy coordinates.
// App conventions: Bradford adaptation for C/DCI whites, absolute XYZ,
// 203 cd/m² per unit, HLG peak 1000 cd/m² with system gamma 1.2.
struct H273Pixel {
	PixelFormat format;
	int primaries, transfer, matrix, fullRange;
	std::array<int,3> codes;
	std::array<double,3> expected;
	int location = -1;

	RawImage image() const {
		RawImage raw;
		raw.width = raw.height = 4;
		raw.format = format;
		raw.color = {ColorPrimaries(primaries), TransferCharacteristics(transfer),
		             MatrixCoefficients(matrix), fullRange ? ColorRange::Full : ColorRange::Limited, {}};
		if (location >= 0) raw.color.chroma420Location = Chroma420SampleLocation(location);
		const int bytes = bytes_per_sample(format);
		for (int c = 0; c < 3; ++c) {
			auto& plane = raw.planes[c];
			plane.strideBytes = plane_width(raw,c) * bytes;
			plane.bytes.resize(plane.strideBytes * plane_height(raw,c));
			for (int y = 0; y < plane_height(raw,c); ++y)
				for (int x = 0; x < plane_width(raw,c); ++x) {
					// Table 8 offsets yield Cb = 128,120,144,136,112,104
					// at (1,1) with bilinear reconstruction of this ramp.
					int ramp = location >= 0 && c == 1 ? 32*x + 64*y : 0;
					put_sample(plane,x,y,bytes,codes[c] + ramp);
				}
		}
		return raw;
	}
};

inline constexpr H273Pixel h273Pixels[] = {
	{PixelFormat::YUV444P8, 1, 1, 1, 0, {100, 99, 180}, {0.3888553297, 0.13566198779, 0.049629671709}},
	{PixelFormat::RGBP16LE, 9, 1, 0, 1, {5308, 5318, 5325}, {0.017998864051, 0.018032772988, 0.018056509343}},
	{PixelFormat::RGBP16LE, 9, 13, 0, 1, {2575, 2650, 32768}, {0.0030411750297, 0.003130504784, 0.21405290433}},
	{PixelFormat::YUV444P10LE, 9, 6, 6, 0, {456, 400, 700}, {0.55139370225, 0.13068364183, 0.066800069589}},
	{PixelFormat::YUV444P12LE, 9, 14, 9, 0, {1672, 1792, 2512}, {0.36019366286, 0.13149628393, 0.088414582772}},
	{PixelFormat::YUV444P14LE, 9, 15, 9, 1, {7000, 9200, 6500}, {0.091236795132, 0.23731286605, 0.30298685306}},
	{PixelFormat::YUV444P8, 1, 13, 5, 1, {80, 45, 210}, {0.35031910192, 0.066390066782, -0.038634987743}},
	{PixelFormat::YUV444P8, 5, 13, 6, 1, {128, 160, 91}, {0.15171396738, 0.2640249948, 0.45613511311}},
	{PixelFormat::YUV444P8, 6, 6, 6, 0, {110, 90, 160}, {0.29713498308, 0.1780182858, 0.046857831245}},
	{PixelFormat::YUV444P8, 7, 6, 6, 0, {110, 90, 160}, {0.29713498308, 0.1780182858, 0.046857831245}},
	{PixelFormat::RGBP8, 12, 13, 0, 1, {160, 88, 31}, {0.28503365919, 0.10816088505, 0.014771415768}},
	{PixelFormat::RGBP8, 4, 4, 0, 1, {192, 123, 60}, {0.50700291929, 0.21615869128, 0.046393719851}},
	{PixelFormat::RGBP8, 5, 5, 0, 1, {192, 123, 60}, {0.33591367059, 0.15180634156, 0.035835452817}},
	{PixelFormat::RGBP8, 8, 8, 0, 1, {192, 123, 60}, {0.69743237813, 0.49700140709, 0.24275582718}},
	{PixelFormat::RGBP8, 11, 8, 0, 1, {192, 123, 60}, {0.66394504477, 0.49150284027, 0.23957801886}},
	{PixelFormat::RGBP8, 10, 8, 0, 1, {192, 123, 60}, {1.0613629208, 0.28145062472, 0.21432256656}},
	{PixelFormat::RGBP8, 1, 8, 0, 0, {235, 16, 16}, {0.62740389593, 0.069097289358, 0.016391438875}},
	{PixelFormat::YUV444P10LE, 9, 16, 9, 0, {502, 512, 512}, {0.45441235958, 0.45441235958, 0.45441235958}},
	{PixelFormat::RGBP16LE, 9, 16, 0, 1, {0, 49271, 65535}, {0, 4.9261161301, 49.261083744}},
	{PixelFormat::YUV444P10LE, 9, 18, 9, 0, {600, 392, 577}, {0.75889012483, 0.41462557714, 0.14472826847}},
	{PixelFormat::YUV444P10LE, 9, 8, 9, 0, {64, 512, 512}, {0, 0, 0}},
	{PixelFormat::YUV444P10LE, 9, 8, 9, 0, {940, 512, 512}, {1, 1, 1}},
	{PixelFormat::YUV444P8, 9, 8, 9, 1, {128, 128, 128}, {0.50196078431, 0.50196078431, 0.50196078431}},
	{PixelFormat::YUV420P8, 9, 8, 9, 0, {128, 96, 128}, {0.51141552511, 0.51141552511, 0.51141552511}, 0},
	{PixelFormat::YUV420P8, 9, 8, 9, 0, {128, 96, 128}, {0.51141552511, 0.5172924225, 0.44422266797}, 1},
	{PixelFormat::YUV420P8, 9, 8, 9, 0, {128, 96, 128}, {0.51141552511, 0.49966173034, 0.6458012394}, 2},
	{PixelFormat::YUV420P8, 9, 8, 9, 0, {128, 96, 128}, {0.51141552511, 0.50553862773, 0.57860838226}, 3},
	{PixelFormat::YUV420P8, 9, 8, 9, 0, {128, 96, 128}, {0.51141552511, 0.52316931989, 0.37702981083}, 4},
	{PixelFormat::YUV420P8, 9, 8, 9, 0, {128, 96, 128}, {0.51141552511, 0.52904621728, 0.30983695369}, 5},
};

} // namespace codec_gui::gui::test
