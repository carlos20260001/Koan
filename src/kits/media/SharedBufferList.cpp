/*
 * Copyright 2009-2012, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2002, Marcus Overhagen. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Used for BBufferGroup and BBuffer management across teams.
	Created in the media server, cloned into each BBufferGroup (visible in
	all address spaces).
*/

// TODO: don't use a simple list!


#include <SharedBufferList.h>

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

#include <Autolock.h>
#include <Buffer.h>
#include <Locker.h>

#include <MediaDebug.h>
#include <DataExchange.h>
#include <libroot/futex.h>


static BPrivate::SharedBufferList* sList = NULL;
static area_id sArea = -1;
static int32 sRefCount = 0;
static BLocker sLocker("shared buffer list");

// How often a waiter for the lock checks that its holder still lives.
static const bigtime_t kLockHolderCheck = 500000;


static bool
team_is_alive(int32 team)
{
	return team > 0 && (kill((pid_t)team, 0) == 0 || errno != ESRCH);
}


namespace BPrivate {


/*static*/ area_id
SharedBufferList::Create(SharedBufferList** _list)
{
	CALLED();

	size_t size = (sizeof(SharedBufferList) + (B_PAGE_SIZE - 1))
		& ~(B_PAGE_SIZE - 1);
	SharedBufferList* list;

	area_id area = create_area("shared buffer list", (void**)&list,
		B_ANY_ADDRESS, size, B_LAZY_LOCK,
		B_READ_AREA | B_WRITE_AREA | B_CLONEABLE_AREA);
	if (area < 0)
		return area;

	status_t status = list->_Init();
	if (status != B_OK) {
		delete_area(area);
		return status;
	}

	return area;
}


/*static*/ SharedBufferList*
SharedBufferList::Get()
{
	CALLED();

	BAutolock _(sLocker);

	if (atomic_add(&sRefCount, 1) > 0 && sList != NULL)
		return sList;

	// ask media_server to get the area_id of the shared buffer list
	server_get_shared_buffer_area_request areaRequest;
	server_get_shared_buffer_area_reply areaReply;
	if (QueryServer(SERVER_GET_SHARED_BUFFER_AREA, &areaRequest,
			sizeof(areaRequest), &areaReply, sizeof(areaReply)) != B_OK) {
		ERROR("SharedBufferList::Get() SERVER_GET_SHARED_BUFFER_AREA failed\n");
		return NULL;
	}

	sArea = clone_area("shared buffer list clone", (void**)&sList,
		B_ANY_ADDRESS, B_READ_AREA | B_WRITE_AREA, areaReply.area);
	if (sArea < 0) {
		ERROR("SharedBufferList::Get() clone area %" B_PRId32 ": %s\n",
			areaReply.area, strerror(sArea));
		return NULL;
	}

	return sList;
}


/*static*/ void
SharedBufferList::Invalidate()
{
	delete_area(sArea);
	sList = NULL;
}


void
SharedBufferList::Put()
{
	CALLED();
	BAutolock _(sLocker);

	if (atomic_add(&sRefCount, -1) == 1)
		Invalidate();
}


/*!	Deletes all BBuffers of the group specified by \a groupReclaimSem, then
	unmaps the list from memory.
*/
void
SharedBufferList::DeleteGroupAndPut(sem_id groupReclaimSem)
{
	CALLED();

	if (Lock() == B_OK) {
		for (int32 i = 0; i < fCount; i++) {
			if (fInfos[i].reclaim_sem == groupReclaimSem) {
				// delete the associated buffer
				delete fInfos[i].buffer;

				// Decrement buffer count by one, and fill the gap
				// in the list with its last entry
				fCount--;
				if (fCount > 0)
					fInfos[i--] = fInfos[fCount];
			}
		}

		Unlock();
	}

	UnregisterGroup(groupReclaimSem);
	Put();
}


/*!	A futex in the list, which every team maps. A team that dies holding
	it (killed while it played) would leave every team's media hanging: a
	waiter that finds the holder gone takes the lock over.
*/
status_t
SharedBufferList::Lock()
{
	int32 self = (int32)getpid();
	int32 state = atomic_test_and_set(&fAtom, 1, 0);
	if (state == 0) {
		atomic_set(&fLockHolder, self);
		return B_OK;
	}

	if (state != 2)
		state = atomic_get_and_set(&fAtom, 2);
	while (state != 0) {
		status_t status = futex_wait_shared(&fAtom, 2, kLockHolderCheck);
		if (status == B_TIMED_OUT) {
			int32 holder = atomic_get(&fLockHolder);
			if (holder != 0 && holder != self && !team_is_alive(holder)
				&& atomic_test_and_set(&fLockHolder, self, holder) == holder) {
				ERROR("SharedBufferList: team %" B_PRId32 " died holding the "
					"lock, taking it over\n", holder);
				atomic_set(&fAtom, 2);
				return B_OK;
			}
		} else if (futex_wait_failed(status))
			return status;
		state = atomic_get_and_set(&fAtom, 2);
	}

	atomic_set(&fLockHolder, self);
	return B_OK;
}


status_t
SharedBufferList::Unlock()
{
	atomic_set(&fLockHolder, 0);
	if (atomic_get_and_set(&fAtom, 0) == 2)
		futex_wake_shared(&fAtom, 1);

	return B_OK;
}


sem_id
SharedBufferList::RegisterGroup()
{
	if (Lock() != B_OK)
		return B_ERROR;

	int32 index = -1;
	for (int32 i = 0; i < kMaxGroups; i++) {
		if (fGroups[i].key == 0) {
			index = i;
			break;
		}
	}
	if (index < 0) {
		// the groups of teams that are gone
		_RemoveStaleEntries();
		for (int32 i = 0; i < kMaxGroups; i++) {
			if (fGroups[i].key != 0 && !team_is_alive(fGroups[i].team)) {
				fGroups[i].key = 0;
				if (index < 0)
					index = i;
			}
		}
	}
	if (index < 0) {
		Unlock();
		return B_NO_MORE_SEMS;
	}

	int32 generation = (++fGroupGeneration) & 0x7fff;
	if (generation == 0)
		generation = fGroupGeneration = 1;

	_group_info& group = fGroups[index];
	group.count = 0;
	group.waiters = 0;
	group.team = (int32)getpid();
	group.key = (generation << 16) | (index + 1);
	sem_id key = group.key;

	Unlock();
	return key;
}


void
SharedBufferList::UnregisterGroup(sem_id groupKey)
{
	if (Lock() != B_OK)
		return;

	_group_info* group = _Group(groupKey);
	if (group != NULL) {
		group->key = 0;
		// a waiter finds the key gone
		atomic_add(&group->count, 1);
		futex_wake_all_shared(&group->count);
	}

	Unlock();
}


/*!	acquire_sem_etc() on the group's count of reclaimed buffers. */
status_t
SharedBufferList::AcquireGroup(sem_id groupKey, int32 count, uint32 flags,
	bigtime_t timeout)
{
	_group_info* group = _Group(groupKey);
	if (group == NULL || count < 1)
		return B_BAD_SEM_ID;

	bigtime_t deadline = 0;
		// none
	bool tryOnly = false;
	if ((flags & B_ABSOLUTE_TIMEOUT) != 0)
		deadline = timeout;
	else if ((flags & B_RELATIVE_TIMEOUT) != 0
		&& timeout != B_INFINITE_TIMEOUT) {
		if (timeout <= 0)
			tryOnly = true;
		else
			deadline = system_time() + timeout;
	}

	for (;;) {
		int32 available = atomic_get(&group->count);
		if (group->key != groupKey)
			return B_BAD_SEM_ID;
		if (available >= count) {
			if (atomic_test_and_set(&group->count, available - count,
					available) == available) {
				return B_OK;
			}
			continue;
		}
		if (tryOnly)
			return B_WOULD_BLOCK;

		bigtime_t left = 0;
		if (deadline != 0) {
			left = deadline - system_time();
			if (left <= 0)
				return B_TIMED_OUT;
		}

		atomic_add(&group->waiters, 1);
		status_t status = futex_wait_shared(&group->count, available, left);
		atomic_add(&group->waiters, -1);
		if (futex_wait_failed(status))
			return status;
	}
}


status_t
SharedBufferList::ReleaseGroup(sem_id groupKey, int32 count)
{
	_group_info* group = _Group(groupKey);
	if (group == NULL)
		return B_BAD_SEM_ID;

	atomic_add(&group->count, count);
	if (atomic_get(&group->waiters) > 0)
		futex_wake_all_shared(&group->count);
	return B_OK;
}


status_t
SharedBufferList::AddBuffer(sem_id groupReclaimSem,
	const buffer_clone_info& info, BBuffer** _buffer)
{
	status_t status = Lock();
	if (status != B_OK)
		return status;

	// Check if the id exists
	status = CheckID(groupReclaimSem, info.buffer);
	if (status != B_OK) {
		Unlock();
		return status;
	}
	BBuffer* buffer = new(std::nothrow) BBuffer(info);
	if (buffer == NULL) {
		Unlock();
		return B_NO_MEMORY;
	}

	if (buffer->Data() == NULL) {
		// BBuffer::Data() will return NULL if an error occured
		ERROR("BBufferGroup: error while creating buffer\n");
		delete buffer;
		Unlock();
		return B_ERROR;
	}

	status = AddBuffer(groupReclaimSem, buffer);
	if (status != B_OK) {
		delete buffer;
		Unlock();
		return status;
	} else if (_buffer != NULL)
		*_buffer = buffer;

	return Unlock();
}


status_t
SharedBufferList::AddBuffer(sem_id groupReclaimSem, BBuffer* buffer)
{
	CALLED();

	if (buffer == NULL)
		return B_BAD_VALUE;

	if (fCount == kMaxBuffers) {
		_RemoveStaleEntries();
		if (fCount == kMaxBuffers)
			return B_MEDIA_TOO_MANY_BUFFERS;
	}

	fInfos[fCount].id = buffer->ID();
	fInfos[fCount].buffer = buffer;
	fInfos[fCount].reclaim_sem = groupReclaimSem;
	fInfos[fCount].reclaimed = true;
	fCount++;

	return ReleaseGroup(groupReclaimSem, 1);
}


status_t
SharedBufferList::CheckID(sem_id groupSem, media_buffer_id id) const
{
	CALLED();

	if (id == 0)
		return B_OK;
	if (id < 0)
		return B_BAD_VALUE;

	for (int32 i = 0; i < fCount; i++) {
		if (fInfos[i].id == id
			&& fInfos[i].reclaim_sem == groupSem) {
			return B_ERROR;
		}
	}
	return B_OK;
}


status_t
SharedBufferList::RequestBuffer(sem_id groupReclaimSem, int32 buffersInGroup,
	size_t size, media_buffer_id wantID, BBuffer** _buffer, bigtime_t timeout)
{
	CALLED();
	// We always search for a buffer from the group indicated by groupReclaimSem
	// first.
	// If "size" != 0, we search for a buffer that is "size" bytes or larger.
	// If "wantID" != 0, we search for a buffer with this ID.
	// If "*_buffer" != NULL, we search for a buffer at this address.
	//
	// If we found a buffer, we also need to mark it in all other groups as
	// requested and also once need to acquire the reclaim_sem of the other
	// groups

	uint32 acquireFlags;

	if (timeout <= 0) {
		timeout = 0;
		acquireFlags = B_RELATIVE_TIMEOUT;
	} else if (timeout == B_INFINITE_TIMEOUT) {
		acquireFlags = B_RELATIVE_TIMEOUT;
	} else {
		timeout += system_time();
		acquireFlags = B_ABSOLUTE_TIMEOUT;
	}

	// With each itaration we request one more buffer, since we need to skip
	// the buffers that don't fit the request
	int32 count = 1;

	do {
		status_t status;
		do {
			status = AcquireGroup(groupReclaimSem, count, acquireFlags,
				timeout);
		} while (status == B_INTERRUPTED);

		if (status != B_OK)
			return status;

		// try to exit savely if the lock fails
		status = Lock();
		if (status != B_OK) {
			ERROR("SharedBufferList:: RequestBuffer: Lock failed: %s\n",
				strerror(status));
			ReleaseGroup(groupReclaimSem, count);
			return B_ERROR;
		}

		for (int32 i = 0; i < fCount; i++) {
			// We need a BBuffer from the group, and it must be marked as
			// reclaimed
			if (fInfos[i].reclaim_sem == groupReclaimSem
				&& fInfos[i].reclaimed) {
				if ((size != 0 && size <= fInfos[i].buffer->SizeAvailable())
					|| (*_buffer != 0 && fInfos[i].buffer == *_buffer)
					|| (wantID != 0 && fInfos[i].id == wantID)) {
				   	// we found a buffer
					fInfos[i].reclaimed = false;
					*_buffer = fInfos[i].buffer;

					// if we requested more than one buffer, release the rest
					if (count > 1) {
						ReleaseGroup(groupReclaimSem, count - 1);
					}

					// And mark all buffers with the same ID as requested in
					// all other buffer groups
					_RequestBufferInOtherGroups(groupReclaimSem,
						fInfos[i].buffer->ID());

					Unlock();
					return B_OK;
				}
			}
		}

		ReleaseGroup(groupReclaimSem, count);
		if (Unlock() != B_OK) {
			ERROR("SharedBufferList:: RequestBuffer: unlock failed\n");
			return B_ERROR;
		}
		// prepare to request one more buffer next time
		count++;
	} while (count <= buffersInGroup);

	ERROR("SharedBufferList:: RequestBuffer: no buffer found\n");
	return B_ERROR;
}


status_t
SharedBufferList::RecycleBuffer(BBuffer* buffer)
{
	CALLED();

	media_buffer_id id = buffer->ID();

	if (Lock() != B_OK)
		return B_ERROR;

	int32 reclaimedCount = 0;

	for (int32 i = 0; i < fCount; i++) {
		// find the buffer id, and reclaim it in all groups it belongs to
		if (fInfos[i].id == id) {
			reclaimedCount++;
			if (fInfos[i].reclaimed) {
				ERROR("SharedBufferList::RecycleBuffer, BBuffer %p, id = %"
					B_PRId32 " already reclaimed\n", buffer, id);
				DEBUG_ONLY(debugger("buffer already reclaimed"));
				continue;
			}
			fInfos[i].reclaimed = true;
			ReleaseGroup(fInfos[i].reclaim_sem, 1);
		}
	}

	if (Unlock() != B_OK)
		return B_ERROR;

	if (reclaimedCount == 0) {
		ERROR("shared_buffer_list::RecycleBuffer, BBuffer %p, id = %" B_PRId32
			" NOT reclaimed\n", buffer, id);
		return B_ERROR;
	}

	return B_OK;
}


status_t
SharedBufferList::RemoveBuffer(BBuffer* buffer)
{
	CALLED();

	media_buffer_id id = buffer->ID();

	if (Lock() != B_OK)
		return B_ERROR;

	int32 notRemovedCount = 0;

	for (int32 i = 0; i < fCount; i++) {
		// find the buffer id, and remove it in all groups it belongs to
		if (fInfos[i].id == id) {
			if (!fInfos[i].reclaimed) {
				notRemovedCount++;
				ERROR("SharedBufferList::RequestBuffer, BBuffer %p, id = %"
					B_PRId32 " not reclaimed\n", buffer, id);
				DEBUG_ONLY(debugger("buffer not reclaimed"));
				continue;
			}
			fInfos[i].buffer = NULL;
			fInfos[i].id = -1;
			fInfos[i].reclaim_sem = -1;
		}
	}

	if (Unlock() != B_OK)
		return B_ERROR;

	if (notRemovedCount != 0) {
		ERROR("SharedBufferList::RemoveBuffer, BBuffer %p, id = %" B_PRId32
			" not reclaimed\n", buffer, id);
		return B_ERROR;
	}

	return B_OK;
}



/*!	Returns exactly \a bufferCount buffers from the group specified via its
	\a groupReclaimSem if successful.
*/
status_t
SharedBufferList::GetBufferList(sem_id groupReclaimSem, int32 bufferCount,
	BBuffer** buffers)
{
	CALLED();

	if (Lock() != B_OK)
		return B_ERROR;

	int32 found = 0;

	for (int32 i = 0; i < fCount; i++)
		if (fInfos[i].reclaim_sem == groupReclaimSem) {
			buffers[found++] = fInfos[i].buffer;
			if (found == bufferCount)
				break;
		}

	if (Unlock() != B_OK)
		return B_ERROR;

	return found == bufferCount ? B_OK : B_ERROR;
}


status_t
SharedBufferList::_Init()
{
	CALLED();

	fAtom = 0;
	fLockHolder = 0;
	fGroupGeneration = 0;
	memset(fGroups, 0, sizeof(fGroups));

	for (int32 i = 0; i < kMaxBuffers; i++) {
		fInfos[i].id = -1;
	}
	fCount = 0;

	return B_OK;
}


/*!	Drops the entries of groups whose team is gone - a team that crashed or
	was killed never deletes its groups, and their entries filled the list
	until media_server was restarted (no buffer group could be made on the
	whole system then) - and the holes RemoveBuffer() leaves.
	Call this one with the list locked!
*/
void
SharedBufferList::_RemoveStaleEntries()
{
	int32 removed = 0;
	for (int32 i = 0; i < fCount; i++) {
		if (fInfos[i].id != -1 && _GroupIsAlive(fInfos[i].reclaim_sem))
			continue;

		removed++;
		fCount--;
		if (fCount > 0)
			fInfos[i--] = fInfos[fCount];
	}
	if (removed > 0) {
		ERROR("SharedBufferList: dropped %" B_PRId32 " buffers of groups that "
			"are gone\n", removed);
	}
}


/*!	Used by RequestBuffer, call this one with the list locked!
*/
void
SharedBufferList::_RequestBufferInOtherGroups(sem_id groupReclaimSem,
	media_buffer_id id)
{
	for (int32 i = 0; i < fCount; i++) {
		// find buffers with same id, but belonging to other groups
		if (fInfos[i].id == id && fInfos[i].reclaim_sem != groupReclaimSem) {
			// and mark them as requested
			// TODO: this can deadlock if BBuffers with same media_buffer_id
			// exist in more than one BBufferGroup, and RequestBuffer()
			// is called on both groups (which should not be done).
			status_t status = AcquireGroup(fInfos[i].reclaim_sem, 1,
				B_RELATIVE_TIMEOUT, B_INFINITE_TIMEOUT);

			// try to skip entries that belong to crashed teams
			if (status != B_OK)
				continue;

			if (fInfos[i].reclaimed == false) {
				ERROR("SharedBufferList:: RequestBufferInOtherGroups BBuffer "
					"%p, id = %" B_PRId32 " not reclaimed while requesting\n",
					fInfos[i].buffer, id);
				continue;
			}

			fInfos[i].reclaimed = false;
		}
	}
}


SharedBufferList::_group_info*
SharedBufferList::_Group(sem_id groupKey)
{
	int32 index = (groupKey & 0xffff) - 1;
	if (groupKey <= 0 || index < 0 || index >= kMaxGroups
		|| fGroups[index].key != groupKey)
		return NULL;
	return &fGroups[index];
}


bool
SharedBufferList::_GroupIsAlive(sem_id groupKey)
{
	_group_info* group = _Group(groupKey);
	return group != NULL && team_is_alive(group->team);
}


}	// namespace BPrivate
