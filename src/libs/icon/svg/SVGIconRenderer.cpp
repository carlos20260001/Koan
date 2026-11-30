/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SVGIconRenderer.h"

#include <algorithm>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <Bitmap.h>
#include <String.h>

#include <agg_array.h>
#include <agg_conv_curve.h>
#include <agg_conv_dash.h>
#include <agg_conv_stroke.h>
#include <agg_conv_transform.h>
#include <agg_gamma_lut.h>
#include <agg_path_storage.h>
#include <agg_pixfmt_rgba.h>
#include <agg_rasterizer_scanline_aa.h>
#include <agg_renderer_base.h>
#include <agg_renderer_scanline.h>
#include <agg_rendering_buffer.h>
#include <agg_scanline_u.h>
#include <agg_span_allocator.h>
#include <agg_span_gradient.h>
#include <agg_span_interpolator_linear.h>
#include <agg_trans_affine.h>

// The parser stays private to libbe: Icon-O-Matic links its own copy. The
// C headers nanosvg includes are included above, outside the hidden scope.
#pragma GCC visibility push(hidden)
#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"
#pragma GCC visibility pop


_BEGIN_ICON_NAMESPACE


namespace {

// The largest SVG document read, inline or from a referenced file.
const size_t kMaxSVGSize = 1024 * 1024;
const char kReferencePrefix[] = "file://";
// Gradient space [0, 1] is scaled to [0, kGradientScale] for AGG's integer
// gradient functions.
const double kGradientScale = 256.0;

typedef agg::gamma_lut<agg::int8u, agg::int8u> GammaTable;
typedef agg::pixfmt_bgra32_pre PixelFormatPre;
typedef agg::pixfmt_bgra32 PixelFormat;
typedef agg::renderer_base<PixelFormatPre> BaseRenderer;
typedef agg::rasterizer_scanline_aa<> Rasterizer;
typedef agg::span_interpolator_linear<> Interpolator;
typedef agg::pod_auto_array<agg::rgba8, 256> ColorLUT;


const GammaTable&
gamma_table()
{
	// The HVIF renderer's gamma, so both kinds of icons blend alike.
	static const GammaTable table(2.2);
	return table;
}


const uint8*
skip_space(const uint8* data, const uint8* end)
{
	if (end - data >= 3 && data[0] == 0xef && data[1] == 0xbb
		&& data[2] == 0xbf) {
		data += 3;
	}
	while (data < end && (*data == ' ' || *data == '\t' || *data == '\n'
			|| *data == '\r')) {
		data++;
	}
	return data;
}


bool
contains(const uint8* data, size_t size, const char* needle)
{
	size_t length = strlen(needle);
	for (size_t i = 0; i + length <= size; i++) {
		if (memcmp(data + i, needle, length) == 0)
			return true;
	}
	return false;
}


bool
is_svg_document(const uint8* data, size_t size)
{
	const uint8* end = data + size;
	const uint8* start = skip_space(data, end);
	return start < end && *start == '<'
		&& contains(start, end - start, "<svg");
}


bool
is_gzip(const uint8* data, size_t size)
{
	return size >= 18 && data[0] == 0x1f && data[1] == 0x8b;
}


// Inflates a gzip stream (an .svgz icon) into a NUL-terminated buffer of at
// most kMaxSVGSize bytes.
status_t
inflate_gzip(const uint8* data, size_t size, char*& _text, size_t& _size)
{
	z_stream stream;
	memset(&stream, 0, sizeof(stream));
	if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK)
		return B_NO_MEMORY;

	size_t capacity = 64 * 1024;
	char* text = (char*)malloc(capacity + 1);
	if (text == NULL) {
		inflateEnd(&stream);
		return B_NO_MEMORY;
	}

	stream.next_in = const_cast<Bytef*>(data);
	stream.avail_in = (uInt)size;
	size_t total = 0;
	int result = Z_OK;
	while (result == Z_OK) {
		if (total == capacity) {
			if (capacity >= kMaxSVGSize)
				break;
			capacity = std::min(capacity * 2, kMaxSVGSize);
			char* grown = (char*)realloc(text, capacity + 1);
			if (grown == NULL)
				break;
			text = grown;
		}
		stream.next_out = (Bytef*)text + total;
		stream.avail_out = (uInt)(capacity - total);
		result = inflate(&stream, Z_NO_FLUSH);
		total = capacity - stream.avail_out;
	}
	inflateEnd(&stream);

	if (result != Z_STREAM_END || total == 0) {
		free(text);
		return B_BAD_DATA;
	}
	text[total] = '\0';
	_text = text;
	_size = total;
	return B_OK;
}


// The SVG document of inline or file data: plain, or gzip compressed.
status_t
svg_text(const uint8* data, size_t size, char*& _text, size_t& _size)
{
	char* text = NULL;
	size_t textSize = 0;
	if (is_gzip(data, size)) {
		status_t error = inflate_gzip(data, size, text, textSize);
		if (error != B_OK)
			return error;
	} else {
		if (size > kMaxSVGSize)
			return B_BAD_DATA;
		text = (char*)malloc(size + 1);
		if (text == NULL)
			return B_NO_MEMORY;
		memcpy(text, data, size);
		text[size] = '\0';
		textSize = size;
	}

	if (!is_svg_document((const uint8*)text, textSize)) {
		free(text);
		return B_BAD_DATA;
	}
	_text = text;
	_size = textSize;
	return B_OK;
}


bool
is_svg_reference(const uint8* data, size_t size)
{
	size_t length = sizeof(kReferencePrefix) - 1;
	return size > length + 1 && memcmp(data, kReferencePrefix, length) == 0
		&& data[length] == '/';
}


int
hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}


// The path of a "file://" reference, with percent escapes decoded.
status_t
reference_path(const uint8* data, size_t size, BString& path)
{
	const char* p = (const char*)data + sizeof(kReferencePrefix) - 1;
	const char* end = (const char*)data + size;
	// trailing NULs and line ends from tools that write C strings
	while (end > p && (end[-1] == '\0' || end[-1] == '\n' || end[-1] == '\r'
			|| end[-1] == ' ')) {
		end--;
	}

	path.Truncate(0);
	for (; p < end; p++) {
		char c = *p;
		if (c == '%' && end - p >= 3) {
			int high = hex_value(p[1]);
			int low = hex_value(p[2]);
			if (high < 0 || low < 0)
				return B_BAD_DATA;
			c = (char)(high * 16 + low);
			p += 2;
		}
		if (c == '\0' || c == '\n')
			return B_BAD_DATA;
		path.Append(c, 1);
	}
	return path.Length() > 1 ? B_OK : B_BAD_DATA;
}


// Reads the referenced SVG document (.svg or .svgz); it must be a document
// itself, not another reference.
status_t
read_referenced_svg(const uint8* data, size_t size, char*& _text,
	size_t& _size)
{
	BString path;
	status_t error = reference_path(data, size, path);
	if (error != B_OK)
		return error;

	int fd = open(path.String(), O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
	if (fd < 0)
		return errno != 0 ? -errno : B_ENTRY_NOT_FOUND;

	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0
		|| (size_t)st.st_size > kMaxSVGSize) {
		close(fd);
		return B_BAD_DATA;
	}

	uint8* raw = (uint8*)malloc((size_t)st.st_size);
	if (raw == NULL) {
		close(fd);
		return B_NO_MEMORY;
	}

	size_t total = 0;
	while (total < (size_t)st.st_size) {
		ssize_t bytesRead = read(fd, raw + total, (size_t)st.st_size - total);
		if (bytesRead < 0 && errno == EINTR)
			continue;
		if (bytesRead <= 0)
			break;
		total += bytesRead;
	}
	close(fd);

	// a document, plain or compressed, never another reference
	error = total > 0 ? svg_text(raw, total, _text, _size) : B_BAD_DATA;
	free(raw);
	return error;
}


agg::rgba8
svg_color(unsigned int color, float opacity)
{
	// nanosvg packs colours as 0xAABBGGRR
	const GammaTable& gamma = gamma_table();
	float alpha = ((color >> 24) & 0xff) * opacity;
	agg::rgba8 result(gamma.dir(color & 0xff), gamma.dir((color >> 8) & 0xff),
		gamma.dir((color >> 16) & 0xff),
		(agg::int8u)(alpha < 0 ? 0 : alpha > 255 ? 255 : alpha + 0.5f));
	result.premultiply();
	return result;
}


void
build_lut(const NSVGgradient* gradient, float opacity, ColorLUT& lut)
{
	int count = gradient->nstops;
	for (unsigned i = 0; i < lut.size(); i++) {
		float t = i / (float)(lut.size() - 1);
		if (count <= 0) {
			lut[i] = agg::rgba8(0, 0, 0, 0);
			continue;
		}

		const NSVGgradientStop* stops = gradient->stops;
		if (count == 1 || t <= stops[0].offset) {
			lut[i] = svg_color(stops[0].color, opacity);
			continue;
		}
		if (t >= stops[count - 1].offset) {
			lut[i] = svg_color(stops[count - 1].color, opacity);
			continue;
		}

		int stop = 1;
		while (stop < count - 1 && stops[stop].offset < t)
			stop++;
		const NSVGgradientStop& a = stops[stop - 1];
		const NSVGgradientStop& b = stops[stop];
		float range = b.offset - a.offset;
		float f = range > 0 ? (t - a.offset) / range : 0;

		unsigned int mixed = 0;
		for (int shift = 0; shift < 32; shift += 8) {
			float ca = (a.color >> shift) & 0xff;
			float cb = (b.color >> shift) & 0xff;
			mixed |= ((unsigned int)(ca + (cb - ca) * f + 0.5f) & 0xff)
				<< shift;
		}
		lut[i] = svg_color(mixed, opacity);
	}
}


template<class GradientFunction>
void
render_gradient(Rasterizer& rasterizer, BaseRenderer& base,
	Interpolator& interpolator, const GradientFunction& function,
	const ColorLUT& lut)
{
	typedef agg::span_gradient<agg::rgba8, Interpolator, GradientFunction,
		ColorLUT> SpanGenerator;

	agg::scanline_u8 scanline;
	agg::span_allocator<agg::rgba8> allocator;
	SpanGenerator generator(interpolator, function, lut, 0, kGradientScale);
	agg::render_scanlines_aa(rasterizer, scanline, base, allocator, generator);
}


template<class GradientFunction>
void
render_spread(Rasterizer& rasterizer, BaseRenderer& base,
	Interpolator& interpolator, const GradientFunction& function, char spread,
	const ColorLUT& lut)
{
	switch (spread) {
		case NSVG_SPREAD_REFLECT:
		{
			agg::gradient_reflect_adaptor<GradientFunction> adaptor(function);
			render_gradient(rasterizer, base, interpolator, adaptor, lut);
			break;
		}
		case NSVG_SPREAD_REPEAT:
		{
			agg::gradient_repeat_adaptor<GradientFunction> adaptor(function);
			render_gradient(rasterizer, base, interpolator, adaptor, lut);
			break;
		}
		default:
			render_gradient(rasterizer, base, interpolator, function, lut);
			break;
	}
}


void
render_paint(Rasterizer& rasterizer, BaseRenderer& base,
	const NSVGpaint& paint, float opacity, const agg::trans_affine& transform)
{
	if (paint.type == NSVG_PAINT_COLOR) {
		agg::scanline_u8 scanline;
		agg::render_scanlines_aa_solid(rasterizer, scanline, base,
			svg_color(paint.color, opacity));
		return;
	}

	if ((paint.type != NSVG_PAINT_LINEAR_GRADIENT
			&& paint.type != NSVG_PAINT_RADIAL_GRADIENT)
		|| paint.gradient == NULL) {
		return;
	}

	const NSVGgradient* gradient = paint.gradient;

	// pixel -> user space -> gradient space ([0, 1] along y for linear
	// gradients, the unit circle for radial ones), scaled for AGG; nanosvg's
	// matrix is already the user to gradient space one
	agg::trans_affine toGradient(transform);
	toGradient.invert();
	toGradient *= agg::trans_affine(gradient->xform[0], gradient->xform[1],
		gradient->xform[2], gradient->xform[3], gradient->xform[4],
		gradient->xform[5]);
	toGradient *= agg::trans_affine_scaling(kGradientScale);
	Interpolator interpolator(toGradient);

	ColorLUT lut;
	build_lut(gradient, opacity, lut);

	if (paint.type == NSVG_PAINT_LINEAR_GRADIENT) {
		agg::gradient_y function;
		render_spread(rasterizer, base, interpolator, function,
			gradient->spread, lut);
	} else {
		agg::gradient_circle function;
		render_spread(rasterizer, base, interpolator, function,
			gradient->spread, lut);
	}
}


void
add_paths(const NSVGshape* shape, agg::path_storage& storage)
{
	for (const NSVGpath* path = shape->paths; path != NULL;
			path = path->next) {
		if (path->npts < 1)
			continue;
		storage.move_to(path->pts[0], path->pts[1]);
		for (int i = 0; i + 3 < path->npts; i += 3) {
			const float* p = &path->pts[i * 2];
			storage.curve4(p[2], p[3], p[4], p[5], p[6], p[7]);
		}
		if (path->closed)
			storage.close_polygon();
	}
}


template<class Stroke>
void
configure_stroke(Stroke& stroke, const NSVGshape* shape, double scale)
{
	stroke.width(shape->strokeWidth);
	switch (shape->strokeLineJoin) {
		case NSVG_JOIN_ROUND:
			stroke.line_join(agg::round_join);
			break;
		case NSVG_JOIN_BEVEL:
			stroke.line_join(agg::bevel_join);
			break;
		default:
			stroke.line_join(agg::miter_join);
			break;
	}
	switch (shape->strokeLineCap) {
		case NSVG_CAP_ROUND:
			stroke.line_cap(agg::round_cap);
			break;
		case NSVG_CAP_SQUARE:
			stroke.line_cap(agg::square_cap);
			break;
		default:
			stroke.line_cap(agg::butt_cap);
			break;
	}
	stroke.miter_limit(shape->miterLimit);
	stroke.approximation_scale(scale);
}


void
render_shape(Rasterizer& rasterizer, BaseRenderer& base,
	const NSVGshape* shape, const agg::trans_affine& transform, double scale)
{
	agg::path_storage storage;
	add_paths(shape, storage);

	typedef agg::conv_curve<agg::path_storage> Curve;
	Curve curve(storage);
	curve.approximation_scale(scale);

	if (shape->fill.type != NSVG_PAINT_NONE) {
		agg::conv_transform<Curve> transformed(curve, transform);
		rasterizer.reset();
		rasterizer.filling_rule(shape->fillRule == NSVG_FILLRULE_EVENODD
			? agg::fill_even_odd : agg::fill_non_zero);
		rasterizer.add_path(transformed);
		render_paint(rasterizer, base, shape->fill, shape->opacity,
			transform);
	}

	if (shape->stroke.type == NSVG_PAINT_NONE || shape->strokeWidth <= 0)
		return;

	rasterizer.reset();
	rasterizer.filling_rule(agg::fill_non_zero);

	if (shape->strokeDashCount > 0) {
		typedef agg::conv_dash<Curve> Dash;
		typedef agg::conv_stroke<Dash> Stroke;
		Dash dash(curve);
		// an odd dash list is repeated to make it even (SVG 1.1, 11.4)
		int count = shape->strokeDashCount;
		int total = count % 2 != 0 ? count * 2 : count;
		for (int i = 0; i + 1 < total; i += 2) {
			dash.add_dash(shape->strokeDashArray[i % count],
				shape->strokeDashArray[(i + 1) % count]);
		}
		dash.dash_start(shape->strokeDashOffset);
		Stroke stroke(dash);
		configure_stroke(stroke, shape, scale);
		agg::conv_transform<Stroke> transformed(stroke, transform);
		rasterizer.add_path(transformed);
	} else {
		typedef agg::conv_stroke<Curve> Stroke;
		Stroke stroke(curve);
		configure_stroke(stroke, shape, scale);
		agg::conv_transform<Stroke> transformed(stroke, transform);
		rasterizer.add_path(transformed);
	}

	render_paint(rasterizer, base, shape->stroke, shape->opacity, transform);
}

}	// namespace


bool
IsSVGIconData(const uint8* data, size_t size)
{
	if (data == NULL || size == 0)
		return false;
	// gzip is no HVIF either: an .svgz document
	return is_svg_reference(data, size) || is_gzip(data, size)
		|| is_svg_document(data, size);
}


status_t
RenderSVGIcon(const uint8* data, size_t size, BBitmap* bitmap)
{
	if (data == NULL || size == 0 || bitmap == NULL)
		return B_BAD_VALUE;
	if (bitmap->InitCheck() != B_OK || bitmap->Bits() == NULL)
		return B_NO_INIT;
	if (bitmap->ColorSpace() != B_RGBA32 && bitmap->ColorSpace() != B_RGB32)
		return B_BAD_VALUE;

	char* text = NULL;
	size_t textSize = 0;
	if (is_svg_reference(data, size)) {
		status_t error = read_referenced_svg(data, size, text, textSize);
		if (error != B_OK)
			return error;
	} else {
		status_t error = svg_text(data, size, text, textSize);
		if (error != B_OK)
			return error;
	}

	// nanosvg parses in place and keeps nothing of the text
	NSVGimage* image = nsvgParse(text, "px", 96.0f);
	free(text);
	if (image == NULL)
		return B_BAD_DATA;
	if (image->shapes == NULL || image->width <= 0 || image->height <= 0) {
		nsvgDelete(image);
		return B_BAD_DATA;
	}

	const int32 width = bitmap->Bounds().IntegerWidth() + 1;
	const int32 height = bitmap->Bounds().IntegerHeight() + 1;

	agg::rendering_buffer buffer((agg::int8u*)bitmap->Bits(), width, height,
		bitmap->BytesPerRow());
	PixelFormatPre pixelFormat(buffer);
	BaseRenderer base(pixelFormat);
	base.clear(agg::rgba8(0, 0, 0, 0));

	// fit the document's canvas into the bitmap, centred
	double scale = std::min(width / (double)image->width,
		height / (double)image->height);
	agg::trans_affine transform;
	transform *= agg::trans_affine_scaling(scale);
	transform *= agg::trans_affine_translation(
		(width - image->width * scale) / 2.0,
		(height - image->height * scale) / 2.0);

	Rasterizer rasterizer;
	rasterizer.gamma(agg::gamma_none());
	for (const NSVGshape* shape = image->shapes; shape != NULL;
			shape = shape->next) {
		if ((shape->flags & NSVG_FLAGS_VISIBLE) == 0 || shape->opacity <= 0)
			continue;
		render_shape(rasterizer, base, shape, transform, scale);
	}

	nsvgDelete(image);

	// back from linear light, as IconRenderer does
	PixelFormat plainFormat(buffer);
	plainFormat.apply_gamma_inv(gamma_table());

	return B_OK;
}


_END_ICON_NAMESPACE
