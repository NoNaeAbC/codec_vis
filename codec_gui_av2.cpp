#include "codec_gui_x265.hpp"
#include "gui/raw_image_utils.hpp"
#include <svt-av2/svt_av2_enc.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace codec_gui {
namespace {

void check(SvtErrorType status, const char* operation) {
	if (status != SVT_ErrorNone)
		throw std::runtime_error(std::string("SVT-AV2 ") + operation + " failed (" + std::to_string(status) + ")");
}

// SVT-AV2 v0.1 ignores its color configuration. Insert a progressive
// Content Interpretation OBU after the sequence header, before the frame.
void insert_color_description(std::vector<std::byte>& payload, const ColorDescription& color, bool is420) {
	const auto location = is420 ? color.chroma420Location : std::nullopt;
	std::vector<std::byte> obu{std::byte{0}, std::byte{24 << 2}};
	unsigned bits = 0;
	auto write = [&](unsigned value, unsigned count) {
		while (count) {
			if (bits % 8 == 0) obu.push_back(std::byte{0});
			obu.back() |= std::byte(((value >> --count) & 1u) << (7 - bits % 8));
			++bits;
		}
	};
	write(1, 2); // progressive scan
	write(1, 1); // explicit color description present
	write(location.has_value(), 1);
	write(0, 4); // no aspect ratio or timing info, reserved bits
	write(0, 3); // Rice(2) color_description_idc = 0
	write(static_cast<unsigned>(color.primaries), 8);
	write(static_cast<unsigned>(color.transfer), 8);
	write(static_cast<unsigned>(color.matrix), 8);
	write(color.range == ColorRange::Full, 1);
	if (location) {
		const unsigned code = static_cast<unsigned>(*location) + 1;
		write(code, 2 * std::bit_width(code) - 1);
	}
	write(0, 1); // no extension
	write(1, 1); // trailing bit
	obu[0] = std::byte(obu.size() - 1);

	for (size_t pos = 0; pos < payload.size();) {
		size_t length = 0;
		for (unsigned shift = 0;; shift += 7) {
			if (pos == payload.size() || shift >= 35) throw std::runtime_error("Invalid SVT-AV2 OBU size");
			const auto byte = std::to_integer<unsigned>(payload[pos++]);
			length |= size_t(byte & 127) << shift;
			if (!(byte & 128)) break;
		}
		if (!length || length > payload.size() - pos) throw std::runtime_error("Truncated SVT-AV2 OBU");
		const unsigned type = (std::to_integer<unsigned>(payload[pos]) >> 2) & 31;
		pos += length;
		if (type == 1) {
			payload.insert(payload.begin() + pos, obu.begin(), obu.end());
			return;
		}
	}
	throw std::runtime_error("SVT-AV2 produced no sequence header");
}

void put_u16le(std::vector<std::byte>& out, const uint16_t value) {
	out.push_back(std::byte(value & 0xffu));
	out.push_back(std::byte(value >> 8u));
}

void put_u32le(std::vector<std::byte>& out, const uint32_t value) {
	for (int shift = 0; shift < 32; shift += 8) {
		out.push_back(std::byte((value >> shift) & 0xffu));
	}
}

void put_u64le(std::vector<std::byte>& out, const uint64_t value) {
	for (int shift = 0; shift < 64; shift += 8) {
		out.push_back(std::byte((value >> shift) & 0xffu));
	}
}

void append_ivf_header(std::vector<std::byte>& out, const int width, const int height, const uint32_t frameCount) {
	const char signature[] = {'D', 'K', 'I', 'F'};
	for (const char c : signature) {
		out.push_back(std::byte(c));
	}
	put_u16le(out, 0);
	put_u16le(out, 32);
	const char fourcc[] = {'A', 'V', '0', '2'};
	for (const char c : fourcc) {
		out.push_back(std::byte(c));
	}
	put_u16le(out, static_cast<uint16_t>(width));
	put_u16le(out, static_cast<uint16_t>(height));
	put_u32le(out, 1);
	put_u32le(out, 1);
	put_u32le(out, frameCount);
	put_u32le(out, 0);
}

void append_ivf_frame(std::vector<std::byte>& out, const std::vector<std::byte>& frame, const uint64_t pts) {
	put_u32le(out, static_cast<uint32_t>(frame.size()));
	put_u64le(out, pts);
	out.insert(out.end(), frame.begin(), frame.end());
}

[[nodiscard]] EncoderParamInfo int_param(
	std::string name,
	std::string label,
	std::string group,
	int64_t     defaultValue,
	IntRange    range,
	std::string help
) {
	EncoderParamInfo p;
	p.name         = std::move(name);
	p.label        = std::move(label);
	p.group        = std::move(group);
	p.kind         = ParamKind::Int;
	p.defaultValue = defaultValue;
	p.intRange     = range;
	p.help         = std::move(help);
	return p;
}

} // namespace

std::vector<EncoderParamInfo> query_av2_parameters() {
	return {
		int_param("preset", "Preset", "Speed / Quality", 5, {.min=0, .max=5, .step=1}, "Higher presets encode faster."),
		int_param("qp", "Q index", "Rate Control", 140, {.min=0, .max=255, .step=1}, "Constant quantizer index. Lower values retain more detail."),
		int_param("enable-dlf", "Deblocking", "Filters", 1, {0, 2}, "0 disables deblocking, 1 enables it and 2 uses a slower search."),
		int_param("enable-cdef", "CDEF level", "Filters", -1, {-1, 3}, "Use -1 for automatic selection or 0 to disable CDEF."),
		int_param("enable-restoration", "Loop restoration", "Filters", -1, {-1, 1}, "Use -1 for automatic selection, 0 to disable or 1 to enable restoration."),
		int_param("tile-columns", "Tile columns", "Execution", 0, {0, 4}, "Log2 tile column count. At most 128 tiles total."),
		int_param("tile-rows", "Tile rows", "Execution", 0, {0, 6}, "Log2 tile row count. At most 128 tiles total."),
	};
}

EncodedImage encode_av2_still_image(const RawImage& image, std::span<const EncoderParam> params) {
	const int depth = gui::bit_depth(image.format);
	const bool is420 = gui::is_420(image.format);
	const bool is422 = gui::is_422(image.format);
	if ((!is420 && !is422 && !gui::is_444(image.format)) || (depth != 8 && depth != 10))
		throw std::invalid_argument("SVT-AV2 requires planar 8- or 10-bit YUV 4:2:0, 4:2:2 or 4:4:4");
	if (image.width < 1 || image.width > 16384 || image.height < 1 || image.height > 8704 ||
	    ((is420 || is422) && image.width % 2) || (is420 && image.height % 2))
		throw std::invalid_argument("Invalid SVT-AV2 image dimensions");

	const int bytes = gui::bytes_per_sample(image.format);
	SvtIOFormat input{};
	SvtBufferHeaderType frame{};
	frame.size = sizeof(frame);
	frame.p_buffer = reinterpret_cast<uint8_t*>(&input);
	frame.pic_type = SVT_AV2_INVALID_PICTURE;
	auto bind = [&](int p, uint8_t*& data, uint32_t& stride) {
		const int rowBytes = gui::plane_width(image, p) * bytes;
		const int strideBytes = image.planes[p].strideBytes;
		if (strideBytes < rowBytes || strideBytes % bytes || !gui::plane_available(image, p))
			throw std::invalid_argument("Invalid SVT-AV2 plane buffer or stride");
		data = const_cast<uint8_t*>(image.planes[p].bytes.data());
		stride = strideBytes / bytes;
		frame.n_filled_len += rowBytes * gui::plane_height(image, p);
	};
	bind(0, input.luma, input.y_stride);
	bind(1, input.cb, input.cb_stride);
	bind(2, input.cr, input.cr_stride);
	frame.n_alloc_len = frame.n_filled_len;

	// SVT finalizes its process-wide logging callback on first handle creation.
	static const bool loggingConfigured = [] {
		svt_av2_set_log_callback([](void*, SvtAv2LogLevel level, const char*, const char* fmt, va_list args) {
			if (level <= SVT_AV2_LOG_ERROR) std::vfprintf(stderr, fmt, args);
		}, nullptr);
		return true;
	}();
	(void)loggingConfigured;
	struct Encoder {
		SvtComponentType* handle = nullptr;
		bool initialized = false;
		~Encoder() {
			if (initialized) svt_av2_enc_deinit(handle);
			if (handle) svt_av2_enc_deinit_handle(handle);
		}
	} encoder;
	SvtAv2EncConfiguration cfg{};
	check(svt_av2_enc_init_handle(&encoder.handle, &cfg), "create");
	cfg.source_width = image.width;
	cfg.source_height = image.height;
	cfg.encoder_bit_depth = depth;
	cfg.encoder_color_format = is420 ? SVT_YUV420 : is422 ? SVT_YUV422 : SVT_YUV444;
	cfg.profile = is420 ? SVT_PROFILE_MAIN_420_10_IP0 : is422 ? SVT_PROFILE_MAIN_422_10_IP1 : SVT_PROFILE_MAIN_444_10_IP1;
	cfg.level_of_parallelism = 1;
	cfg.intra_period_length = 0;
	cfg.aq_mode = 0;
	cfg.enc_mode = 5;
	cfg.qp = 140;
	const auto definitions = query_av2_parameters();
	for (const auto& param : params) {
		const auto it = std::ranges::find(definitions, param.name, &EncoderParamInfo::name);
		const auto* value = std::get_if<int64_t>(&param.value);
		if (it == definitions.end() || !value || *value < it->intRange->min || *value > it->intRange->max)
			throw std::invalid_argument("Invalid SVT-AV2 parameter: " + param.name);
		check(svt_av2_enc_parse_parameter(&cfg, param.name.c_str(), std::to_string(*value).c_str()), param.name.c_str());
	}
	check(svt_av2_enc_set_parameter(encoder.handle, &cfg), "configure");
	check(svt_av2_enc_init(encoder.handle), "initialize");
	encoder.initialized = true;
	check(svt_av2_enc_send_picture(encoder.handle, &frame), "send frame");
	SvtBufferHeaderType eos{};
	eos.size = sizeof(eos);
	eos.flags = SVT_BUFFERFLAG_EOS;
	check(svt_av2_enc_send_picture(encoder.handle, &eos), "flush");

	std::vector<std::byte> payload;
	for (;;) {
		struct Packet {
			SvtBufferHeaderType* buffer = nullptr;
			~Packet() { if (buffer) svt_av2_enc_release_out_buffer(&buffer); }
		} packet;
		check(svt_av2_enc_get_packet(encoder.handle, &packet.buffer, 1), "receive packet");
		const auto& out = *packet.buffer;
		if (out.n_filled_len) {
			const auto* data = reinterpret_cast<const std::byte*>(out.p_buffer);
			payload.insert(payload.end(), data, data + out.n_filled_len);
		}
		if (out.flags & SVT_BUFFERFLAG_EOS) break;
	}
	if (payload.empty()) throw std::runtime_error("SVT-AV2 produced no frame");
	insert_color_description(payload, image.color, is420);
	EncodedImage result;
	append_ivf_header(result.hevcAnnexB, image.width, image.height, 1);
	append_ivf_frame(result.hevcAnnexB, payload, 0);
	return result;
}

} // namespace codec_gui
