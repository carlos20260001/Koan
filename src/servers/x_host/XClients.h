/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef X_CLIENTS_H
#define X_CLIENTS_H


#include <map>
#include <set>

#include <Locker.h>
#include <Looper.h>
#include <OS.h>


class XHost;


/*!	An X program as an application of the native desktop: registered with
	the roster under its own team (the X client's process) and signature,
	with a looper of x_host's as its port. Deskbar lists it with its
	windows (which x_host presents as its team), its name and icon; a Quit
	from there closes its windows.
*/
class XClientApp : public BLooper {
public:
								XClientApp(XHost* host, team_id team);

			team_id				Team() const { return fTeam; }

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

private:
			XHost*				fHost;
			team_id				fTeam;
};


/*!	The X clients x_host has windows of, by process. The signature comes
	from the freedesktop.org desktop entry that matches the client
	(StartupWMClass, then the WM_CLASS against the desktop file ID, then the
	program), else from its WM_CLASS.
*/
class XClients {
public:
								XClients(XHost* host);
								~XClients();

			// The team a window of the client \a pid is to be presented as
			// (registering the client when it is new), or -1 to keep
			// x_host's.
			team_id				ClientMapped(uint32 pid, const char* instance,
									const char* className);
			// The roster says the team is gone.
			void				AppQuit(team_id team);
			void				QuitAll();

private:
			status_t			_Register(team_id team, const char* instance,
									const char* className);

private:
			XHost*				fHost;
			BLocker				fLock;
			std::map<team_id, XClientApp*> fApps;
			std::set<team_id>	fForeign;
				// registered by someone else (a native program)
			std::set<team_id>	fFailed;
};


#endif	// X_CLIENTS_H
