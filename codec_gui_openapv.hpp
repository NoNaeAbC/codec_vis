#pragma once

#include "codec_gui_x265.hpp"

namespace codec_gui {

// Return the first access unit without its raw stream length prefix.
std::span<const std::byte> first_apv_access_unit(std::span<const std::byte> bytes);
std::vector<EncoderParamInfo> query_openapv_parameters();
EncodedImage encode_openapv_still_image(const RawImage& image, std::span<const EncoderParam> params);

} // namespace codec_gui
