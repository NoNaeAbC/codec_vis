#include "codec_gui_xeve.hpp"
#include "gui/codec_timer.hpp"
#include "gui/preview_decoders.hpp"
#include "gui/raw_image_utils.hpp"

#include <xeve.h>
#include <xevd.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <mutex>

namespace codec_gui {
namespace {

constexpr std::array profiles{
	std::pair{"baseline", XEVE_PROFILE_BASELINE},
	std::pair{"main", XEVE_PROFILE_MAIN},
};
constexpr std::array presets{
	std::pair{"fast", XEVE_PRESET_FAST},
	std::pair{"medium", XEVE_PRESET_MEDIUM},
	std::pair{"slow", XEVE_PRESET_SLOW},
	std::pair{"placebo", XEVE_PRESET_PLACEBO},
};
constexpr int defaultQp = 32;

int xeve_option(const ParamValue& value, const auto& options, std::string_view name) {
	const auto* text = std::get_if<std::string>(&value);
	for (const auto& [key, number] : options) {
		if (text && *text == key) return number;
	}
	throw std::invalid_argument("Invalid XEVE " + std::string(name));
}

int xeve_integer(const EncoderParam& param, int low, int high) {
	const auto* number = std::get_if<int64_t>(&param.value);
	if (!number || *number < low || *number > high)
		throw std::invalid_argument("Invalid XEVE " + param.name);
	return static_cast<int>(*number);
}

void check_encoder(int code, std::string_view operation) {
	if (code != XEVE_OK)
		throw std::runtime_error("XEVE " + std::string(operation) + " failed (" + std::to_string(code) + ")");
}

constexpr bool supported_evc_dimensions(uint32_t width, uint32_t height) {
	// XEVE/XEVD use signed int sizes for padded picture and scratch buffers.
	return width && height && width <= 16384 && height <= 16384 &&
	       uint64_t(width) * height <= uint64_t(std::numeric_limits<int>::max()) / 16;
}

class EvcBits {
	std::span<const std::byte> bytes_;
	std::size_t next_ = 0;
public:
	explicit EvcBits(std::span<const std::byte> bytes) : bytes_(bytes) {}

	uint32_t read(unsigned count) {
		uint32_t value = 0;
		while (count--) {
			if (next_ / 8 >= bytes_.size()) throw std::runtime_error("Truncated EVC header");
			const unsigned byte = std::to_integer<unsigned>(bytes_[next_ / 8]);
			value = (value << 1) | ((byte >> (7 - next_ % 8)) & 1);
			++next_;
		}
		return value;
	}
	uint32_t ue() {
		unsigned zeros = 0;
		while (!read(1)) {
			if (++zeros >= 31) throw std::runtime_error("Invalid EVC Exp-Golomb value");
		}
		return (uint32_t{1} << zeros) - 1 + read(zeros);
	}
};

struct EvcSps {
	uint32_t id = 0;
	int depth = 0;
	ColorDescription color;
	PixelAspectRatio sar;
};

PixelAspectRatio evc_sar(EvcBits& bits) {
	const auto idc = bits.read(8);
	if (idc == 255) {
		const auto width = bits.read(16);
		const auto height = bits.read(16);
		return width && height ? PixelAspectRatio(width, height) : PixelAspectRatio{};
	}
	constexpr std::pair<int, int> ratios[]{
		{1,1}, {1,1}, {12,11}, {10,11}, {16,11}, {40,33}, {24,11}, {20,11}, {32,11},
		{80,33}, {18,11}, {15,11}, {64,33}, {160,99}, {4,3}, {3,2}, {2,1},
	};
	if (idc >= std::size(ratios)) return {};
	const auto [width, height] = ratios[idc];
	return PixelAspectRatio(width, height);
}

void skip_evc_reference_lists(EvcBits& bits) {
	const auto lists = bits.ue();
	if (lists > 64) throw std::runtime_error("Too many EVC reference picture lists");
	for (uint32_t list = 0; list < lists; ++list) {
		const auto pictures = bits.ue();
		if (pictures > 21) throw std::runtime_error("Too many EVC reference pictures");
		for (uint32_t picture = 0; picture < pictures; ++picture)
			if (bits.ue()) bits.read(1); // sign of the POC delta
	}
}

EvcSps read_evc_sps(EvcBits bits) {
	EvcSps sps;
	sps.id = bits.ue();
	const auto profile = bits.read(8);
	if (sps.id >= 16 || profile > 1) throw std::runtime_error("Unsupported EVC sequence parameter set");
	bits.read(8); // level
	bits.read(32); // toolset_idc_h
	bits.read(32); // toolset_idc_l
	const auto chroma = bits.ue();
	const auto width = bits.ue();
	const auto height = bits.ue();
	const auto lumaDepth = bits.ue() + 8;
	const auto chromaDepth = bits.ue() + 8;
	if (!supported_evc_dimensions(width, height) || chroma > 1 ||
	    (chroma && ((width | height) & 1)) ||
	    (lumaDepth != 10 && lumaDepth != 12) || (chroma && lumaDepth != chromaDepth))
		throw std::runtime_error("Unsupported EVC picture size, chroma format or bit depth");
	sps.depth = static_cast<int>(lumaDepth);

	// Skip the coding tools before picture cropping and VUI (ISO/IEC 23094-1,
	// sequence_parameter_set_rbsp). XEVD's public API does not expose VUI.
	if (bits.read(1)) for (int i = 0; i < 5; ++i) bits.ue(); // binary/ternary splits
	if (bits.read(1)) { bits.ue(); bits.ue(); } // SUCO
	if (bits.read(1)) bits.read(5); // advanced motion prediction tools
	if (bits.read(1) && bits.read(1)) bits.ue(); // intra block copy
	if (bits.read(1)) bits.read(1); // context model initialization
	if (bits.read(1)) bits.read(1); // improved quantization and transform
	bits.read(3); // deblocking, ALF, HTDF
	const bool referenceLists = bits.read(1);
	const bool pictureOrderCounts = bits.read(1);
	bits.read(2); // delta QP, DRA
	if (pictureOrderCounts) bits.ue();
	if ((!referenceLists || !pictureOrderCounts) && bits.ue() == 0) bits.ue();
	if (referenceLists) {
		bits.ue(); // max decoded picture buffering
		bits.read(1); // long-term reference pictures
		const bool sameLists = bits.read(1);
		skip_evc_reference_lists(bits);
		if (!sameLists) skip_evc_reference_lists(bits);
	} else {
		bits.ue(); // max reference pictures
	}
	if (bits.read(1)) {
		const uint64_t left = bits.ue(), right = bits.ue(), top = bits.ue(), bottom = bits.ue();
		const unsigned cropUnit = chroma ? 2 : 1;
		if ((left + right) * cropUnit >= width || (top + bottom) * cropUnit >= height)
			throw std::runtime_error("Invalid EVC picture crop");
	}
	if (chroma && bits.read(1)) {
		const int tables = bits.read(1) ? 1 : 2;
		bits.read(1); // global QP offset flag
		for (int table = 0; table < tables; ++table) {
			const auto points = bits.ue() + 1;
			if (points > 58) throw std::runtime_error("Too many EVC chroma QP points");
			for (uint32_t point = 0; point < points; ++point) {
				bits.read(6);
				bits.ue(); // signed Exp-Golomb uses the same codeword length
			}
		}
	}
	if (!bits.read(1)) return sps;
	if (bits.read(1)) sps.sar = evc_sar(bits);
	if (bits.read(1)) bits.read(1); // overscan
	if (bits.read(1)) {
		bits.read(3); // video format
		sps.color.range = bits.read(1) ? ColorRange::Full : ColorRange::Limited;
		if (bits.read(1)) {
			sps.color.primaries = static_cast<ColorPrimaries>(bits.read(8));
			sps.color.transfer = static_cast<TransferCharacteristics>(bits.read(8));
			sps.color.matrix = static_cast<MatrixCoefficients>(bits.read(8));
		}
	}
	if (bits.read(1)) {
		const auto top = bits.ue();
		const auto bottom = bits.ue();
		if (chroma && top == bottom && top <= 5)
			sps.color.chroma420Location = static_cast<Chroma420SampleLocation>(top);
	}
	return sps;
}

std::shared_ptr<const RawImage> copy_evc_picture(const XEVD_IMGB& picture, const EvcSps& sps) {
	// XEVD allocates 16-bit sample planes and labels them as 10-bit even
	// when reconstruction uses the 12-bit depth signaled in the SPS.
	const int depth = sps.depth;
	const bool gray = XEVD_CS_GET_FORMAT(picture.cs) == XEVD_CF_YCBCR400;
	if (XEVD_CS_GET_BYTE_DEPTH(picture.cs) != 2 || (!gray && XEVD_CS_GET_FORMAT(picture.cs) != XEVD_CF_YCBCR420))
		throw std::runtime_error("Unsupported XEVD output format");
	const int cropUnit = gray ? 1 : 2;
	auto image = std::make_shared<RawImage>();
	image->width = picture.w[0] - cropUnit * (picture.crop_l + picture.crop_r);
	image->height = picture.h[0] - cropUnit * (picture.crop_t + picture.crop_b);
	if (image->width <= 0 || image->height <= 0) throw std::runtime_error("Invalid XEVD output dimensions");
	image->format = gray ? (depth == 10 ? PixelFormat::Gray10LE : PixelFormat::Gray12LE)
	                     : gui::pixel_format_for(depth, false);
	image->color = sps.color;
	image->pixelAspectRatio = sps.sar;

	const int sampleBytes = gui::bytes_per_sample(image->format);
	for (int p = 0; p < gui::plane_count(image->format); ++p) {
		const int width = gui::plane_width(*image, p);
		const int height = gui::plane_height(*image, p);
		const int unit = p == 0 ? cropUnit : 1;
		const int left = picture.x[p] + unit * picture.crop_l;
		const int top = picture.y[p] + unit * picture.crop_t;
		if (!picture.a[p] || left < 0 || top < 0 ||
		    left + width > picture.aw[p] || top + height > picture.ah[p] ||
		    (left + width) * sampleBytes > picture.s[p])
			throw std::runtime_error("Invalid XEVD output plane");
		auto& plane = image->planes[p];
		plane.strideBytes = width * sampleBytes;
		plane.bytes.resize(std::size_t(plane.strideBytes) * height);
		const auto* source = static_cast<const uint8_t*>(picture.a[p]);
		for (int y = 0; y < height; ++y)
			std::memcpy(plane.bytes.data() + std::size_t(y) * plane.strideBytes,
			            source + std::size_t(top + y) * picture.s[p] + left * sampleBytes,
			            plane.strideBytes);
	}
	return image;
}

} // namespace

std::vector<EncoderParamInfo> query_xeve_parameters() {
	std::vector<EncoderParamInfo> params;
	auto add = [&](std::string name, std::string label, ParamKind kind, auto defaultValue, std::string help) -> EncoderParamInfo& {
		EncoderParamInfo param{};
		param.name = std::move(name);
		param.label = std::move(label);
		param.group = "XEVE";
		param.kind = kind;
		param.defaultValue = std::move(defaultValue);
		param.help = std::move(help);
		return params.emplace_back(std::move(param));
	};
	add("profile", "Profile", ParamKind::Enum, std::string("main"), "EVC coding tools available to the encoder.").enumValues =
		{{"baseline", "Baseline"}, {"main", "Main"}};
	add("preset", "Preset", ParamKind::Enum, std::string("medium"), "Trade encoding time for compression efficiency.").enumValues =
		{{"fast", "Fast"}, {"medium", "Medium"}, {"slow", "Slow"}, {"placebo", "Placebo"}};
	add("qp", "QP", ParamKind::Int, int64_t{defaultQp}, "Quantization parameter. Lower values retain more detail.").intRange =
		IntRange{0, 51};
	add("threads", "Threads", ParamKind::Int, int64_t{1}, "Number of encoder threads.").intRange =
		IntRange{1, XEVE_MAX_THREADS};
	return params;
}

EncodedImage encode_xeve_still_image(const RawImage& image, std::span<const EncoderParam> params) {
	const bool gray = gui::is_gray(image.format);
	const int depth = gui::bit_depth(image.format);
	if ((!gray && !gui::is_420(image.format)) || (depth != 8 && depth != 10 && depth != 12))
		throw std::invalid_argument("XEVE requires 8-, 10- or 12-bit planar 4:2:0 or monochrome input");
	if (!supported_evc_dimensions(image.width, image.height) || (!gray && ((image.width | image.height) & 1)))
		throw std::invalid_argument("Unsupported XEVE dimensions (4:2:0 requires even width and height)");

	int profile = XEVE_PROFILE_MAIN;
	int preset = XEVE_PRESET_MEDIUM;
	int qp = defaultQp;
	int threads = 1;
	for (const auto& param : params) {
		if (param.name == "profile") profile = xeve_option(param.value, profiles, param.name);
		else if (param.name == "preset") preset = xeve_option(param.value, presets, param.name);
		else if (param.name == "qp") qp = xeve_integer(param, 0, 51);
		else if (param.name == "threads") threads = xeve_integer(param, 1, XEVE_MAX_THREADS);
		else throw std::invalid_argument("Unknown XEVE parameter: " + param.name);
	}

	XEVE_CDSC config{};
	auto& settings = config.param;
	check_encoder(xeve_param_default(&settings), "initialize parameters");
	check_encoder(xeve_param_ppt(&settings, profile, preset, XEVE_TUNE_NONE), "set profile and preset");
	settings.w = image.width;
	settings.h = image.height;
	settings.threads = threads;
	settings.qp = qp;
	settings.codec_bit_depth = std::max(10, depth);
	const int chroma = gray ? XEVE_CF_YCBCR400 : XEVE_CF_YCBCR420;
	settings.cs = XEVE_CS_SET(chroma, settings.codec_bit_depth, 0);
	settings.fps = {1, 1};
	settings.keyint = 1;
	settings.bframes = 0;
	settings.lookahead = 0;
	settings.aq_mode = 0;
	settings.cutree = 0;
	settings.rc_type = XEVE_RC_CQP;
	settings.sei_cmd_info = 0;
	settings.video_signal_type_present_flag = 1;
	settings.colour_description_present_flag = 1;
	settings.colorprim = static_cast<int>(image.color.primaries);
	settings.transfer = static_cast<int>(image.color.transfer);
	settings.matrix_coefficients = static_cast<int>(image.color.matrix);
	settings.range = image.color.range == ColorRange::Full;
	if (!gray && image.color.chroma420Location) {
		settings.chroma_loc_info_present_flag = 1;
		settings.chroma_sample_loc_type_top_field = static_cast<int>(*image.color.chroma420Location);
		settings.chroma_sample_loc_type_bottom_field = settings.chroma_sample_loc_type_top_field;
	}
	settings.aspect_ratio_info_present_flag = 1;
	settings.sar = image.pixelAspectRatio.square() ? 1 : 255;
	settings.sar_width = image.pixelAspectRatio.width;
	settings.sar_height = image.pixelAspectRatio.height;

	XEVE_IMGB input{};
	input.cs = XEVE_CS_SET(chroma, depth, 0);
	input.np = gui::plane_count(image.format);
	const int sampleBytes = gui::bytes_per_sample(image.format);
	for (int p = 0; p < input.np; ++p) {
		const auto& plane = image.planes[p];
		const int width = gui::plane_width(image, p);
		const int height = gui::plane_height(image, p);
		const int rowBytes = width * sampleBytes;
		if (plane.strideBytes < rowBytes ||
		    plane.bytes.size() < std::size_t(plane.strideBytes) * (height - 1) + rowBytes)
			throw std::invalid_argument("Incomplete XEVE input plane");
		input.w[p] = input.aw[p] = width;
		input.h[p] = input.ah[p] = height;
		input.s[p] = plane.strideBytes;
		input.e[p] = height;
		// xeve_push copies the input planes into owned storage.
		input.a[p] = const_cast<uint8_t*>(plane.bytes.data());
	}
	const int alignedWidth = (image.width + 7) & ~7;
	const int alignedHeight = (image.height + 7) & ~7;
	std::vector<uint8_t> paddedGray;
	if (gray && (alignedWidth != image.width || alignedHeight != image.height)) {
		// XEVE's automatic crop uses 4:2:0 units. Supply the monochrome
		// padding and crop explicitly so that odd dimensions are preserved.
		settings.w = alignedWidth;
		settings.h = alignedHeight;
		settings.picture_cropping_flag = 1;
		settings.picture_crop_right_offset = alignedWidth - image.width;
		settings.picture_crop_bottom_offset = alignedHeight - image.height;
		const int stride = alignedWidth * sampleBytes;
		paddedGray.resize(std::size_t(stride) * alignedHeight);
		for (int y = 0; y < alignedHeight; ++y) {
			auto* row = paddedGray.data() + std::size_t(y) * stride;
			const auto* src = image.planes[0].bytes.data() +
				std::size_t(std::min(y, image.height - 1)) * image.planes[0].strideBytes;
			std::memcpy(row, src, image.width * sampleBytes);
			for (int x = image.width; x < alignedWidth; ++x)
				std::memcpy(row + x * sampleBytes, row + (image.width - 1) * sampleBytes, sampleBytes);
		}
		input.w[0] = input.aw[0] = alignedWidth;
		input.h[0] = input.ah[0] = input.e[0] = alignedHeight;
		input.s[0] = stride;
		input.a[0] = paddedGray.data();
	}
	check_encoder(xeve_param_check(&settings), "validate configuration");
	const auto capacity = std::max<std::size_t>(1024 * 1024, std::size_t(alignedWidth) * alignedHeight * 8);
	if (capacity > std::size_t(std::numeric_limits<int>::max()) / threads)
		throw std::invalid_argument("XEVE bitstream buffers exceed the size limit for the requested thread count");
	config.max_bs_buf_size = static_cast<int>(capacity);
	auto buffer = std::make_unique_for_overwrite<std::byte[]>(capacity);
	// XEVE initializes process-wide SIMD dispatch tables on each create.
	static std::mutex encoderMutex;
	const std::lock_guard lock(encoderMutex);
	int error = XEVE_OK;
	std::unique_ptr<void, decltype(&xeve_delete)> encoder(xeve_create(&config, &error), xeve_delete);
	if (!encoder) throw std::runtime_error("XEVE create failed (" + std::to_string(error) + ")");
	check_encoder(xeve_push(encoder.get(), &input), "push frame");
	int forceOutput = 1, size = sizeof(forceOutput);
	check_encoder(xeve_config(encoder.get(), XEVE_CFG_SET_FORCE_OUT, &forceOutput, &size), "flush input");
	XEVE_BITB output{};
	output.addr = buffer.get();
	output.bsize = config.max_bs_buf_size;
	XEVE_STAT stat{};
	check_encoder(xeve_encode(encoder.get(), &output, &stat), "encode still frame");
	if (stat.write <= 0 || stat.write > output.bsize || stat.stype != XEVE_ST_I || output.err)
		throw std::runtime_error("XEVE did not return a valid intra frame");
	EncodedImage result;
	result.hevcAnnexB.assign(buffer.get(), buffer.get() + stat.write);
	result.codedColor = image.color;
	return result;
}

namespace gui {

DecodeResult decode_evc_preview(const EncodedImage& encoded) {
	try {
		std::span<const std::byte> bytes = encoded.hevcAnnexB;
		if (bytes.empty()) throw std::runtime_error("EVC bitstream is empty");
		// XEVD initializes process-wide SIMD dispatch tables on each create.
		static std::mutex decoderMutex;
		const std::lock_guard lock(decoderMutex);
		XEVD_CDSC config{.threads=1};
		int error = XEVD_OK;
		std::unique_ptr<void, decltype(&xevd_delete)> decoder(xevd_create(&config, &error), xevd_delete);
		if (!decoder) throw std::runtime_error("XEVD create failed (" + std::to_string(error) + ")");
		std::array<std::optional<EvcSps>, 16> sequences;
		std::array<std::optional<uint32_t>, 64> pictures;
		const EvcSps* currentSps = nullptr;
		CodecTimer timer;
		while (!bytes.empty()) {
			if (bytes.size() < XEVD_NAL_UNIT_LENGTH_BYTE)
				throw std::runtime_error("Truncated EVC NAL length");
			uint32_t length = 0;
			for (const auto byte : bytes.first(XEVD_NAL_UNIT_LENGTH_BYTE))
				length = (length << 8) | std::to_integer<unsigned>(byte);
			bytes = bytes.subspan(XEVD_NAL_UNIT_LENGTH_BYTE);
			if (length < 3 || length > bytes.size() || length > std::numeric_limits<int>::max())
				throw std::runtime_error("Invalid EVC NAL length");
			const auto nal = bytes.first(length);
			bytes = bytes.subspan(length);
			const unsigned header = std::to_integer<unsigned>(nal[0]);
			if ((header & 0x80) || (header >> 1) == 0) throw std::runtime_error("Invalid EVC NAL header");
			const unsigned type = (header >> 1) - 1;
			EvcBits bits(nal.subspan(2));
			if (type == XEVD_NUT_SPS) {
				auto sps = read_evc_sps(bits);
				currentSps = &sequences[sps.id].emplace(std::move(sps));
			} else if (type == XEVD_NUT_PPS) {
				const auto ppsId = bits.ue();
				const auto spsId = bits.ue();
				if (ppsId >= pictures.size() || spsId >= sequences.size() || !sequences[spsId])
					throw std::runtime_error("Invalid EVC picture parameter set");
				pictures[ppsId] = spsId;
			} else if (type < XEVD_NUT_SPS) {
				const auto ppsId = bits.ue();
				if (ppsId >= pictures.size() || !pictures[ppsId])
					throw std::runtime_error("EVC slice is missing its picture parameter set");
			} else if (type == XEVD_NUT_APS && !currentSps) {
				throw std::runtime_error("EVC adaptation parameter set precedes its sequence parameter set");
			}

			XEVD_BITB input{};
			// XEVD reads the NAL directly. The length prefix stays outside its input.
			input.addr = const_cast<std::byte*>(nal.data());
			input.bsize = input.ssize = static_cast<int>(length);
			XEVD_STAT stat{};
			const int status = timer.measure([&] { return xevd_decode(decoder.get(), &input, &stat); });
			if (XEVD_FAILED(status))
				throw std::runtime_error("XEVD decode failed (" + std::to_string(status) + ")");
			if (stat.fnum < 0) continue;

			XEVD_IMGB* frame = nullptr;
			const int pulled = timer.measure([&] { return xevd_pull(decoder.get(), &frame); });
			if (XEVD_FAILED(pulled))
				throw std::runtime_error("XEVD output failed (" + std::to_string(pulled) + ")");
			if (!frame) continue;
			std::unique_ptr<XEVD_IMGB, decltype(frame->release)> picture(frame, frame->release);
			const auto ppsId = frame->imgb_active_pps_id;
			const EvcSps* sps = currentSps;
			if (ppsId >= 0 && std::size_t(ppsId) < pictures.size() && pictures[ppsId])
				sps = &*sequences[*pictures[ppsId]];
			if (!sps) throw std::runtime_error("EVC frame is missing its sequence parameter set");
			DecodeResult result;
			result.image = copy_evc_picture(*picture, *sps);
			result.codecSeconds = timer.seconds();
			return result;
		}
		throw std::runtime_error("EVC bitstream did not produce a decoded picture");
	} catch (const std::exception& e) {
		DecodeResult result;
		result.error = e.what();
		return result;
	}
}

} // namespace gui
} // namespace codec_gui
