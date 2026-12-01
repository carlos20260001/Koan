/*
 * C entry points for be-region: BRegion's public interface, one function
 * per member function used. Every call goes to libbe's BRegion.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <type_traits>

#include <Region.h>


// Types passed by value must be plain C structs to the calling convention:
// a trivial copy constructor and destructor (a user operator=, as
// rgb_color has, does not matter). BRect and BPoint are not; they go by
// pointer.
static_assert(std::is_trivially_copy_constructible<clipping_rect>::value
		&& std::is_trivially_destructible<clipping_rect>::value,
	"clipping_rect is passed by value: it must cross the C ABI as a plain struct");


extern "C" {

BRegion*
be_region_new()
{
	return new(std::nothrow) BRegion();
}

BRegion*
be_region_clone(const BRegion* other)
{
	return new(std::nothrow) BRegion(*other);
}

void be_region_delete(BRegion* r) { delete r; }
void be_region_assign(BRegion* r, const BRegion* other) { *r = *other; }
bool be_region_equals(const BRegion* r, const BRegion* other) { return *r == *other; }
void be_region_set(BRegion* r, clipping_rect rect) { r->Set(rect); }
clipping_rect be_region_frame_int(const BRegion* r) { return r->FrameInt(); }
int32 be_region_count_rects(const BRegion* r) { return r->CountRects(); }

clipping_rect
be_region_rect_at_int(const BRegion* r, int32 index)
{
	return r->RectAtInt(index);
}

bool
be_region_intersects(const BRegion* r, clipping_rect rect)
{
	return r->Intersects(rect);
}

bool
be_region_contains(const BRegion* r, int32 x, int32 y)
{
	return r->Contains(x, y);
}

void be_region_offset_by(BRegion* r, int32 x, int32 y) { r->OffsetBy(x, y); }
void be_region_scale_by(BRegion* r, float x, float y) { r->ScaleBy(x, y); }
void be_region_make_empty(BRegion* r) { r->MakeEmpty(); }
void be_region_include_rect(BRegion* r, clipping_rect rect) { r->Include(rect); }

void
be_region_include(BRegion* r, const BRegion* other)
{
	r->Include(other);
}

void be_region_exclude_rect(BRegion* r, clipping_rect rect) { r->Exclude(rect); }

void
be_region_exclude(BRegion* r, const BRegion* other)
{
	r->Exclude(other);
}

void
be_region_intersect_with(BRegion* r, const BRegion* other)
{
	r->IntersectWith(other);
}

void
be_region_exclusive_include(BRegion* r, const BRegion* other)
{
	r->ExclusiveInclude(other);
}

}	// extern "C"
