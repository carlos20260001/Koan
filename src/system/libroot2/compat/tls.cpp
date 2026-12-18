/*
 * Copyright 2018, Dario Casalinuovo. All rights reserved.
 * Distributed under the terms of the LGPL License.
 */

#include <TLS.h>

#include <atomic>

#include <tls.h>


// Haiku's TLS API on 64 slots per thread. Slots, not pthread keys:
// tls_address() hands out the address of a thread's slot (libnetwork's
// h_errno, programs that keep their state there), which a pthread key
// cannot give. Indexes are allocated process-wide, from the first slot
// the system leaves free, as on Haiku.
static thread_local void* sSlots[TLS_MAX_KEYS];
static std::atomic<int32> sNextSlot(TLS_FIRST_FREE_SLOT);


static inline bool
valid_slot(int32 index)
{
	return index >= 0 && index < TLS_MAX_KEYS;
}


extern int32
tls_allocate()
{
	int32 index = sNextSlot.fetch_add(1, std::memory_order_relaxed);
	if (!valid_slot(index))
		return B_NO_MEMORY;
	return index;
}


extern void*
tls_get(int32 index)
{
	if (!valid_slot(index))
		return NULL;
	return sSlots[index];
}


extern void**
tls_address(int32 index)
{
	if (!valid_slot(index))
		return NULL;
	return &sSlots[index];
}


extern void
tls_set(int32 index, void* data)
{
	if (valid_slot(index))
		sSlots[index] = data;
}
