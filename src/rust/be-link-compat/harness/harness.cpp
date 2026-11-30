/*
 * The C++ side of be-link's compatibility tests.
 *
 * libbe's own LinkSender.cpp and LinkReceiver.cpp (and the BRegion, BShape
 * and BGradient sources they use) are compiled into the test binary over
 * the fake kernel below: ports and areas kept in memory, one process
 * playing every team. The Rust OsKernel calls the same functions, so a
 * message written by either side can be read by either side, and the raw
 * port messages can be compared byte for byte.
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdlib.h>
#include <string.h>

#include <deque>
#include <map>
#include <mutex>
#include <vector>

#include <Gradient.h>
#include <GradientConic.h>
#include <GradientDiamond.h>
#include <GradientLinear.h>
#include <GradientRadial.h>
#include <GradientRadialFocus.h>
#include <Message.h>
#include <OS.h>
#include <Region.h>
#include <Shape.h>
#include <ShapePrivate.h>
#include <String.h>
#include <StringList.h>

#include <LinkReceiver.h>
#include <LinkSender.h>

#include "link_message.h"


// #pragma mark - fake kernel


namespace {

struct Message {
	int32						code;
	std::vector<char>			data;
	std::vector<port_cap_in>	caps;
};

struct Port {
	team_id						team;
	std::deque<Message>			queue;
};

struct Area {
	void*						address;
	size_t						size;
	team_id						team;
};

std::mutex sLock;
std::map<port_id, Port> sPorts;
std::map<area_id, Area> sAreas;
int32 sNextID = 100;
const team_id kOwnTeam = 1;


status_t
empty_queue_status(uint32 flags, bigtime_t timeout)
{
	// Nothing ever arrives later in a single-threaded test; never block.
	if ((flags & B_TIMEOUT) != 0 && timeout > 0)
		return B_TIMED_OUT;
	return B_WOULD_BLOCK;
}

}	// namespace


extern "C" {

port_id
compat_create_port(team_id team)
{
	std::lock_guard<std::mutex> lock(sLock);
	port_id id = sNextID++;
	sPorts[id].team = team;
	return id;
}


status_t
compat_delete_port(port_id port)
{
	std::lock_guard<std::mutex> lock(sLock);
	return sPorts.erase(port) == 1 ? B_OK : B_BAD_VALUE;
}


/*!	Takes the next raw message off \a port. Returns its size, or an error;
	B_BUFFER_OVERFLOW leaves it queued and puts the sizes needed into
	\a _size and \a _capCount.
*/
ssize_t
compat_take(port_id port, int32* _code, void* buffer, size_t* _size,
	port_cap_in* caps, size_t* _capCount)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_VALUE;
	if (it->second.queue.empty())
		return B_WOULD_BLOCK;

	Message& message = it->second.queue.front();
	if (message.data.size() > *_size || message.caps.size() > *_capCount) {
		*_size = message.data.size();
		*_capCount = message.caps.size();
		return B_BUFFER_OVERFLOW;
	}
	*_code = message.code;
	*_size = message.data.size();
	*_capCount = message.caps.size();
	if (!message.data.empty())
		memcpy(buffer, message.data.data(), message.data.size());
	if (!message.caps.empty())
		memcpy(caps, message.caps.data(), message.caps.size() * sizeof(port_cap_in));
	it->second.queue.pop_front();
	return *_size;
}


int32
compat_area_count()
{
	std::lock_guard<std::mutex> lock(sLock);
	return sAreas.size();
}


status_t
write_port_with_caps(port_id port, int32 code, const void* buffer,
	size_t size, const port_cap_in* caps, size_t capCount, uint32 flags,
	bigtime_t timeout)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_PORT_ID;
	Message message;
	message.code = code;
	message.data.assign((const char*)buffer, (const char*)buffer + size);
	if (capCount > 0)
		message.caps.assign(caps, caps + capCount);
	it->second.queue.push_back(message);
	return B_OK;
}


status_t
write_port_etc(port_id port, int32 code, const void* buffer, size_t size,
	uint32 flags, bigtime_t timeout)
{
	return write_port_with_caps(port, code, buffer, size, NULL, 0, flags,
		timeout);
}


status_t
write_port(port_id port, int32 code, const void* buffer, size_t size)
{
	return write_port_with_caps(port, code, buffer, size, NULL, 0, 0,
		B_INFINITE_TIMEOUT);
}


ssize_t
read_port_with_caps_etc(port_id port, int32* code, void* buffer,
	size_t* _size, port_cap_out* caps, size_t* _capCount, uint32 flags,
	bigtime_t timeout, port_message_info* senderInfo)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_PORT_ID;
	if (it->second.queue.empty())
		return empty_queue_status(flags, timeout);

	Message& message = it->second.queue.front();
	if (message.data.size() > *_size || message.caps.size() > *_capCount) {
		*_size = message.data.size();
		*_capCount = message.caps.size();
		return B_BUFFER_OVERFLOW;
	}

	*code = message.code;
	*_size = message.data.size();
	if (!message.data.empty())
		memcpy(buffer, message.data.data(), message.data.size());
	*_capCount = message.caps.size();
	for (size_t i = 0; i < message.caps.size(); i++) {
		caps[i].kind = message.caps[i].kind;
		caps[i].vref_id_ = message.caps[i].vref_id_;
		caps[i].buffer_offset = message.caps[i].buffer_offset;
		caps[i]._pad = 0;
		// the key the kernel would mint for the receiving team
		caps[i].key = 0x10000000ULL + message.caps[i].vref_id_;
	}
	if (senderInfo != NULL) {
		senderInfo->size = message.data.size();
		senderInfo->sender = 0;
		senderInfo->sender_group = 0;
		senderInfo->sender_team = kOwnTeam;
	}
	it->second.queue.pop_front();
	return B_OK;
}


ssize_t
read_port_with_caps(port_id port, int32* code, void* buffer, size_t* _size,
	port_cap_out* caps, size_t* _capCount, uint32 flags, bigtime_t timeout)
{
	return read_port_with_caps_etc(port, code, buffer, _size, caps,
		_capCount, flags, timeout, NULL);
}


ssize_t
read_port_etc(port_id port, int32* code, void* buffer, size_t size,
	uint32 flags, bigtime_t timeout)
{
	size_t capCount = 0;
	ssize_t status = read_port_with_caps_etc(port, code, buffer, &size, NULL,
		&capCount, flags, timeout, NULL);
	return status < B_OK ? status : (ssize_t)size;
}


ssize_t
read_port(port_id port, int32* code, void* buffer, size_t size)
{
	return read_port_etc(port, code, buffer, size, 0, B_INFINITE_TIMEOUT);
}


ssize_t
port_buffer_size_etc(port_id port, uint32 flags, bigtime_t timeout)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_PORT_ID;
	if (it->second.queue.empty())
		return empty_queue_status(flags, timeout);
	return it->second.queue.front().data.size();
}


ssize_t
port_count(port_id port)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_PORT_ID;
	return it->second.queue.size();
}


status_t
_get_port_info(port_id port, port_info* info, size_t size)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_PORT_ID;
	memset(info, 0, size);
	info->port = port;
	info->team = it->second.team;
	info->queue_count = it->second.queue.size();
	return B_OK;
}


port_id
create_port(int32 capacity, const char* name)
{
	return compat_create_port(kOwnTeam);
}


status_t
delete_port(port_id port)
{
	return compat_delete_port(port);
}


status_t
set_port_owner(port_id port, team_id team)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sPorts.find(port);
	if (it == sPorts.end())
		return B_BAD_PORT_ID;
	it->second.team = team;
	return B_OK;
}


status_t
set_area_protection(area_id area, uint32 protection)
{
	std::lock_guard<std::mutex> lock(sLock);
	return sAreas.count(area) == 1 ? B_OK : B_BAD_VALUE;
}


area_id
create_area(const char* name, void** address, uint32 spec, size_t size,
	uint32 lock, uint32 protection)
{
	void* memory = calloc(1, size);
	if (memory == NULL)
		return B_NO_MEMORY;
	std::lock_guard<std::mutex> guard(sLock);
	area_id id = sNextID++;
	sAreas[id] = Area{memory, size, kOwnTeam};
	*address = memory;
	return id;
}


area_id
_kern_transfer_area(area_id area, void** address, uint32 spec, team_id team)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sAreas.find(area);
	if (it == sAreas.end())
		return B_BAD_VALUE;
	// Same process: the area stays where it is, under a new owner.
	it->second.team = team;
	*address = it->second.address;
	return area;
}


status_t
_get_area_info(area_id area, area_info* info, size_t size)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sAreas.find(area);
	if (it == sAreas.end())
		return B_BAD_VALUE;
	memset(info, 0, size);
	info->area = area;
	info->address = it->second.address;
	info->size = it->second.size;
	info->team = it->second.team;
	return B_OK;
}


area_id
clone_area(const char* name, void** address, uint32 spec, uint32 protection,
	area_id source)
{
	// _get_area_info() always finds the area here; nothing is cloned.
	return B_BAD_VALUE;
}


status_t
delete_area(area_id area)
{
	std::lock_guard<std::mutex> lock(sLock);
	auto it = sAreas.find(area);
	if (it == sAreas.end())
		return B_BAD_VALUE;
	free(it->second.address);
	sAreas.erase(it);
	return B_OK;
}

}	// extern "C"


// #pragma mark - C API over the C++ link classes


using BPrivate::LinkReceiver;
using BPrivate::LinkSender;


struct compat_point {
	float x;
	float y;
};

struct compat_stop {
	uint8 red;
	uint8 green;
	uint8 blue;
	uint8 alpha;
	float offset;
};

/*! A gradient flattened for the C API: its type, its stops and up to five
	floats of parameters in the order AttachGradient() sends them.
*/
struct compat_gradient {
	int32			type;
	int32			stop_count;
	compat_stop		stops[16];
	float			params[5];
};


static BGradient*
make_gradient(const compat_gradient& g)
{
	BGradient* gradient = NULL;
	const float* p = g.params;
	switch (g.type) {
		case BGradient::TYPE_LINEAR:
			gradient = new BGradientLinear(BPoint(p[0], p[1]),
				BPoint(p[2], p[3]));
			break;
		case BGradient::TYPE_RADIAL:
			gradient = new BGradientRadial(BPoint(p[0], p[1]), p[2]);
			break;
		case BGradient::TYPE_RADIAL_FOCUS:
			gradient = new BGradientRadialFocus(BPoint(p[0], p[1]), p[4],
				BPoint(p[2], p[3]));
			break;
		case BGradient::TYPE_DIAMOND:
			gradient = new BGradientDiamond(BPoint(p[0], p[1]));
			break;
		case BGradient::TYPE_CONIC:
			gradient = new BGradientConic(BPoint(p[0], p[1]), p[2]);
			break;
		default:
			gradient = new BGradient();
			break;
	}
	for (int32 i = 0; i < g.stop_count; i++) {
		const compat_stop& s = g.stops[i];
		gradient->AddColorStop(BGradient::ColorStop(s.red, s.green, s.blue,
			s.alpha, s.offset), i);
	}
	return gradient;
}


static void
dump_gradient(const BGradient& gradient, compat_gradient* g)
{
	memset(g, 0, sizeof(*g));
	g->type = gradient.GetType();
	g->stop_count = gradient.CountColorStops();
	for (int32 i = 0; i < g->stop_count && i < 16; i++) {
		BGradient::ColorStop* stop = gradient.ColorStopAtFast(i);
		g->stops[i] = compat_stop{stop->color.red, stop->color.green,
			stop->color.blue, stop->color.alpha, stop->offset};
	}
	float* p = g->params;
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


static BRegion
make_region(const clipping_rect* rects, int32 count)
{
	BRegion region;
	for (int32 i = 0; i < count; i++)
		region.Include(rects[i]);
	return region;
}


/*!	The region as AttachRegion() sends it: BRegion's own rects, whose
	right and bottom edges are exclusive. FrameInt() and RectAtInt() make
	them inclusive; this undoes that.
*/
static int32
dump_region(const BRegion& region, clipping_rect* bounds,
	clipping_rect* rects, int32 capacity)
{
	*bounds = region.FrameInt();
	bounds->right++;
	bounds->bottom++;
	int32 count = region.CountRects();
	for (int32 i = 0; i < count && i < capacity; i++) {
		rects[i] = region.RectAtInt(i);
		rects[i].right++;
		rects[i].bottom++;
	}
	return count;
}


extern "C" {

// Layout facts the Rust side checks its own types against.
size_t compat_sizeof_message_header() { return sizeof(message_header); }
int32 compat_link_code() { return kLinkCode; }
size_t compat_initial_buffer_size() { return kInitialBufferSize; }
size_t compat_max_buffer_size() { return kMaxBufferSize; }
size_t compat_sizeof_clipping_rect() { return sizeof(clipping_rect); }
size_t compat_sizeof_color_stop() { return sizeof(BGradient::ColorStop); }
size_t compat_sizeof_gradient_type() { return sizeof(BGradient::Type); }
size_t compat_sizeof_port_cap_in() { return sizeof(port_cap_in); }
size_t compat_sizeof_port_cap_out() { return sizeof(port_cap_out); }


/*!	What BRegion makes of \a rects (inclusive, as Include() takes them):
	its bounds and its rects in wire form (up to \a capacity of them).
	Returns the rect count.
*/
int32
compat_region(const clipping_rect* rects, int32 count, clipping_rect* bounds,
	clipping_rect* out, int32 capacity)
{
	BRegion region = make_region(rects, count);
	return dump_region(region, bounds, out, capacity);
}


LinkSender* compat_sender_new(port_id port) { return new LinkSender(port); }
void compat_sender_delete(LinkSender* s) { delete s; }

status_t
compat_sender_start(LinkSender* s, int32 code, size_t minSize)
{
	return s->StartMessage(code, minSize);
}

status_t
compat_sender_end(LinkSender* s, bool needsReply)
{
	return s->EndMessage(needsReply);
}

void compat_sender_cancel(LinkSender* s) { s->CancelMessage(); }

status_t
compat_sender_flush(LinkSender* s, bigtime_t timeout, bool needsReply)
{
	return s->Flush(timeout, needsReply);
}

status_t
compat_sender_attach(LinkSender* s, const void* data, size_t size)
{
	return s->Attach(data, size);
}

status_t
compat_sender_attach_string(LinkSender* s, const char* string, int32 length)
{
	return s->AttachString(string, length);
}

status_t
compat_sender_attach_region(LinkSender* s, const clipping_rect* rects,
	int32 count)
{
	BRegion region = make_region(rects, count);
	return s->AttachRegion(region);
}

status_t
compat_sender_attach_shape(LinkSender* s, const uint32* ops, int32 opCount,
	const compat_point* points, int32 pointCount)
{
	BShape shape;
	BShape::Private(shape).SetData(opCount, pointCount, ops,
		(const BPoint*)points);
	return s->AttachShape(shape);
}

status_t
compat_sender_attach_gradient(LinkSender* s, const compat_gradient* g)
{
	BGradient* gradient = make_gradient(*g);
	status_t status = s->AttachGradient(*gradient);
	delete gradient;
	return status;
}

status_t
compat_sender_attach_cap(LinkSender* s, uint32 kind, int32 id, uint32 offset)
{
	port_cap_in cap = {kind, id, offset, 0};
	return s->AttachVRefCap(cap);
}


LinkReceiver* compat_receiver_new(port_id port)
{
	return new LinkReceiver(port);
}

void compat_receiver_delete(LinkReceiver* r) { delete r; }

status_t
compat_receiver_next(LinkReceiver* r, int32* code, bigtime_t timeout)
{
	return r->GetNextMessage(*code, timeout);
}

bool compat_receiver_needs_reply(LinkReceiver* r) { return r->NeedsReply(); }
bool compat_receiver_has_messages(LinkReceiver* r) { return r->HasMessages(); }

status_t
compat_receiver_read(LinkReceiver* r, void* data, ssize_t size)
{
	return r->Read(data, size);
}

/*!	ReadString(char**): the string is copied into \a buffer (up to
	\a capacity bytes) and its length put into \a _length.
*/
status_t
compat_receiver_read_string(LinkReceiver* r, char* buffer, size_t capacity,
	size_t* _length)
{
	char* string = NULL;
	size_t length = 0;
	status_t status = r->ReadString(&string, &length);
	if (status != B_OK)
		return status;
	memcpy(buffer, string, length < capacity ? length : capacity);
	*_length = length;
	free(string);
	return B_OK;
}

status_t
compat_receiver_read_string_bstring(LinkReceiver* r, char* buffer,
	size_t capacity, size_t* _length)
{
	BString string;
	size_t length = 0;
	status_t status = r->ReadString(string, &length);
	if (status != B_OK)
		return status;
	memcpy(buffer, string.String(), length < capacity ? length : capacity);
	*_length = length;
	return B_OK;
}

status_t
compat_receiver_read_string_bounded(LinkReceiver* r, char* buffer,
	size_t size)
{
	return r->ReadString(buffer, size);
}

status_t
compat_receiver_read_region(LinkReceiver* r, clipping_rect* bounds,
	clipping_rect* rects, int32 capacity, int32* _count)
{
	BRegion region;
	status_t status = r->ReadRegion(&region);
	*_count = dump_region(region, bounds, rects, capacity);
	return status;
}

status_t
compat_receiver_read_shape(LinkReceiver* r, uint32* ops, int32 opCapacity,
	int32* _opCount, compat_point* points, int32 pointCapacity,
	int32* _pointCount)
{
	BShape shape;
	status_t status = r->ReadShape(&shape);
	int32 opCount, pointCount;
	uint32* opList;
	BPoint* pointList;
	BShape::Private(shape).GetData(&opCount, &pointCount, &opList,
		&pointList);
	*_opCount = opCount;
	*_pointCount = pointCount;
	if (opCount > 0)
		memcpy(ops, opList, std::min(opCount, opCapacity) * sizeof(uint32));
	if (pointCount > 0) {
		memcpy(points, pointList,
			std::min(pointCount, pointCapacity) * sizeof(BPoint));
	}
	return status;
}

status_t
compat_receiver_read_gradient(LinkReceiver* r, compat_gradient* g)
{
	BGradient* gradient = NULL;
	status_t status = r->ReadGradient(&gradient);
	if (gradient != NULL) {
		dump_gradient(*gradient, g);
		delete gradient;
	}
	return status;
}

size_t
compat_receiver_take_caps(LinkReceiver* r, port_cap_out* out, size_t capacity)
{
	port_cap_out* caps = NULL;
	size_t count = 0;
	r->TakeVRefCaps(&caps, &count);
	if (count > 0)
		memcpy(out, caps, std::min(count, capacity) * sizeof(port_cap_out));
	free(caps);
	return count;
}

}	// extern "C"
