/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef X_HOST_H
#define X_HOST_H


#include <Application.h>
#include <Cursor.h>
#include <Locker.h>
#include <OS.h>

#include <map>

#include "XClients.h"
#include <string>
#include <sys/types.h>

#include "HostProtocol.h"


class XWindow;


// The link to yserver: one SOCK_SEQPACKET socket, written from any thread.
class HostConnection {
public:
								HostConnection(int socket);
								~HostConnection();

			int					Socket() const { return fSocket; }
			status_t			Send(uint16 type, const void* body,
									size_t size, int fd = -1);

private:
			int					fSocket;
			BLocker				fLock;
};


// Shows every X top-level of a rootless yserver as a native window
// (PORTING.md M12): starts yserver with one end of a socket pair, reads
// what it says on its own thread, and sends the windows' input back.
class XHost : public BApplication {
public:
								XHost();
	virtual						~XHost();

	virtual	void				ReadyToRun();
	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

			HostConnection*		Connection() { return fConnection; }
			// asks the windows of an X client to close (Quit in Deskbar)
			void				CloseClientWindows(team_id team);
			const BCursor*		Cursor() const { return fCursor; }

			uint64				NextSerial();
			// X pixels per native coordinate unit: the screen's device
			// scale (BScreen::DeviceScale()), so X programs draw at the
			// screen's density. Any thread.
			float				Scale() const
									{ return atomic_get(
										(int32*)&fScaleMilli) / 1000.0f; }

private:
	static	status_t			_ReaderEntry(void* data);
			void				_Reader();
			void				_Handle(uint16 type, const uint8* body,
									size_t size, int fd);

			bool				_UseRunningServer();
			status_t			_StartServer();
			void				_PublishDisplay(const char* display);
			void				_SendHello();
			// The screen's size or scale changed: yserver resizes the root
			// and tells clients the DPI, the windows send their X geometry
			// at the new scale.
			void				_ScreenChanged();

			XWindow*			_Window(uint64 id);
			void				_RemoveWindow(uint64 id);
			void				_Mapped(const uint8* body, size_t size);
			void				_SetCursor(const uint8* body, size_t size);

			void				_Restacked(const server_restacked& restacked);

			void				_SendClipboard();
			void				_SendKeyboardLayout();
			void				_ReceiveClipboard(const uint8* body,
									size_t size, int fd);

			HostConnection*		fConnection;
			pid_t				fServer;
			thread_id			fReader;
			int					fDisplayPipe;
			// The display file x_host wrote for the server it started:
			// removed when that server goes.
			std::string			fDisplayFile;

			BLocker				fWindowsLock;
			std::map<uint64, XWindow*> fWindows;

			BCursor*			fCursor;
			XClients			fClients;
			uint64				fSerial;
			int32				fScaleMilli;
			BRect				fScreenFrame;
			// A hidden window, for B_SCREEN_CHANGED (applications get none)
			BWindow*			fScreenWatcher;
};


// What the screen watcher posts to the application.
static const uint32 kMsgXHostScreenChanged = 'xhSc';
// What x_host posts a window when the scale changed: send the frame again.
static const uint32 kMsgXWindowResendGeometry = 'xwRg';


#endif	// X_HOST_H
