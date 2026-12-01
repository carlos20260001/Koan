/*
 * C entry points for as-drawing-engine: app_server's DrawingEngine, one
 * function per member function used. The engine itself comes from a
 * subclass's binding (as-bitmap-drawing-engine, later the screen's).
 *
 * BRect and BPoint have user-defined copy constructors, so the C++ ABI
 * passes them by hidden reference, not in registers as a C struct of the
 * same members would go: every one crosses here by pointer.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <type_traits>
#include <string.h>

#include <AffineTransform.h>
#include <GradientConic.h>
#include <GradientDiamond.h>
#include <GradientLinear.h>
#include <GradientRadial.h>
#include <GradientRadialFocus.h>
#include <Region.h>

#include "DrawingEngine.h"
#include "ServerFont.h"


struct as_gradient_stop {
	rgb_color	color;
	float		offset;
};

struct as_gradient {
	int32					type;
	int32					stop_count;
	const as_gradient_stop*	stops;
	float					params[5];
};


static BGradient*
make_gradient(const as_gradient& g)
{
	const float* p = g.params;
	BGradient* gradient;
	switch (g.type) {
		case BGradient::TYPE_LINEAR:
			gradient = new(std::nothrow) BGradientLinear(BPoint(p[0], p[1]),
				BPoint(p[2], p[3]));
			break;
		case BGradient::TYPE_RADIAL:
			gradient = new(std::nothrow) BGradientRadial(BPoint(p[0], p[1]),
				p[2]);
			break;
		case BGradient::TYPE_RADIAL_FOCUS:
			gradient = new(std::nothrow) BGradientRadialFocus(
				BPoint(p[0], p[1]), p[4], BPoint(p[2], p[3]));
			break;
		case BGradient::TYPE_DIAMOND:
			gradient = new(std::nothrow) BGradientDiamond(BPoint(p[0], p[1]));
			break;
		case BGradient::TYPE_CONIC:
			gradient = new(std::nothrow) BGradientConic(BPoint(p[0], p[1]),
				p[2]);
			break;
		default:
			gradient = new(std::nothrow) BGradient();
			break;
	}
	if (gradient == NULL)
		return NULL;
	for (int32 i = 0; i < g.stop_count; i++) {
		gradient->AddColorStop(BGradient::ColorStop(g.stops[i].color,
			g.stops[i].offset), i);
	}
	return gradient;
}


// Types passed by value must be plain C structs to the calling convention:
// a trivial copy constructor and destructor (a user operator=, as
// rgb_color has, does not matter). BRect and BPoint are not; they go by
// pointer.
static_assert(std::is_trivially_copy_constructible<rgb_color>::value
		&& std::is_trivially_destructible<rgb_color>::value,
	"rgb_color is passed by value: it must cross the C ABI as a plain struct");


extern "C" {

bool as_drawing_engine_lock_parallel(DrawingEngine* e) { return e->LockParallelAccess(); }
void as_drawing_engine_unlock_parallel(DrawingEngine* e) { e->UnlockParallelAccess(); }
bool as_drawing_engine_lock_exclusive(DrawingEngine* e) { return e->LockExclusiveAccess(); }
void as_drawing_engine_unlock_exclusive(DrawingEngine* e) { e->UnlockExclusiveAccess(); }

void
as_drawing_engine_constrain_clipping(DrawingEngine* e, const BRegion* region)
{
	e->ConstrainClippingRegion(region);
}

void as_drawing_engine_set_high_color(DrawingEngine* e, rgb_color c) { e->SetHighColor(c); }
void as_drawing_engine_set_low_color(DrawingEngine* e, rgb_color c) { e->SetLowColor(c); }
void as_drawing_engine_set_pen_size(DrawingEngine* e, float size) { e->SetPenSize(size); }

void
as_drawing_engine_set_stroke_mode(DrawingEngine* e, int32 cap, int32 join,
	float miterLimit)
{
	e->SetStrokeMode((cap_mode)cap, (join_mode)join, miterLimit);
}

void as_drawing_engine_set_fill_rule(DrawingEngine* e, int32 rule) { e->SetFillRule(rule); }

void
as_drawing_engine_set_pattern(DrawingEngine* e, const uint8* data)
{
	pattern p;
	memcpy(p.data, data, sizeof(p.data));
	e->SetPattern(p);
}

void
as_drawing_engine_set_drawing_mode(DrawingEngine* e, int32 mode)
{
	e->SetDrawingMode((drawing_mode)mode);
}

void
as_drawing_engine_set_blending_mode(DrawingEngine* e, int32 source,
	int32 function)
{
	e->SetBlendingMode((source_alpha)source, (alpha_function)function);
}

void
as_drawing_engine_set_font(DrawingEngine* e, const ServerFont* font)
{
	e->SetFont(*font);
}

void
as_drawing_engine_set_transform(DrawingEngine* e, const double* m,
	int32 xOffset, int32 yOffset)
{
	e->SetTransform(BAffineTransform(m[0], m[1], m[2], m[3], m[4], m[5]),
		xOffset, yOffset);
}

void as_drawing_engine_invert_rect(DrawingEngine* e, const BRect* r) { e->InvertRect(*r); }

void
as_drawing_engine_fill_rect_color(DrawingEngine* e, const BRect* r, rgb_color c)
{
	e->FillRect(*r, c);
}

void as_drawing_engine_fill_rect(DrawingEngine* e, const BRect* r) { e->FillRect(*r); }

void
as_drawing_engine_stroke_rect_color(DrawingEngine* e, const BRect* r, rgb_color c)
{
	e->StrokeRect(*r, c);
}

void as_drawing_engine_stroke_rect(DrawingEngine* e, const BRect* r) { e->StrokeRect(*r); }

void
as_drawing_engine_fill_region_color(DrawingEngine* e, BRegion* region,
	rgb_color c)
{
	e->FillRegion(*region, c);
}

void
as_drawing_engine_fill_region(DrawingEngine* e, BRegion* region)
{
	e->FillRegion(*region);
}

void
as_drawing_engine_stroke_line_color(DrawingEngine* e, const BPoint* a, const BPoint* b,
	rgb_color c)
{
	e->StrokeLine(*a, *b, c);
}

void
as_drawing_engine_stroke_line(DrawingEngine* e, const BPoint* a, const BPoint* b)
{
	e->StrokeLine(*a, *b);
}

void
as_drawing_engine_stroke_point(DrawingEngine* e, const BPoint* p, rgb_color c)
{
	e->StrokePoint(*p, c);
}

void
as_drawing_engine_draw_ellipse(DrawingEngine* e, const BRect* r, bool filled)
{
	e->DrawEllipse(*r, filled);
}

void
as_drawing_engine_draw_arc(DrawingEngine* e, const BRect* r, float angle, float span,
	bool filled)
{
	e->DrawArc(*r, angle, span, filled);
}

void
as_drawing_engine_draw_round_rect(DrawingEngine* e, const BRect* r, float xRadius,
	float yRadius, bool filled)
{
	e->DrawRoundRect(*r, xRadius, yRadius, filled);
}

void
as_drawing_engine_draw_bezier(DrawingEngine* e, BPoint* points, bool filled)
{
	e->DrawBezier(points, filled);
}

void
as_drawing_engine_draw_polygon(DrawingEngine* e, BPoint* points, int32 count,
	const BRect* bounds, bool filled, bool closed)
{
	e->DrawPolygon(points, count, *bounds, filled, closed);
}

void
as_drawing_engine_draw_triangle(DrawingEngine* e, BPoint* points,
	const BRect* bounds, bool filled)
{
	e->DrawTriangle(points, *bounds, filled);
}

void
as_drawing_engine_draw_shape(DrawingEngine* e, const BRect* bounds, int32 opCount,
	const uint32* ops, int32 pointCount, const BPoint* points, bool filled,
	const BPoint* offset, float scale)
{
	e->DrawShape(*bounds, opCount, ops, pointCount, points, filled, *offset,
		scale);
}

void
as_drawing_engine_fill_rect_gradient(DrawingEngine* e, const BRect* r,
	const as_gradient* g)
{
	BGradient* gradient = make_gradient(*g);
	if (gradient == NULL)
		return;
	e->FillRect(*r, *gradient);
	delete gradient;
}

void
as_drawing_engine_draw_ellipse_gradient(DrawingEngine* e, const BRect* r,
	bool filled, const as_gradient* g)
{
	BGradient* gradient = make_gradient(*g);
	if (gradient == NULL)
		return;
	e->DrawEllipse(*r, filled, *gradient);
	delete gradient;
}

void
as_drawing_engine_draw_string(DrawingEngine* e, const char* string,
	int32 length, const BPoint* where, BPoint* _end)
{
	*_end = e->DrawString(string, length, *where);
}

float
as_drawing_engine_string_width(DrawingEngine* e, const char* string,
	int32 length)
{
	return e->StringWidth(string, length);
}

bool
as_drawing_engine_copy_region(DrawingEngine* e, BRegion* region,
	int32 xOffset, int32 yOffset)
{
	return e->CopyRegion(region, xOffset, yOffset);
}

}	// extern "C"
