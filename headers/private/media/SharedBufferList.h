/*
 * Copyright 2009, Axel Dörfler, axeld@pinc-software.de.
 * Copyright 2002, Marcus Overhagen. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SHARED_BUFFER_LIST_H_
#define _SHARED_BUFFER_LIST_H_


#include <Buffer.h>


namespace BPrivate {


class SharedBufferList
{
public:
	static	area_id						Create(SharedBufferList** _list);
	static	SharedBufferList*			Get();
	static	void						Invalidate();

			void						Put();
			void 						DeleteGroupAndPut(
											sem_id groupReclaimSem);

			status_t					Lock();
			status_t					Unlock();

			status_t					AddBuffer(sem_id groupReclaimSem,
											const buffer_clone_info& info,
											BBuffer** buffer);
			status_t					RemoveBuffer(BBuffer* buffer);

			// Call AddBuffer and CheckID locked
			status_t					AddBuffer(sem_id groupReclaimSem,
											BBuffer* buffer);
			status_t					CheckID(sem_id groupSem,
											media_buffer_id id) const;

			status_t					RequestBuffer(sem_id groupReclaimSem,
											int32 buffersInGroup, size_t size,
											media_buffer_id wantID,
											BBuffer** _buffer,
											bigtime_t timeout);

			status_t					RecycleBuffer(BBuffer* buffer);

			status_t					GetBufferList(sem_id groupReclaimSem,
											int32 bufferCount,
											BBuffer** buffers);

			// A group's key and its count of reclaimed buffers live in the
			// list itself, which every team maps: a semaphore is only
			// valid in the team that made it, and another team released
			// or waited on someone else's semaphore with the same id.
			sem_id						RegisterGroup();
			void						UnregisterGroup(sem_id groupKey);
			status_t					AcquireGroup(sem_id groupKey,
											int32 count, uint32 flags,
											bigtime_t timeout);
			status_t					ReleaseGroup(sem_id groupKey,
											int32 count);
private:
	struct _shared_buffer_info {
		media_buffer_id			id;
		BBuffer*				buffer;
		bool 					reclaimed;
		// The reclaim_sem belonging to the BBufferGroup of this BBuffer
		// is also used as a unique identifier of the group
		sem_id					reclaim_sem;
	};

	struct _group_info {
		int32					key;
			// 0 when the slot is free
		int32					count;
			// reclaimed buffers, the futex word
		int32					waiters;
		int32					team;
	};

	// 16 bytes per buffer and per group
	enum { kMaxBuffers = 2047, kMaxGroups = 1024 };

			status_t					_Init();
			void						_RemoveStaleEntries();
			void 						_RequestBufferInOtherGroups(
											sem_id groupReclaimSem,
											media_buffer_id id);
			_group_info*				_Group(sem_id groupKey);
			bool						_GroupIsAlive(sem_id groupKey);

private:
			int32						fAtom;
				// the lock's futex word: 0 free, 1 held, 2 contended
			int32						fLockHolder;
				// the team holding it, so a dead holder can be noticed
			int32						fGroupGeneration;
			_group_info					fGroups[kMaxGroups];

			_shared_buffer_info			fInfos[kMaxBuffers];
			int32						fCount;
};


}	// namespace BPrivate


#endif	// _SHARED_BUFFER_LIST_H_
