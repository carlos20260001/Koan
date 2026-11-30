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


// BMessenger: the members Message.cpp uses, as Messenger.cpp has them.

BApplication* be_app = NULL;
BMessenger be_app_messenger;

BMessenger::BMessenger() : fPort(-1), fHandlerToken(B_NULL_TOKEN), fTeam(-1) {}

BMessenger::BMessenger(const BMessenger& other)
	: fPort(other.fPort), fHandlerToken(other.fHandlerToken), fTeam(other.fTeam)
{
}

BMessenger::BMessenger(const BHandler*, const BLooper*, status_t*) { STUB(); }
BMessenger::~BMessenger() {}

BMessenger&
BMessenger::operator=(const BMessenger& other)
{
	if (this != &other) {
		fPort = other.fPort;
		fHandlerToken = other.fHandlerToken;
		fTeam = other.fTeam;
	}
	return *this;
}

bool
BMessenger::IsValid() const
{
	port_info info;
	return fPort >= 0 && get_port_info(fPort, &info) == B_OK;
}

void
BMessenger::_SetTo(team_id team, port_id port, int32 token)
{
	fTeam = team;
	fPort = port;
	fHandlerToken = token;
}

status_t
BMessenger::SendMessage(BMessage* message, BMessenger replyTo,
	bigtime_t timeout) const
{
	if (message == NULL)
		return B_BAD_VALUE;

	return BMessage::Private(message).SendMessage(fPort, fTeam, fHandlerToken,
		timeout, false, replyTo);
}

status_t
BMessenger::SendMessage(BMessage*, BMessage*, bigtime_t, bigtime_t) const
{
	STUB();
}


// Formats and features not ported to be-message.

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
BPrivate::VRefCache::AdoptCaps(const port_cap_out*, size_t,
	BPrivate::vref_ticket*)
{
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
