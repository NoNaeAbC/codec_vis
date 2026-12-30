#define _POSIX_C_SOURCE 200809L
#include "dav2d_bridge.h"

#include <errno.h>
#include <time.h>
#include <dav2d/common.h>
#include <dav2d/data.h>
#include <dav2d/dav2d.h>

#include <dav2d/headers.h>
#include <dav2d/picture.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Both the old 4:2:0-only build and newer snapshots report version 0.0.1.
// Probe actual SVT-AV2 v0.1 sequence headers (96x64, 8-bit, preset 5).
int codec_vis_dav2d_supports_chroma(int subsampling) {
	static const uint8_t seq422[] = {
		0x15, 0x04, 0x8c, 0x02, 0x20, 0x01, 0x96, 0xff, 0xe0, 0x98, 0xe2,
		0x19, 0x84, 0xe6, 0x2c, 0xac, 0x0f, 0xb5, 0x37, 0x28, 0x5a, 0x20,
	};
	static const uint8_t seq444[] = {
		0x15, 0x04, 0x90, 0x06, 0x80, 0x06, 0x5b, 0xff, 0x82, 0x63, 0x88,
		0x66, 0x13, 0x98, 0xb2, 0xb0, 0x3e, 0xd4, 0xdc, 0xa1, 0x68, 0x80,
	};
	Dav2dSequenceHeader header;
	if (subsampling == 422)
		return dav2d_parse_sequence_header(&header, seq422, sizeof(seq422)) == 0 &&
		       header.layout == DAV2D_PIXEL_LAYOUT_I422;
	if (subsampling == 444)
		return dav2d_parse_sequence_header(&header, seq444, sizeof(seq444)) == 0 &&
		       header.layout == DAV2D_PIXEL_LAYOUT_I444;
	return subsampling == 420;
}

static void set_error(char* output, size_t size, const char* operation, int code) {
	if (output == NULL || size == 0) return;
	if (code < 0) snprintf(output, size, "%s: %s", operation, strerror(-code));
	else snprintf(output, size, "%s", operation);
}

void codec_vis_dav2d_picture_free(CodecVisDav2dPicture* picture) {
	if (picture == NULL) return;
	for (int plane = 0; plane < 3; ++plane) {
		free(picture->planes[plane]);
		picture->planes[plane] = NULL;
		picture->strides[plane] = 0;
	}
}

static int copy_picture(const Dav2dPicture* source, CodecVisDav2dPicture* output, char* error, size_t error_size) {
	output->width = source->p.w;
	output->height = source->p.h;
	output->subsampling = source->p.layout == DAV2D_PIXEL_LAYOUT_I420 ? 420 :
	                      source->p.layout == DAV2D_PIXEL_LAYOUT_I422 ? 422 : 444;
	output->chroma_position = source->ci && source->ci->chroma_sample_position_present ?
	                          source->ci->chr[0] : DAV2D_CHR_UNKNOWN;
	output->bit_depth = source->p.bpc;
	output->color_primaries = source->ci ? source->ci->color.pri : 2;
	output->transfer = source->ci ? source->ci->color.trc : 2;
	output->matrix = source->ci ? source->ci->color.mtrx : 2;
	output->full_range = source->ci ? source->ci->color.range : 0;
	const int sample_bytes = source->p.bpc > 8 ? 2 : 1;
	const int plane_count = source->p.layout == DAV2D_PIXEL_LAYOUT_I400 ? 1 : 3;
	for (int plane = 0; plane < plane_count; ++plane) {
		const int width = plane == 0 || source->p.layout == DAV2D_PIXEL_LAYOUT_I444 ? source->p.w : (source->p.w + 1) / 2;
		const int height = plane == 0 || source->p.layout == DAV2D_PIXEL_LAYOUT_I444 || source->p.layout == DAV2D_PIXEL_LAYOUT_I422 ? source->p.h : (source->p.h + 1) / 2;
		const int row_bytes = width * sample_bytes;
		const ptrdiff_t source_stride = plane == 0 ? source->stride[0] : source->stride[1];
		if (source->data[plane] == NULL || labs(source_stride) < row_bytes) {
			set_error(error, error_size, "dav2d returned an incomplete plane", 0);
			codec_vis_dav2d_picture_free(output);
			return -1;
		}
		output->planes[plane] = malloc((size_t)row_bytes * (size_t)height);
		if (output->planes[plane] == NULL) {
			set_error(error, error_size, "allocating decoded AV2 plane failed", -ENOMEM);
			codec_vis_dav2d_picture_free(output);
			return -1;
		}
		output->strides[plane] = row_bytes;
		for (int y = 0; y < height; ++y) {
			memcpy(output->planes[plane] + (size_t)y * (size_t)row_bytes,
			       (const uint8_t*)source->data[plane] + (ptrdiff_t)y * source_stride,
			       (size_t)row_bytes);
		}
	}
	return 0;
}

// dav2d 0.0.1 can crash on monochrome images. Check the actual frame layout
// before reconstruction, including when a packet contains multiple headers.
static int allocate_color_picture(Dav2dPicture* picture, void* cookie) {
	if (picture->p.layout == DAV2D_PIXEL_LAYOUT_I400) {
		*(int*)cookie = 1;
		return DAV2D_ERR(EINVAL);
	}
	const size_t alignment = DAV2D_PICTURE_ALIGNMENT;
	const size_t width = ((size_t)picture->p.w + 127) & ~(size_t)127;
	const size_t height = ((size_t)picture->p.h + 127) & ~(size_t)127;
	const size_t stride = width * (picture->p.bpc > 8 ? 2 : 1);
	const size_t uv_stride = picture->p.layout == DAV2D_PIXEL_LAYOUT_I444 ? stride : stride / 2;
	const size_t uv_height = picture->p.layout == DAV2D_PIXEL_LAYOUT_I420 ? height / 2 : height;
	const size_t y_size = stride * height + alignment;
	const size_t uv_size = uv_stride * uv_height + alignment;
	uint8_t* data = aligned_alloc(alignment, y_size + 2 * uv_size);
	if (!data) return DAV2D_ERR(ENOMEM);
	picture->data[0] = data;
	picture->data[1] = data + y_size;
	picture->data[2] = data + y_size + uv_size;
	picture->stride[0] = stride;
	picture->stride[1] = uv_stride;
	return 0;
}

static void release_color_picture(Dav2dPicture* picture, void* cookie) {
	(void)cookie;
	free(picture->data[0]);
}

int codec_vis_dav2d_decode(const uint8_t* bytes, size_t size, CodecVisDav2dPicture* output, char* error, size_t error_size) {
	if (bytes == NULL || size == 0 || output == NULL) {
		set_error(error, error_size, "invalid dav2d input", -EINVAL);
		return -1;
	}
	memset(output, 0, sizeof(*output));
	int monochrome = 0;
	Dav2dSettings settings;
	dav2d_default_settings(&settings);
	settings.allocator = (Dav2dPicAllocator){
		.cookie = &monochrome,
		.alloc_picture_callback = allocate_color_picture,
		.release_picture_callback = release_color_picture,
	};
	settings.n_threads = 1;
	settings.max_frame_delay = 1;
	settings.apply_grain = 0;
	settings.strict_std_compliance = 1;
	Dav2dContext* context = NULL;
	int result = dav2d_open(&context, &settings);
	if (result < 0) {
		set_error(error, error_size, "dav2d_open failed", result);
		return -1;
	}
	Dav2dData data = {0};
	uint8_t* destination = dav2d_data_create(&data, size);
	if (destination == NULL) {
		set_error(error, error_size, "dav2d input allocation failed", -ENOMEM);
		dav2d_close(&context);
		return -1;
	}
	memcpy(destination, bytes, size);
	Dav2dPicture picture = {0};
	struct timespec start, end;
	clock_gettime(CLOCK_MONOTONIC, &start);
	while (data.sz > 0) {
		result = dav2d_send_data(context, &data);
		if (result == DAV2D_ERR(EAGAIN)) {
			result = dav2d_get_picture(context, &picture);
			if (result == 0) goto have_picture;
			if (result != DAV2D_ERR(EAGAIN)) goto fail_picture;
			continue;
		}
		if (result < 0) {
			set_error(error, error_size, "dav2d_send_data failed", result);
			goto fail;
		}
	}
	(void)dav2d_send_data(context, NULL);
	for (;;) {
		result = dav2d_get_picture(context, &picture);
		if (result == 0) break;
		if (result == DAV2D_ERR(EAGAIN) || result == DAV2D_EOF) {
			set_error(error, error_size, "dav2d produced no picture", 0);
			goto fail;
		}
		goto fail_picture;
	}
have_picture:
	clock_gettime(CLOCK_MONOTONIC, &end);
	output->codec_seconds = (end.tv_sec - start.tv_sec) + (end.tv_nsec - start.tv_nsec) * 1e-9;
	result = copy_picture(&picture, output, error, error_size);
	dav2d_picture_unref(&picture);
	dav2d_data_unref(&data);
	dav2d_close(&context);
	return result;
fail_picture:
	set_error(error, error_size, "dav2d_get_picture failed", result);
fail:
	if (monochrome) set_error(error, error_size, "Monochrome AV2 is unsupported by this dav2d build", 0);
	dav2d_data_unref(&data);
	dav2d_close(&context);
	return -1;
}
