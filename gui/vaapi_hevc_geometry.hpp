#pragma once

#include <va/va.h>
#include <va/va_enc_hevc.h>
#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace codec_gui {

struct HevcGeometry {
	int width, height;
	unsigned minCbMinus3, ctbMinus3;

	unsigned ctu_size() const { return 8u << ctbMinus3; }
	unsigned columns() const { return (width + ctu_size() - 1) / ctu_size(); }
	unsigned rows() const { return (height + ctu_size() - 1) / ctu_size(); }

	void set_sequence(VAEncSequenceParameterBufferHEVC& seq) const {
		seq.pic_width_in_luma_samples = static_cast<uint16_t>(width);
		seq.pic_height_in_luma_samples = static_cast<uint16_t>(height);
		seq.log2_min_luma_coding_block_size_minus3 = minCbMinus3;
		seq.log2_diff_max_min_luma_coding_block_size = ctbMinus3 - minCbMinus3;
		seq.log2_min_transform_block_size_minus2 = 0;
		seq.log2_diff_max_min_transform_block_size = std::min(3u, ctbMinus3 + 1);
		seq.max_transform_hierarchy_depth_inter = 2;
		seq.max_transform_hierarchy_depth_intra = 2;
	}
};

inline HevcGeometry hevc_geometry(int width, int height, uint32_t blockSizes) {
	// Older EncSlice implementations do not describe block sizes. Use 32x32
	// CTUs with complete edge blocks in that case. The SPS crop retains the
	// requested display size. A reported minimum CU permits partial CTUs.
	unsigned minCb = 0, ctb = 2, alignment = 32;
	if (blockSizes != VA_ATTRIB_NOT_SUPPORTED) {
		VAConfigAttribValEncHEVCBlockSizes sizes{};
		sizes.value = blockSizes;
		ctb = sizes.bits.log2_max_coding_tree_block_size_minus3;
		minCb = sizes.bits.log2_min_luma_coding_block_size_minus3;
		if (ctb == 0 || ctb < minCb || ctb < sizes.bits.log2_min_coding_tree_block_size_minus3)
			throw std::runtime_error("Invalid VA-API HEVC coding block sizes");
		alignment = 8u << minCb;
	}
	auto align = [alignment](int n) {
		if (n <= 0 || static_cast<unsigned>(n) > std::numeric_limits<uint16_t>::max() - (alignment - 1))
			throw std::invalid_argument("HEVC coded dimension outside the VA-API range");
		return static_cast<int>((n + alignment - 1) & ~(alignment - 1));
	};
	return {align(width), align(height), minCb, ctb};
}

} // namespace codec_gui
