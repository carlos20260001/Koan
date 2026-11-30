/*
 * C entry points for be-link-receiver: BPrivate::LinkReceiver's interface,
 * one function per member function used. Every call goes to libbe.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <stdlib.h>
#include <string.h>

#include <GradientConic.h>
#include <GradientDiamond.h>
#include <GradientLinear.h>
#include <GradientRadial.h>
#include <GradientRadialFocus.h>
#include <Region.h>
#include <Shape.h>
#include <ShapePrivate.h>

#include <LinkReceiver.h>


using BPrivate::LinkReceiver;


struct be_gradient_stop {
	rgb_color	color;
	float		offset;
};

/*!	A gradient read by ReadGradient(): its stops in a malloc()ed array the
	caller frees with be_link_receiver_free().
*/
struct be_gradient_out {
	int32				type;
	int32				stop_count;
	be_gradient_stop*	stops;
	float				params[5];
};


static void
dump_gradient(const BGradient& gradient, be_gradient_out* g)
{
	g->type = gradient.GetType();
	g->stop_count = gradient.CountColorStops();
	g->stops = (be_gradient_stop*)malloc(
		(g->stop_count > 0 ? g->stop_count : 1) * sizeof(be_gradient_stop));
	for (int32 i = 0; g->stops != NULL && i < g->stop_count; i++) {
		BGradient::ColorStop* stop = gradient.ColorStopAtFast(i);
		g->stops[i].color = stop->color;
		g->stops[i].offset = stop->offset;
	}
	float* p = g->params;
	memset(p, 0, sizeof(g->params));
	switch (gradient.GetType()) {
		case BGradient::TYPE_LINEAR:
		{
			const BGradientLinear& l = (const BGradientLinear&)gradient;
			p[0] = l.Start().x; p[1] = l.Start().y;
			p[2] = l.End().x; p[3] = l.End().y;
			break;
		}
		case BGradient::TYPE_RADIAL:
		{
			const BGradientRadial& r = (const BGradientRadial&)gradient;
			p[0] = r.Center().x; p[1] = r.Center().y; p[2] = r.Radius();
			break;
		}
		case BGradient::TYPE_RADIAL_FOCUS:
		{
			const BGradientRadialFocus& r
				= (const BGradientRadialFocus&)gradient;
			p[0] = r.Center().x; p[1] = r.Center().y;
			p[2] = r.Focal().x; p[3] = r.Focal().y; p[4] = r.Radius();
			break;
		}
		case BGradient::TYPE_DIAMOND:
		{
			const BGradientDiamond& d = (const BGradientDiamond&)gradient;
			p[0] = d.Center().x; p[1] = d.Center().y;
			break;
		}
		case BGradient::TYPE_CONIC:
		{
			const BGradientConic& c = (const BGradientConic&)gradient;
			p[0] = c.Center().x; p[1] = c.Center().y; p[2] = c.Angle();
			break;
		}
		default:
			break;
	}
}


extern "C" {

LinkReceiver*
be_link_receiver_new(port_id port)
{
	return new(std::nothrow) LinkReceiver(port);
}

void be_link_receiver_delete(LinkReceiver* r) { delete r; }
void be_link_receiver_free(void* p) { free(p); }
void be_link_receiver_set_port(LinkReceiver* r, port_id port) { r->SetPort(port); }
port_id be_link_receiver_port(const LinkReceiver* r) { return r->Port(); }

status_t
be_link_receiver_get_next_message(LinkReceiver* r, int32* code,
	bigtime_t timeout)
{
	return r->GetNextMessage(*code, timeout);
}

bool be_link_receiver_has_messages(const LinkReceiver* r) { return r->HasMessages(); }
bool be_link_receiver_needs_reply(const LinkReceiver* r) { return r->NeedsReply(); }
int32 be_link_receiver_code(const LinkReceiver* r) { return r->Code(); }

status_t
be_link_receiver_read(LinkReceiver* r, void* data, ssize_t size)
{
	return r->Read(data, size);
}

/*!	ReadString(char**): \a _string is malloc()ed, for be_link_receiver_free(). */
status_t
be_link_receiver_read_string(LinkReceiver* r, char** _string, size_t* _length)
{
	return r->ReadString(_string, _length);
}

status_t
be_link_receiver_read_region(LinkReceiver* r, BRegion* region)
{
	return r->ReadRegion(region);
}

/*!	ReadShape(): ops and points copied into malloc()ed arrays. */
status_t
be_link_receiver_read_shape(LinkReceiver* r, uint32** _ops, int32* _opCount,
	BPoint** _points, int32* _pointCount)
{
	BShape shape;
	status_t status = r->ReadShape(&shape);
	int32 opCount, pointCount;
	uint32* ops;
	BPoint* points;
	BShape::Private(shape).GetData(&opCount, &pointCount, &ops, &points);
	*_opCount = opCount;
	*_pointCount = pointCount;
	*_ops = (uint32*)malloc((opCount > 0 ? opCount : 1) * sizeof(uint32));
	*_points = (BPoint*)malloc((pointCount > 0 ? pointCount : 1)
		* sizeof(BPoint));
	if (*_ops == NULL || *_points == NULL)
		return B_NO_MEMORY;
	if (opCount > 0)
		memcpy(*_ops, ops, opCount * sizeof(uint32));
	if (pointCount > 0)
		memcpy((void*)*_points, points, pointCount * sizeof(BPoint));
	return status;
}

status_t
be_link_receiver_read_gradient(LinkReceiver* r, be_gradient_out* g)
{
	BGradient* gradient = NULL;
	status_t status = r->ReadGradient(&gradient);
	if (gradient != NULL) {
		dump_gradient(*gradient, g);
		delete gradient;
	} else {
		memset(g, 0, sizeof(*g));
	}
	return status;
}

status_t
be_link_receiver_read_affine_transform(LinkReceiver* r, double* matrix)
{
	BAffineTransform transform;
	status_t status = r->ReadAffineTransform(&transform);
	matrix[0] = transform.sx;
	matrix[1] = transform.shy;
	matrix[2] = transform.shx;
	matrix[3] = transform.sy;
	matrix[4] = transform.tx;
	matrix[5] = transform.ty;
	return status;
}

void be_link_receiver_set_cap_aware(LinkReceiver* r, bool aware) { r->SetCapAware(aware); }

/*!	TakeVRefCaps(): a malloc()ed array, for be_link_receiver_free(). */
size_t
be_link_receiver_take_vref_caps(LinkReceiver* r, port_cap_out** _caps)
{
	size_t count = 0;
	r->TakeVRefCaps(_caps, &count);
	return count;
}

}	// extern "C"
