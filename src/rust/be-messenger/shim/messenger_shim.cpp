/*
 * C entry points for be-messenger: BMessenger's interface, one function per
 * member function used. Every call goes to libbe.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>

#include <Message.h>
#include <Messenger.h>
#include <MessengerPrivate.h>


struct be_target {
	port_id		port;
	int32		token;
	team_id		team;
};


extern "C" {

BMessenger*
be_messenger_new()
{
	return new(std::nothrow) BMessenger();
}

BMessenger*
be_messenger_new_target(be_target target)
{
	BMessenger* messenger = new(std::nothrow) BMessenger();
	if (messenger != NULL) {
		BMessenger::Private(messenger).SetTo(target.team, target.port,
			target.token);
	}
	return messenger;
}

/*!	BMessenger(signature, team, &result): asks the roster for the running
	application.
*/
BMessenger*
be_messenger_new_signature(const char* signature, team_id team,
	status_t* _result)
{
	return new(std::nothrow) BMessenger(signature, team, _result);
}

BMessenger*
be_messenger_clone(const BMessenger* other)
{
	return new(std::nothrow) BMessenger(*other);
}

void be_messenger_delete(BMessenger* m) { delete m; }
void be_messenger_assign(BMessenger* m, const BMessenger* other) { *m = *other; }

bool
be_messenger_equals(const BMessenger* m, const BMessenger* other)
{
	return *m == *other;
}

void
be_messenger_target(const BMessenger* m, be_target* _target)
{
	BMessenger::Private p(const_cast<BMessenger*>(m));
	*_target = be_target{p.Port(), p.Token(), p.Team()};
}

bool be_messenger_is_valid(const BMessenger* m) { return m->IsValid(); }
team_id be_messenger_team(const BMessenger* m) { return m->Team(); }
bool be_messenger_is_target_local(const BMessenger* m) { return m->IsTargetLocal(); }
uint32 be_messenger_hash_value(const BMessenger* m) { return m->HashValue(); }

/*!	SendMessage(message, replyTo, timeout); \a replyTo may be NULL for no
	reply address (libbe then uses be_app_messenger).
*/
status_t
be_messenger_send(const BMessenger* m, BMessage* message,
	const BMessenger* replyTo, bigtime_t timeout)
{
	return m->SendMessage(message, replyTo != NULL ? *replyTo : BMessenger(),
		timeout);
}

/*!	SendMessage(message, reply, deliveryTimeout, replyTimeout): sends and
	waits for the reply.
*/
status_t
be_messenger_send_and_wait(const BMessenger* m, BMessage* message,
	BMessage* reply, bigtime_t deliveryTimeout, bigtime_t replyTimeout)
{
	return m->SendMessage(message, reply, deliveryTimeout, replyTimeout);
}

}	// extern "C"
