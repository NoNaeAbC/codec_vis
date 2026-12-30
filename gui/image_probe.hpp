#pragma once

#include "raw_image_conversion.hpp"
#include <algorithm>
#include <cmath>
#include <utility>

namespace codec_gui::gui {

// CPU reference for compose.comp. At native size the viewer selects an exact
// texel. At smaller sizes it filters between two levels of the mip pyramid.
class ImageProbeReference {
	LinearBt2020Image lower_, upper_;
	float fraction_ = 0;
	bool nearest_;

	static float filtered(const LinearBt2020Image& image, int channel, float u, float v) {
		const float x = u * image.width - .5f, y = v * image.height - .5f;
		const int i = int(std::floor(x)), j = int(std::floor(y));
		auto at = [&](int px, int py) {
			return image.planes[channel][std::size_t(std::clamp(py, 0, image.height - 1)) * image.width +
			                             std::clamp(px, 0, image.width - 1)];
		};
		return std::lerp(std::lerp(at(i, j), at(i+1, j), x-i),
		                 std::lerp(at(i, j+1), at(i+1, j+1), x-i), y-j);
	}

	static LinearBt2020Image downsample(const LinearBt2020Image& image) {
		LinearBt2020Image next{std::max(1, image.width/2), std::max(1, image.height/2), {}};
		for (int c = 0; c < 3; ++c) {
			next.planes[c].reserve(std::size_t(next.width) * next.height);
			for (int y = 0; y < next.height; ++y)
				for (int x = 0; x < next.width; ++x)
					next.planes[c].push_back(filtered(image, c, (x+.5f)/next.width, (y+.5f)/next.height));
		}
		return next;
	}
public:
	ImageProbeReference(LinearBt2020Image image, float density)
		: lower_(std::move(image)), nearest_(density <= 1) {
		if (nearest_) return;
		float level = std::log2(density);
		while (level >= 1 && (lower_.width > 1 || lower_.height > 1)) {
			lower_ = downsample(lower_);
			level -= 1;
		}
		if (level > 0 && (lower_.width > 1 || lower_.height > 1)) {
			upper_ = downsample(lower_);
			fraction_ = level;
		}
	}

	float sample(int channel, float u, float v) const {
		if (nearest_) {
			const auto x = std::clamp(int(u * lower_.width), 0, lower_.width-1);
			const auto y = std::clamp(int(v * lower_.height), 0, lower_.height-1);
			return lower_.planes[channel][std::size_t(y)*lower_.width+x];
		}
		const float a = filtered(lower_, channel, u, v);
		return fraction_ ? std::lerp(a, filtered(upper_, channel, u, v), fraction_) : a;
	}

	bool matches(float actual, float expected) const {
		// Allow FP16 rounding and finite precision of Vulkan texture filtering.
		const float tolerance = (nearest_ ? .0001f : .005f) + .002f * std::abs(expected);
		return std::isfinite(expected) && std::isfinite(actual) && std::abs(actual - expected) <= tolerance;
	}
};

} // namespace codec_gui::gui
