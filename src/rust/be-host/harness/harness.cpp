/*
 * A fake kernel for running libbe's messaging code on the build host:
 * ports and areas kept in memory, one process playing every team. With
 * libbe's own sources (built by be-host) it lets the binding crates' tests
 * run without a target.
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdlib.h>
#include <string.h>

#include <deque>
#include <map>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

#include <OS.h>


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


std::condition_variable sChanged;


/*!	Waits, with sLock held in \a lock, until \a port has a message, as
	the kernel's reads do: with B_TIMEOUT (B_RELATIVE_TIMEOUT) and a
	timeout of 0 it does not wait, with a longer one it waits that long,
	without the flag it waits as long as it takes.
*/
status_t
wait_for_message(std::unique_lock<std::mutex>& lock, port_id port,
	uint32 flags, bigtime_t timeout, std::map<port_id, Port>::iterator* _it)
{
	bool timed = (flags & B_TIMEOUT) != 0;
	auto deadline = std::chrono::steady_clock::now()
		+ std::chrono::microseconds(timed && timeout > 0
			? std::min<bigtime_t>(timeout, 3600LL * 1000000) : 0);
	while (true) {
		auto it = sPorts.find(port);
		if (it == sPorts.end())
			return B_BAD_PORT_ID;
		if (!it->second.queue.empty()) {
			*_it = it;
			return B_OK;
		}
		if (!timed)
			sChanged.wait(lock);
		else if (timeout <= 0)
			return B_WOULD_BLOCK;
		else if (sChanged.wait_until(lock, deadline)
				== std::cv_status::timeout) {
			it = sPorts.find(port);
			if (it == sPorts.end())
				return B_BAD_PORT_ID;
			if (it->second.queue.empty())
				return B_TIMED_OUT;
		}
	}
}

}	// namespace


extern "C" {

port_id
be_host_create_port(team_id team)
{
	std::lock_guard<std::mutex> lock(sLock);
	port_id id = sNextID++;
	sPorts[id].team = team;
	return id;
}


status_t
be_host_delete_port(port_id port)
{
	std::lock_guard<std::mutex> lock(sLock);
	status_t status = sPorts.erase(port) == 1 ? B_OK : B_BAD_VALUE;
	sChanged.notify_all();
	return status;
}


/*!	Takes the next raw message off \a port. Returns its size, or an error;
	B_BUFFER_OVERFLOW leaves it queued and puts the sizes needed into
	\a _size and \a _capCount.
*/
ssize_t
be_host_take(port_id port, int32* _code, void* buffer, size_t* _size,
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
be_host_area_count()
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
	sChanged.notify_all();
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
	std::unique_lock<std::mutex> lock(sLock);
	std::map<port_id, Port>::iterator it;
	status_t status = wait_for_message(lock, port, flags, timeout, &it);
	if (status != B_OK)
		return status;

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
	std::unique_lock<std::mutex> lock(sLock);
	std::map<port_id, Port>::iterator it;
	status_t status = wait_for_message(lock, port, flags, timeout, &it);
	if (status != B_OK)
		return status;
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
	return be_host_create_port(kOwnTeam);
}


status_t
delete_port(port_id port)
{
	return be_host_delete_port(port);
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
