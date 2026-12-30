#include "test_check.hpp"
#include "vaapi_hevc_geometry.hpp"

using namespace codec_gui;

int main() {
	VAEncSequenceParameterBufferHEVC seq{};
	const auto legacy = hevc_geometry(1920, 1080, VA_ATTRIB_NOT_SUPPORTED);
	legacy.set_sequence(seq);
	CODEC_VIS_CHECK(seq.pic_width_in_luma_samples == 1920 && seq.pic_height_in_luma_samples == 1088);
	CODEC_VIS_CHECK(seq.log2_min_luma_coding_block_size_minus3 == 0);
	CODEC_VIS_CHECK(seq.log2_diff_max_min_luma_coding_block_size == 2);
	CODEC_VIS_CHECK(legacy.columns() == 60 && legacy.rows() == 34);

	VAConfigAttribValEncHEVCBlockSizes caps{};
	caps.bits.log2_max_coding_tree_block_size_minus3 = 3;
	caps.bits.log2_min_coding_tree_block_size_minus3 = 3;
	const auto native = hevc_geometry(1920, 1080, caps.value);
	native.set_sequence(seq);
	CODEC_VIS_CHECK(seq.pic_height_in_luma_samples == 1080);
	CODEC_VIS_CHECK(seq.log2_diff_max_min_luma_coding_block_size == 3);
	CODEC_VIS_CHECK(native.columns() == 30 && native.rows() == 17);

	caps.bits.log2_min_coding_tree_block_size_minus3 = 2;
	caps.bits.log2_max_coding_tree_block_size_minus3 = 2;
	caps.bits.log2_min_luma_coding_block_size_minus3 = 1;
	const auto partial = hevc_geometry(1278, 718, caps.value);
	partial.set_sequence(seq);
	CODEC_VIS_CHECK(seq.pic_width_in_luma_samples == 1280 && seq.pic_height_in_luma_samples == 720);
	CODEC_VIS_CHECK(seq.log2_min_luma_coding_block_size_minus3 == 1);
	CODEC_VIS_CHECK(seq.log2_diff_max_min_luma_coding_block_size == 1);
	CODEC_VIS_CHECK(partial.columns() == 40 && partial.rows() == 23);
	bool rejected = false;
	try { (void)hevc_geometry(65535, 1080, caps.value); }
	catch (const std::invalid_argument&) { rejected = true; }
	CODEC_VIS_CHECK(rejected);
}
