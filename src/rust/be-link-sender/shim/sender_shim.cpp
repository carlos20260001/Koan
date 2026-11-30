/*
 * C entry points for be-link-sender: BPrivate::LinkSender's interface, one
 * function per member function used. Every call goes to libbe.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>

#include <GradientConic.h>
#include <GradientDiamond.h>
#include <GradientLinear.h>
#include <GradientRadial.h>
#include <GradientRadialFocus.h>
#include <Region.h>
#include <Shape.h>
#include <ShapePrivate.h>

#include <LinkSender.h>


using BPrivate::LinkSender;


struct be_gradient_stop {
	rgb_color	color;
	float		offset;
};

struct be_gradient {
	int32					type;
	int32					stop_count;
	const be_gradient_stop*	stops;
	float					params[5];
};


static BGradient*
make_gradient(const be_gradient& g)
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


extern "C" {

LinkSender*
be_link_sender_new(port_id port)
{
	return new(std::nothrow) LinkSender(port);
}

void be_link_sender_delete(LinkSender* s) { delete s; }
void be_link_sender_set_port(LinkSender* s, port_id port) { s->SetPort(port); }
port_id be_link_sender_port(const LinkSender* s) { return s->Port(); }
team_id be_link_sender_target_team(const LinkSender* s) { return s->TargetTeam(); }

void
be_link_sender_set_target_team(LinkSender* s, team_id team)
{
	s->SetTargetTeam(team);
}

status_t
be_link_sender_start_message(LinkSender* s, int32 code, size_t minSize)
{
	return s->StartMessage(code, minSize);
}

status_t
be_link_sender_end_message(LinkSender* s, bool needsReply)
{
	return s->EndMessage(needsReply);
}

void be_link_sender_cancel_message(LinkSender* s) { s->CancelMessage(); }

status_t
be_link_sender_flush(LinkSender* s, bigtime_t timeout, bool needsReply)
{
	return s->Flush(timeout, needsReply);
}

status_t
be_link_sender_attach(LinkSender* s, const void* data, size_t size)
{
	return s->Attach(data, size);
}

status_t
be_link_sender_attach_string(LinkSender* s, const char* string, int32 length)
{
	return s->AttachString(string, length);
}

status_t
be_link_sender_attach_region(LinkSender* s, const BRegion* region)
{
	return s->AttachRegion(*region);
}

status_t
be_link_sender_attach_shape(LinkSender* s, const uint32* ops, int32 opCount,
	const BPoint* points, int32 pointCount)
{
	BShape shape;
	BShape::Private(shape).SetData(opCount, pointCount, ops, points);
	return s->AttachShape(shape);
}

status_t
be_link_sender_attach_gradient(LinkSender* s, const be_gradient* g)
{
	BGradient* gradient = make_gradient(*g);
	if (gradient == NULL)
		return B_NO_MEMORY;
	status_t status = s->AttachGradient(*gradient);
	delete gradient;
	return status;
}

status_t
be_link_sender_attach_affine_transform(LinkSender* s, const double* matrix)
{
	BAffineTransform transform(matrix[0], matrix[1], matrix[2], matrix[3],
		matrix[4], matrix[5]);
	return s->AttachAffineTransform(transform);
}

status_t
be_link_sender_attach_vref_caps(LinkSender* s, const port_cap_in* caps,
	size_t count)
{
	return s->AttachVRefCaps(caps, count);
}

bool be_link_sender_has_vref_caps(const LinkSender* s) { return s->HasVRefCaps(); }

}	// extern "C"
