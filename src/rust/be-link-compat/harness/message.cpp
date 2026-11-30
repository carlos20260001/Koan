/*
 * The C API over libbe's BMessage (Message.cpp) for be-message's
 * compatibility tests. Messages live in the fake kernel's world of
 * harness.cpp: one process, every team.
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdlib.h>
#include <string.h>

#include <Message.h>
#include <MessagePrivate.h>
#include <Messenger.h>
#include <MessengerPrivate.h>


extern "C" {

void
compat_message_init()
{
	static bool sInitialized = false;
	if (!sInitialized) {
		BMessage::Private::StaticInit();
		sInitialized = true;
	}
}

size_t compat_sizeof_bmessage_header()
{
	return sizeof(BMessage::message_header);
}

size_t compat_sizeof_field_header() { return sizeof(BMessage::field_header); }
size_t compat_sizeof_messenger() { return sizeof(BMessenger); }
int32 compat_port_message_code() { return kPortMessageCode; }

BMessage*
compat_msg_new(uint32 what)
{
	compat_message_init();
	return new BMessage(what);
}

void compat_msg_delete(BMessage* m) { delete m; }
void compat_msg_set_what(BMessage* m, uint32 what) { m->what = what; }
uint32 compat_msg_what(BMessage* m) { return m->what; }

status_t
compat_msg_add_data(BMessage* m, const char* name, type_code type,
	const void* data, ssize_t size, bool fixedSize)
{
	return m->AddData(name, type, data, size, fixedSize);
}

status_t
compat_msg_find_data(BMessage* m, const char* name, type_code type,
	int32 index, const void** data, ssize_t* size)
{
	return m->FindData(name, type, index, data, size);
}

status_t
compat_msg_replace_data(BMessage* m, const char* name, type_code type,
	int32 index, const void* data, ssize_t size)
{
	return m->ReplaceData(name, type, index, data, size);
}

status_t
compat_msg_set_data(BMessage* m, const char* name, type_code type,
	const void* data, ssize_t size, bool fixedSize)
{
	return m->SetData(name, type, data, size, fixedSize);
}

status_t
compat_msg_remove_data(BMessage* m, const char* name, int32 index)
{
	return m->RemoveData(name, index);
}

status_t
compat_msg_remove_name(BMessage* m, const char* name)
{
	return m->RemoveName(name);
}

status_t compat_msg_make_empty(BMessage* m) { return m->MakeEmpty(); }

bool
compat_msg_has_data(BMessage* m, const char* name, type_code type, int32 index)
{
	return m->HasData(name, type, index);
}

int32
compat_msg_count_names(BMessage* m, type_code type)
{
	return m->CountNames(type);
}

/*!	GetInfo(type, index): the name is copied into \a name (up to
	\a capacity bytes, NUL-terminated).
*/
status_t
compat_msg_get_info_at(BMessage* m, type_code type, int32 index, char* name,
	size_t capacity, type_code* _type, int32* _count)
{
	char* found = NULL;
	status_t status = m->GetInfo(type, index, &found, _type, _count);
	if (status == B_OK) {
		strncpy(name, found, capacity);
		name[capacity - 1] = '\0';
	}
	return status;
}

status_t
compat_msg_get_info(BMessage* m, const char* name, type_code* _type,
	int32* _count, bool* _fixedSize)
{
	return m->GetInfo(name, _type, _count, _fixedSize);
}

status_t
compat_msg_add_message(BMessage* m, const char* name, BMessage* other)
{
	return m->AddMessage(name, other);
}

/*!	What AddMessenger() stores, with the messenger's reserved bytes zeroed.
	AddMessenger() itself takes the messenger by value, and BMessenger's
	copy constructor leaves the 12 reserved bytes uninitialized: libbe sends
	whatever was on the stack there. be-message sends zeroes.
*/
status_t
compat_msg_add_messenger(BMessage* m, const char* name, team_id team,
	port_id port, int32 token)
{
	BMessenger messenger;
	memset((void*)&messenger, 0, sizeof(messenger));
	BMessenger::Private(messenger).SetTo(team, port, token);
	return m->AddData(name, B_MESSENGER_TYPE, &messenger, sizeof(messenger),
		true);
}


ssize_t compat_msg_flattened_size(BMessage* m) { return m->FlattenedSize(); }

status_t
compat_msg_flatten(BMessage* m, char* buffer, ssize_t size)
{
	return m->Flatten(buffer, size);
}

status_t
compat_msg_unflatten(BMessage* m, const char* buffer)
{
	return m->Unflatten(buffer);
}

/*!	_SendMessage() to \a port, owned by \a portOwner, with \a replyTo made
	of the given team, port and token (a port of -1 makes it invalid).
*/
status_t
compat_msg_send(BMessage* m, port_id port, team_id portOwner, int32 token,
	bool replyRequired, team_id replyTeam, port_id replyPort,
	int32 replyToken)
{
	BMessenger replyTo;
	BMessenger::Private(replyTo).SetTo(replyTeam, replyPort, replyToken);
	return BMessage::Private(m).SendMessage(port, portOwner, token,
		B_INFINITE_TIMEOUT, replyRequired, replyTo);
}

uint32
compat_msg_flags(BMessage* m)
{
	return BMessage::Private(m).GetMessageHeader()->flags;
}

}	// extern "C"


extern "C" void
compat_msg_forget_reply(BMessage* m)
{
	// A message waiting for a reply sends B_NO_REPLY when deleted; the
	// tests' messages have nobody to send it to.
	BMessage::Private(m).GetMessageHeader()->flags |= MESSAGE_FLAG_REPLY_DONE;
}
