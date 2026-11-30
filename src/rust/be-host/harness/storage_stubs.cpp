/*
 * The storage kit, as far as app_server's font code reaches it. node_ref is
 * libbe's, as it behaves with no vref device (be-host's case, see
 * stubs.cpp): its vref slot calls do nothing. (BEntry and BPath, reached
 * by loading fonts from files, are left out: the host tests load fonts
 * from memory.)
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdio.h>
#include <stdlib.h>

#include <Entry.h>
#include <Node.h>
#include <Statable.h>

#include <storage_support.h>

#include <VRefCache.h>

#define STUB() \
	do { \
		fprintf(stderr, "be-host: %s is a stub\n", __PRETTY_FUNCTION__); \
		abort(); \
	} while (false)


node_ref::node_ref()
	:
	virtual_device(B_INVALID_DEV),
	virtual_node(B_INVALID_INO),
	real_device(B_INVALID_DEV),
	real_node(B_INVALID_INO),
	cache_ticket(BPrivate::B_INVALID_VREF_TICKET),
	team(-1)
{
}


node_ref::node_ref(const node_ref& other)
	:
	virtual_device(other.virtual_device),
	virtual_node(other.virtual_node),
	real_device(other.real_device),
	real_node(other.real_node),
	cache_ticket(BPrivate::B_INVALID_VREF_TICKET),
	team(other.team)
{
}


node_ref::~node_ref()
{
}


// entry_ref, as libbe's (Entry.cpp) with no vref device: its slot
// release does nothing.

entry_ref::entry_ref()
	:
	virtual_device(B_INVALID_DEV),
	virtual_directory(B_INVALID_INO),
	name(NULL),
	real_device(B_INVALID_DEV),
	real_directory(B_INVALID_INO),
	cache_ticket(BPrivate::B_INVALID_VREF_TICKET),
	team(-1)
{
}


entry_ref::~entry_ref()
{
	free(name);
}


dev_t entry_ref::vdevice() const { return virtual_device; }
ino_t entry_ref::vdirectory() const { return virtual_directory; }


namespace BPrivate {
namespace Storage {

// storage_support.cpp
bool
is_absolute_path(const char* path)
{
	return (path && path[0] == '/');
}

}	// namespace Storage
}	// namespace BPrivate


// BEntry and BStatable: only BPath's normalization reaches them (resolving
// a path through the file system), which fonts loaded from memory never
// ask for. Every member aborts; the virtual ones are defined so that the
// vtables are emitted.

BStatable::~BStatable() {}
status_t BStatable::GetStatX(struct statx*) const { STUB(); }
void BStatable::_OhSoStatable2() { STUB(); }
void BStatable::_OhSoStatable3() { STUB(); }

BEntry::BEntry() { STUB(); }
BEntry::~BEntry() {}
status_t BEntry::SetTo(const char*, bool) { STUB(); }
status_t BEntry::GetRef(entry_ref*) const { STUB(); }
status_t BEntry::GetNodeRef(node_ref*) const { STUB(); }
status_t BEntry::GetStat(struct stat*) const { STUB(); }
status_t BEntry::GetStatX(struct statx*) const { STUB(); }
status_t BEntry::_GetStat(struct stat_beos*) const { STUB(); }
status_t BEntry::set_stat(struct stat&, uint32) { STUB(); }
void BEntry::_PennyEntry1() { STUB(); }
void BEntry::_PennyEntry2() { STUB(); }
void BEntry::_PennyEntry3() { STUB(); }
void BEntry::_PennyEntry4() { STUB(); }
void BEntry::_PennyEntry5() { STUB(); }
void BEntry::_PennyEntry6() { STUB(); }

extern "C" status_t
_kern_entry_ref_to_path(dev_t, ino_t, const char*, char*, size_t)
{
	STUB();
}
