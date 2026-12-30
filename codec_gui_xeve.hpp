#pragma once

#include "codec_gui_x265.hpp"

namespace codec_gui {

std::vector<EncoderParamInfo> query_xeve_parameters();
EncodedImage encode_xeve_still_image(const RawImage& image, std::span<const EncoderParam> params);

} // namespace codec_gui
