/*
 * C entry points for be-message: BMessage's interface, one function per
 * member function used. Every call goes to libbe's BMessage.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <string.h>

#include <DataIO.h>
#include <Message.h>
#include <MessagePrivate.h>
#include <Messenger.h>
#include <MessengerPrivate.h>


struct be_target {
	port_id		port;
	int32		token;
	team_id		team;
};


static BMessenger
make_messenger(const be_target& m)
{
	BMessenger messenger;
	BMessenger::Private(messenger).SetTo(m.team, m.port, m.token);
	return messenger;
}


extern "C" {

BMessage*
be_message_new(uint32 what)
{
	return new(std::nothrow) BMessage(what);
}

BMessage*
be_message_clone(const BMessage* other)
{
	return new(std::nothrow) BMessage(*other);
}

void be_message_delete(BMessage* m) { delete m; }
void be_message_assign(BMessage* m, const BMessage* other) { *m = *other; }
uint32 be_message_what(const BMessage* m) { return m->what; }
void be_message_set_what(BMessage* m, uint32 what) { m->what = what; }

status_t
be_message_add_data(BMessage* m, const char* name, type_code type,
	const void* data, ssize_t size, bool fixedSize)
{
	return m->AddData(name, type, data, size, fixedSize);
}

status_t
be_message_find_data(const BMessage* m, const char* name, type_code type,
	int32 index, const void** data, ssize_t* size)
{
	return m->FindData(name, type, index, data, size);
}

status_t
be_message_replace_data(BMessage* m, const char* name, type_code type,
	int32 index, const void* data, ssize_t size)
{
	return m->ReplaceData(name, type, index, data, size);
}

status_t
be_message_set_data(BMessage* m, const char* name, type_code type,
	const void* data, ssize_t size, bool fixedSize)
{
	return m->SetData(name, type, data, size, fixedSize);
}

status_t
be_message_remove_data(BMessage* m, const char* name, int32 index)
{
	return m->RemoveData(name, index);
}

status_t
be_message_remove_name(BMessage* m, const char* name)
{
	return m->RemoveName(name);
}

status_t be_message_make_empty(BMessage* m) { return m->MakeEmpty(); }
bool be_message_is_empty(const BMessage* m) { return m->IsEmpty(); }

bool
be_message_has_data(const BMessage* m, const char* name, type_code type,
	int32 index)
{
	return m->HasData(name, type, index);
}

int32
be_message_count_names(const BMessage* m, type_code type)
{
	return m->CountNames(type);
}

/*!	GetInfo(type, index, ...): \a _name points into the message. */
status_t
be_message_get_info_at(const BMessage* m, type_code type, int32 index,
	const char** _name, type_code* _type, int32* _count)
{
	char* name = NULL;
	status_t status = m->GetInfo(type, index, &name, _type, _count);
	*_name = name;
	return status;
}

status_t
be_message_get_info(const BMessage* m, const char* name, type_code* _type,
	int32* _count, bool* _fixedSize)
{
	return m->GetInfo(name, _type, _count, _fixedSize);
}

status_t
be_message_add_string(BMessage* m, const char* name, const char* string)
{
	return m->AddString(name, string);
}

status_t
be_message_find_string(const BMessage* m, const char* name, int32 index,
	const char** _string)
{
	return m->FindString(name, index, _string);
}

status_t
be_message_replace_string(BMessage* m, const char* name, int32 index,
	const char* string)
{
	return m->ReplaceString(name, index, string);
}

status_t
be_message_add_message(BMessage* m, const char* name, const BMessage* other)
{
	return m->AddMessage(name, other);
}

status_t
be_message_find_message(const BMessage* m, const char* name, int32 index,
	BMessage* out)
{
	return m->FindMessage(name, index, out);
}

/*!	AddMessenger() itself takes the BMessenger by value, and BMessenger's
	copy constructor leaves its 12 reserved bytes uninitialized: they go on
	the wire as whatever was on the stack. This adds the same field with
	those bytes zeroed.
*/
status_t
be_message_add_messenger(BMessage* m, const char* name, be_target target)
{
	BMessenger messenger;
	memset((void*)&messenger, 0, sizeof(messenger));
	BMessenger::Private(messenger).SetTo(target.team, target.port,
		target.token);
	return m->AddData(name, B_MESSENGER_TYPE, &messenger, sizeof(messenger),
		true);
}

status_t
be_message_find_messenger(const BMessage* m, const char* name, int32 index,
	be_target* _target)
{
	BMessenger messenger;
	status_t status = m->FindMessenger(name, index, &messenger);
	if (status == B_OK) {
		BMessenger::Private p(messenger);
		*_target = be_target{p.Port(), p.Token(), p.Team()};
	}
	return status;
}

ssize_t be_message_flattened_size(const BMessage* m) { return m->FlattenedSize(); }

status_t
be_message_flatten(const BMessage* m, char* buffer, ssize_t size)
{
	return m->Flatten(buffer, size);
}

/*!	Unflatten() from a stream over exactly \a size bytes, so a buffer that
	claims more than it holds is refused instead of read past.
*/
status_t
be_message_unflatten(BMessage* m, const void* buffer, size_t size)
{
	BMemoryIO stream(buffer, size);
	return m->Unflatten(&stream);
}

/*!	The header, copied out: 68 bytes, as message_header lays them out. */
void
be_message_header(const BMessage* m, void* out)
{
	BMessage* message = const_cast<BMessage*>(m);
	memcpy(out, BMessage::Private(message).GetMessageHeader(),
		sizeof(BMessage::message_header));
}

size_t be_message_header_size() { return sizeof(BMessage::message_header); }

void
be_message_set_target(BMessage* m, int32 token)
{
	BMessage::Private(m).SetTarget(token);
}

void
be_message_set_reply(BMessage* m, be_target reply)
{
	BMessage::Private(m).SetReply(reply.team, reply.port, reply.token);
}

bool be_message_was_delivered(const BMessage* m) { return m->WasDelivered(); }
bool be_message_is_source_waiting(const BMessage* m) { return m->IsSourceWaiting(); }
bool be_message_is_reply(const BMessage* m) { return m->IsReply(); }
bool be_message_was_dropped(const BMessage* m) { return m->WasDropped(); }
uid_t be_message_sender_uid(const BMessage* m) { return m->SenderUid(); }

/*!	BMessage::Private::SendMessage(): to \a port of team \a portOwner (-1
	if unknown), handler \a token. Replies go to \a replyTo; when that has
	no valid port, to the message's own reply address, then to
	be_app_messenger.
*/
status_t
be_message_send(BMessage* m, port_id port, team_id portOwner, int32 token,
	bigtime_t timeout, bool replyRequired, be_target replyTo)
{
	BMessenger reply = make_messenger(replyTo);
	return BMessage::Private(m).SendMessage(port, portOwner, token, timeout,
		replyRequired, reply);
}

status_t
be_message_send_reply(BMessage* m, BMessage* reply, be_target replyTo,
	bigtime_t timeout)
{
	return m->SendReply(reply, make_messenger(replyTo), timeout);
}

}	// extern "C"
