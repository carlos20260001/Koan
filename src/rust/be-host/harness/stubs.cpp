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
		fprintf(stderr, "be-host: %s is a stub\n", __PRETTY_FUNCTION__); \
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


// #pragma mark - others


bool BStringList::Add(const BString&) { STUB(); }

extern "C" void debugger(const char* message)
{
	fprintf(stderr, "be-host: debugger(\"%s\")\n", message);
	abort();
}


// #pragma mark - what Message.cpp reaches outside the paths tested


#include <Application.h>
#include <Looper.h>
#include <MessageQueue.h>
#include <Path.h>
#include <Entry.h>
#include <Node.h>

#include <AppMisc.h>
#include <DirectMessageTarget.h>
#include <MessageAdapter.h>
#include <MessagePrivate.h>
#include <MessengerPrivate.h>
#include <TokenSpace.h>
#include <VRefCache.h>
#include <util/KMessage.h>
#include <util/KMessage.h>


namespace BPrivate {

// Every port the tests send to belongs to another team than this one,
// so Message.cpp never looks for a local target.
team_id current_team() { return 1; }

BTokenSpace gDefaultTokens;

}	// namespace BPrivate


BPrivate::BTokenSpace::BTokenSpace() {}
BPrivate::BTokenSpace::~BTokenSpace() {}

status_t
BPrivate::BTokenSpace::AcquireHandlerTarget(int32 token,
	BPrivate::BDirectMessageTarget** _target)
{
	*_target = NULL;
	return B_BAD_VALUE;
}

void BPrivate::BDirectMessageTarget::Release() { STUB(); }
bool BPrivate::BDirectMessageTarget::AddMessage(BMessage*) { STUB(); }
bool BMessageQueue::IsNextMessage(const BMessage*) const { STUB(); }
team_id BLooper::Team() const { STUB(); }


BApplication* be_app = NULL;
BMessenger be_app_messenger;


// Message formats and features the bindings are not tested with.

status_t
BPrivate::MessageAdapter::Unflatten(uint32, BMessage*, const char*)
{
	return B_NOT_A_MESSAGE;
}

status_t
BPrivate::MessageAdapter::Unflatten(uint32, BMessage*, BDataIO*)
{
	return B_NOT_A_MESSAGE;
}

status_t
BPrivate::MessageAdapter::ConvertToKMessage(const BMessage*, KMessage&)
{
	STUB();
}

BPrivate::KMessage::KMessage() { STUB(); }
BPrivate::KMessage::~KMessage() { STUB(); }


// vrefs: messages with B_REF_TYPE/B_NODE_REF_TYPE fields are not tested.

BPrivate::vref_ticket BPrivate::VRefCache::Acquire(vref_id) { STUB(); }

status_t
BPrivate::VRefCache::Release(vref_id, BPrivate::vref_ticket)
{
	STUB();
}

void
BPrivate::VRefCache::AdoptCaps(const port_cap_out*, size_t count,
	BPrivate::vref_ticket*)
{
	// Message.cpp's handle_reply() calls it for every reply, caps or not.
	if (count > 0)
		STUB();
}

// No vref device: Message.cpp then attaches no caps and acquires nothing,
// which is the case be-message covers.
extern "C" dev_t get_vref_dev() { return B_INVALID_DEV; }

status_t
BPrivate::KMessage::SendTo(port_id, int32, port_id, int32, bigtime_t,
	team_id)
{
	STUB();
}
