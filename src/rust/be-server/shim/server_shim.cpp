/*
 * C entry points for be-server: a BServer whose hooks call into Rust.
 *
 * Constructing it is what registers the application: BApplication's
 * constructor registers the signature with the registrar (and, on this
 * tree, the launch daemon), as the C++ app_server's AppServer does. Run()
 * then runs its looper in the calling thread and hands every message it
 * does not dispatch elsewhere to MessageReceived().
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>

#include <Message.h>
#include <Messenger.h>

#include <Server.h>


extern "C" {

/*!	The Rust side's hooks. \c message returns whether it handled the
	message; when it did not, BServer's own MessageReceived() gets it.
*/
struct be_server_hooks {
	void*	cookie;
	bool	(*message)(void* cookie, BMessage* message);
	void	(*ready)(void* cookie);
	bool	(*quit_requested)(void* cookie);
};

}


namespace {

class RustServer : public BServer {
public:
	RustServer(const char* signature, const char* looperName, port_id port,
			bool initGUI, status_t* error, const be_server_hooks& hooks)
		:
		BServer(signature, looperName, port, initGUI, error),
		fHooks(hooks)
	{
	}

	virtual void
	MessageReceived(BMessage* message)
	{
		if (!fHooks.message(fHooks.cookie, message))
			BServer::MessageReceived(message);
	}

	virtual void
	ReadyToRun()
	{
		fHooks.ready(fHooks.cookie);
	}

	virtual bool
	QuitRequested()
	{
		return fHooks.quit_requested(fHooks.cookie);
	}

private:
	be_server_hooks		fHooks;
};

}	// namespace


extern "C" {

/*!	A registered BServer. \a _error gets the constructor's result; the
	object exists (and must be deleted) whatever it is.
*/
BServer*
be_server_new(const char* signature, const char* looperName, port_id port,
	bool initGUI, status_t* _error, const be_server_hooks* hooks)
{
	*_error = B_OK;
	BServer* server = new(std::nothrow) RustServer(signature, looperName, port,
		initGUI, _error, *hooks);
	if (server == NULL)
		*_error = B_NO_MEMORY;
	return server;
}

void be_server_delete(BServer* s) { delete s; }

/*!	Run(): the looper, in this thread, until the application quits. */
thread_id be_server_run(BServer* s) { return s->Run(); }

status_t be_server_init_gui_context(BServer* s) { return s->InitGUIContext(); }

/*!	PostMessage(): a copy of \a message into the server's queue. */
status_t
be_server_post_message(BServer* s, BMessage* message)
{
	return s->PostMessage(message);
}

/*!	A messenger for the server (its preferred handler). */
BMessenger*
be_server_messenger(BServer* s)
{
	return new(std::nothrow) BMessenger(s);
}

/*!	DetachCurrentMessage(): the message being handled, now the caller's. */
BMessage*
be_server_detach_current_message(BServer* s)
{
	return s->DetachCurrentMessage();
}

}	// extern "C"
