/*
 * BMessage's static setup (its block cache and reply ports), which libbe
 * does when it is loaded; done here when the test binary starts.
 *
 * Distributed under the terms of the MIT License.
 */

#include <Message.h>
#include <MessagePrivate.h>


__attribute__((constructor)) static void
init_message()
{
	BMessage::Private::StaticInit();
}
