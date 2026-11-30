/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SVG_ICON_RENDERER_H
#define SVG_ICON_RENDERER_H


#include <SupportDefs.h>

#include "IconBuild.h"


class BBitmap;


_BEGIN_ICON_NAMESPACE


/*!	Vector icon data comes in two formats: HVIF, and SVG. An SVG icon is
	either the SVG document itself (plain, or gzip compressed as in .svgz
	files), or a reference to an SVG or SVGZ file: a
	"file://" URL with an absolute path (percent escapes allowed), used for
	icons too large for an attribute and for icons that live in an icon
	theme. Nothing is converted to HVIF; the SVG is rendered directly at the
	size of the bitmap.
*/

// Whether the data is an SVG document or a reference to one.
bool		IsSVGIconData(const uint8* data, size_t size);

// Renders SVG icon data (document or reference) into a B_RGBA32 or B_RGB32
// bitmap, scaled to fit and centred, premultiplied like the HVIF renderer's
// output.
status_t	RenderSVGIcon(const uint8* data, size_t size, BBitmap* bitmap);


_END_ICON_NAMESPACE


#endif	// SVG_ICON_RENDERER_H
