/*
 * What the compiled libbe sources reference but the link code never
 * reaches: archiving and BMessage. Every stub aborts, so a test that does
 * reach one fails loudly instead of passing on made-up behaviour.
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdio.h>
#include <stdlib.h>

#define STUB() \
	do { \
		fprintf(stderr, "be-link-compat: %s is a stub\n", __PRETTY_FUNCTION__); \
		abort(); \
	} while (false)


#include <Archivable.h>
#include <Message.h>
#include <OS.h>
#include <StringList.h>


// #pragma mark - BArchivable


BArchivable::BArchivable() : fArchivingToken(0) {}
BArchivable::BArchivable(BMessage*) : fArchivingToken(0) {}
BArchivable::~BArchivable() {}
status_t BArchivable::Archive(BMessage*, bool) const { STUB(); }
BArchivable* BArchivable::Instantiate(BMessage*) { STUB(); }
status_t BArchivable::Perform(perform_code, void*) { STUB(); }
status_t BArchivable::AllUnarchived(const BMessage*) { STUB(); }
status_t BArchivable::AllArchived(BMessage*) const { STUB(); }
void BArchivable::_ReservedArchivable3() { STUB(); }

bool validate_instantiation(BMessage*, const char*) { STUB(); }


// #pragma mark - BMessage


status_t
BMessage::AddData(const char*, type_code, const void*, ssize_t, bool, int32)
{
	STUB();
}

status_t BMessage::AddFloat(const char*, float) { STUB(); }
status_t BMessage::AddInt32(const char*, int32) { STUB(); }
status_t BMessage::AddPoint(const char*, BPoint) { STUB(); }
status_t BMessage::AddString(const char*, const char*) { STUB(); }

status_t
BMessage::FindData(const char*, type_code, int32, const void**, ssize_t*) const
{
	STUB();
}

status_t BMessage::FindFloat(const char*, float*) const { STUB(); }
status_t BMessage::FindFloat(const char*, int32, float*) const { STUB(); }
status_t BMessage::FindInt32(const char*, int32*) const { STUB(); }
status_t BMessage::FindInt32(const char*, int32, int32*) const { STUB(); }
status_t BMessage::GetInfo(const char*, type_code*, int32*) const { STUB(); }


// #pragma mark - others


bool BStringList::Add(const BString&) { STUB(); }

extern "C" void debugger(const char* message)
{
	fprintf(stderr, "be-link-compat: debugger(\"%s\")\n", message);
	abort();
}
