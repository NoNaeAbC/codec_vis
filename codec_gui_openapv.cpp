#include "codec_gui_openapv.hpp"
#include "gui/codec_timer.hpp"
#include "gui/image_size_target.hpp"
#include "gui/preview_decoders.hpp"
#include "gui/raw_image_utils.hpp"

#include <oapv/oapv.h>

#include <array>
#include <cstring>
#include <limits>

namespace codec_gui {
namespace {

struct ApvFormat {
	PixelFormat format;
	int cs;
	int profile;
};
constexpr std::array formats{
	ApvFormat{PixelFormat::YUV422P10LE, OAPV_CS_YCBCR422_10LE, OAPV_PROFILE_422_10},
	ApvFormat{PixelFormat::YUV422P12LE, OAPV_CS_YCBCR422_12LE, OAPV_PROFILE_422_12},
	ApvFormat{PixelFormat::YUV444P10LE, OAPV_CS_YCBCR444_10LE, OAPV_PROFILE_444_10},
	ApvFormat{PixelFormat::YUV444P12LE, OAPV_CS_YCBCR444_12LE, OAPV_PROFILE_444_12},
	ApvFormat{PixelFormat::Gray10LE, OAPV_CS_YCBCR400_10LE, OAPV_PROFILE_400_10},
};
constexpr int defaultQp = 24;

void check(int status, std::string_view operation) {
	if (OAPV_FAILED(status))
		throw std::runtime_error("OpenAPV " + std::string(operation) + " failed (" + std::to_string(status) + ")");
}

int integer(const EncoderParam& param, int low, int high) {
	const auto* value = std::get_if<int64_t>(&param.value);
	if (!value || *value < low || *value > high) throw std::invalid_argument("Invalid OpenAPV " + param.name);
	return static_cast<int>(*value);
}

static_assert(OAPV_MB_W == OAPV_MB_H);
int aligned(int value) {
	return (value + OAPV_MB_W - 1) & ~(OAPV_MB_W - 1);
}

// OpenAPV pads the input in place and writes complete macroblocks on decode.
// Keep the visible dimensions separate from the writable plane allocation.
oapv_imgb_t allocate_picture(RawImage& image, int cs) {
	if (image.width <= 0 || image.height <= 0 || image.width > 16384 || image.height > 16384 ||
	    int64_t(image.width) * image.height > 16384 * 8640 ||
	    (gui::is_422(image.format) && image.width % 2))
		throw std::invalid_argument("Unsupported OpenAPV dimensions (4:2:2 requires even width)");
	oapv_imgb_t picture{};
	picture.cs = cs;
	picture.np = gui::plane_count(image.format);
	for (int p = 0; p < picture.np; ++p) {
		auto& plane = image.planes[p];
		picture.w[p] = gui::plane_width(image, p);
		picture.h[p] = gui::plane_height(image, p);
		picture.aw[p] = aligned(picture.w[p]);
		picture.ah[p] = picture.e[p] = aligned(picture.h[p]);
		picture.s[p] = plane.strideBytes = picture.aw[p] * 2;
		picture.bsize[p] = picture.s[p] * picture.ah[p];
		plane.bytes.resize(picture.bsize[p]);
		picture.a[p] = picture.baddr[p] = plane.bytes.data();
	}
	return picture;
}

// OpenAPV raw streams prefix each access unit and each PBU with a big-endian size.
std::span<const std::byte> take_unit(std::span<const std::byte>& bytes) {
	if (bytes.size() < 4) throw std::runtime_error("Truncated APV length");
	uint32_t size = 0;
	for (auto b : bytes.first(4)) size = (size << 8) | std::to_integer<uint32_t>(b);
	bytes = bytes.subspan(4);
	if (size < 4 || size > bytes.size() || size > std::numeric_limits<int>::max())
		throw std::runtime_error("Invalid APV unit length");
	const auto unit = bytes.first(size);
	bytes = bytes.subspan(size);
	return unit;
}

} // namespace

std::span<const std::byte> first_apv_access_unit(std::span<const std::byte> bytes) {
	auto au = take_unit(bytes);
	if (std::memcmp(au.data(), "aPv1", 4) != 0) throw std::runtime_error("Invalid APV signature");
	return au;
}

namespace {
std::span<const std::byte> primary_frame(std::span<const std::byte> bytes) {
	auto au = first_apv_access_unit(bytes).subspan(4);
	std::span<const std::byte> frame;
	while (!au.empty()) {
		const auto pbu = take_unit(au);
		if (pbu.front() == std::byte{OAPV_PBU_TYPE_PRIMARY_FRAME} && frame.empty()) frame = pbu;
	}
	if (frame.empty()) throw std::runtime_error("APV access unit has no primary frame");
	return frame;
}
} // namespace

std::vector<EncoderParamInfo> query_openapv_parameters() {
	std::vector<EncoderParamInfo> params;
	auto add = [&](const char* name, const char* label, ParamKind kind, auto value, const char* help) -> EncoderParamInfo& {
		auto& p = params.emplace_back();
		p.name = name;
		p.label = label;
		p.kind = kind;
		p.group = "OpenAPV";
		p.defaultValue = value;
		p.help = help;
		return p;
	};
	add("rate-control", "Mode", ParamKind::Enum, std::string("cqp"), "Constant quantizer or average bitrate.").enumValues =
		{{"cqp", "CQP"}, {"abr", "ABR"}};
	auto& qp = add("qp", "QP", ParamKind::Int, int64_t{defaultQp}, "Lower values retain more detail.");
	qp.intRange = IntRange{0, 63};
	qp.enabledWhen.push_back({"rate-control", {"cqp"}, "QP applies to constant quantizer mode."});
	auto& size = add("target-size-kb", "Target image size (kB)", ParamKind::Float, 250.,
	                 "Approximate frame budget in decimal kB at one frame per second.");
	size.floatRange = FloatRange{.125, 125000., .125};
	size.directNumericInput = true;
	size.enabledWhen.push_back({"rate-control", {"abr"}, "Target size applies to ABR."});
	add("preset", "Preset", ParamKind::Enum, std::string("medium"), "Trade encoding time for compression efficiency.").enumValues =
		{{"fastest", "Fastest"}, {"fast", "Fast"}, {"medium", "Medium"}, {"slow", "Slow"}, {"placebo", "Placebo"}};
	auto& threads = add("threads", "Threads", ParamKind::Int, int64_t{0}, "Maximum encoder worker threads. Zero selects automatically.");
	threads.intRange = IntRange{0, OAPV_MAX_THREADS};
	threads.automaticIntValue = OAPV_CDESC_THREADS_AUTO;
	threads.automaticLabel = "Auto";
	return params;
}

EncodedImage encode_openapv_still_image(const RawImage& image, std::span<const EncoderParam> params) {
	const auto format = std::ranges::find(formats, image.format, &ApvFormat::format);
	if (format == formats.end())
		throw std::invalid_argument("OpenAPV requires 10/12-bit 4:2:2 or 4:4:4, or 10-bit monochrome");

	oapve_cdesc_t config{};
	config.max_num_frms = 1;
	config.threads = OAPV_CDESC_THREADS_AUTO;
	auto& settings = config.param[0];
	check(oapve_param_default(&settings), "initialize parameters");
	settings.profile_idc = format->profile;
	settings.w = image.width;
	settings.h = image.height;
	settings.fps_num = settings.fps_den = 1;
	settings.color_description_present_flag = 1;
	settings.color_primaries = static_cast<uint8_t>(image.color.primaries);
	settings.transfer_characteristics = static_cast<uint8_t>(image.color.transfer);
	settings.matrix_coefficients = static_cast<uint8_t>(image.color.matrix);
	settings.full_range_flag = image.color.range == ColorRange::Full;
	settings.rc_type = OAPV_RC_CQP;
	settings.qp = defaultQp;
	for (const auto& p : params) {
		if (p.name == "qp") settings.qp = integer(p, 0, gui::bit_depth(image.format) == 10 ? 63 : 75);
		else if (p.name == "threads") config.threads = integer(p, 0, OAPV_MAX_THREADS);
		else if (p.name == "preset") {
			const auto* value = std::get_if<std::string>(&p.value);
			if (!value || OAPV_FAILED(oapve_param_parse(&settings, "preset", value->c_str())))
				throw std::invalid_argument("Invalid OpenAPV preset");
		} else if (p.name == "rate-control") {
			const auto* mode = std::get_if<std::string>(&p.value);
			if (!mode || (*mode != "abr" && *mode != "cqp")) throw std::invalid_argument("Invalid OpenAPV rate control");
			settings.rc_type = *mode == "abr" ? OAPV_RC_ABR : OAPV_RC_CQP;
		} else if (p.name != "target-size-kb") throw std::invalid_argument("Unknown OpenAPV parameter: " + p.name);
	}
	if (settings.rc_type == OAPV_RC_ABR) {
		settings.qp = OAPVE_PARAM_QP_AUTO;
		settings.bitrate = (requested_image_size_bytes(params).value_or(250000u) + 62) / 125;
	}

	RawImage storage;
	storage.width = image.width;
	storage.height = image.height;
	storage.format = image.format;
	auto picture = allocate_picture(storage, format->cs);
	for (int p = 0; p < picture.np; ++p) {
		const auto& plane = image.planes[p];
		const int rowBytes = picture.w[p] * 2;
		if (plane.strideBytes < rowBytes || plane.bytes.size() < std::size_t(plane.strideBytes) * (picture.h[p] - 1) + rowBytes)
			throw std::invalid_argument("Incomplete OpenAPV input plane");
		for (int y = 0; y < picture.h[p]; ++y)
			std::memcpy(storage.planes[p].bytes.data() + std::size_t(y) * picture.s[p],
			            plane.bytes.data() + std::size_t(y) * plane.strideBytes, rowBytes);
	}

	// Reference encoder bound: twice the padded sample storage, plus tile and AU headers.
	const int components = gui::is_422(image.format) ? 2 : picture.np;
	const int64_t blocks = int64_t(aligned(image.width)) * aligned(image.height) / OAPV_MB_D;
	const int64_t capacity = blocks * (OAPV_MB_D * components * 4 + 40) + 16384;
	if (capacity > std::numeric_limits<int>::max()) throw std::invalid_argument("OpenAPV bitstream buffer too large");
	config.max_bs_buf_size = static_cast<int>(capacity);
	int error = OAPV_OK;
	std::unique_ptr<void, decltype(&oapve_delete)> encoder(oapve_create(&config, &error), oapve_delete);
	if (!encoder) throw std::runtime_error("OpenAPV encoder creation failed (" + std::to_string(error) + ")");
	oapv_frms_t frames{};
	frames.num_frms = 1;
	frames.frm[0] = {&picture, OAPV_PBU_TYPE_PRIMARY_FRAME, 1};
	auto buffer = std::make_unique_for_overwrite<std::byte[]>(capacity);
	oapv_bitb_t output{};
	output.addr = buffer.get();
	output.bsize = config.max_bs_buf_size;
	oapve_stat_t stat{};
	check(oapve_encode(encoder.get(), &frames, nullptr, &output, &stat, nullptr), "encode");
	if (output.err || stat.write <= 0 || stat.write > output.bsize || stat.aui.num_frms != 1)
		throw std::runtime_error("OpenAPV did not return one frame");
	EncodedImage result;
	result.hevcAnnexB.assign(buffer.get(), buffer.get() + stat.write);
	result.codedColor = image.color;
	return result;
}

namespace gui {
DecodeResult decode_apv_preview(const EncodedImage& encoded) {
	DecodeResult result;
	try {
		const auto frame = primary_frame(encoded.hevcAnnexB);
		// The C decoder takes a non-const pointer to its read-only input.
		oapv_bitb_t input{};
		input.addr = const_cast<std::byte*>(frame.data());
		input.ssize = input.bsize = static_cast<int>(frame.size());
		oapv_frm_info_t info{};
		check(oapvd_info_frame(input.addr, input.ssize, &info), "read frame header");
		const auto format = std::ranges::find(formats, info.cs, &ApvFormat::cs);
		if (format == formats.end()) throw std::runtime_error("Unsupported APV chroma layout or bit depth");
		auto image = std::make_shared<RawImage>();
		image->format = format->format;
		image->width = info.w;
		image->height = info.h;
		if (info.color_description_present_flag) {
			if (info.matrix_coefficients == 0 && !is_gray(image->format))
				throw std::runtime_error("RGB APV requires a planar RGB format at the coded precision");
			image->color.primaries = static_cast<ColorPrimaries>(info.color_primaries);
			image->color.transfer = static_cast<TransferCharacteristics>(info.transfer_characteristics);
			image->color.matrix = static_cast<MatrixCoefficients>(info.matrix_coefficients);
			image->color.range = info.full_range_flag ? ColorRange::Full : ColorRange::Limited;
		}
		auto picture = allocate_picture(*image, info.cs);
		oapvd_cdesc_t config{};
		config.threads = 1;
		int error = OAPV_OK;
		std::unique_ptr<void, decltype(&oapvd_delete)> decoder(oapvd_create(&config, &error), oapvd_delete);
		if (!decoder) throw std::runtime_error("OpenAPV decoder creation failed (" + std::to_string(error) + ")");
		oapvd_stat_t stat{};
		CodecTimer timer;
		check(timer.measure([&] { return oapvd_decode_frame(decoder.get(), &input, &picture, &stat); }), "decode");
		if (stat.read != input.ssize || stat.aui.num_frms != 1) throw std::runtime_error("Incomplete APV frame");
		result.codecSeconds = timer.seconds();
		result.image = std::move(image);
	} catch (const std::exception& e) {
		result.error = e.what();
	}
	return result;
}
} // namespace gui
} // namespace codec_gui
