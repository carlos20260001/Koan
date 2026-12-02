/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "XClients.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <AppDefs.h>
#include <Application.h>
#include <Autolock.h>
#include <Entry.h>
#include <Roster.h>
#include <String.h>
#include <StringList.h>

#include <DesktopEntry.h>
#include <RosterPrivate.h>

#include "XHost.h"


// libbe's (Looper.cpp), a friend of BLooper: the looper's port, which the
// roster sends the X client's messages to
port_id _get_looper_port_(const BLooper* looper);


namespace {

const char* kFallbackSignaturePrefix = "application/x-vnd.x11-";

BString
program_of(team_id team)
{
	char link[64];
	snprintf(link, sizeof(link), "/proc/%" B_PRId32 "/exe", team);
	char path[PATH_MAX];
	ssize_t length = readlink(link, path, sizeof(path) - 1);
	if (length <= 0)
		return BString();
	path[length] = '\0';
	// a program replaced while running: "/usr/bin/x (deleted)"
	BString program(path);
	if (program.EndsWith(" (deleted)"))
		program.Truncate(program.Length() - 10);
	return program;
}


BString
base_name(const BString& path)
{
	int32 slash = path.FindLast('/');
	BString name;
	if (slash >= 0)
		path.CopyInto(name, slash + 1, path.Length() - slash - 1);
	else
		name = path;
	return name;
}


BString
fallback_signature(const char* instance, const char* className,
	const BString& program)
{
	BString name(className);
	if (name.IsEmpty())
		name = instance;
	if (name.IsEmpty())
		name = base_name(program);
	if (name.IsEmpty())
		return BString();

	BString signature(kFallbackSignaturePrefix);
	for (int32 i = 0; i < name.Length(); i++) {
		char c = name[i];
		if ((unsigned char)c <= ' ' || (unsigned char)c >= 0x7f
			|| strchr("()<>@,;:\\\"/[]?=", c) != NULL) {
			c = '-';
		}
		signature.Append((char)tolower((unsigned char)c), 1);
	}
	if (signature.Length() >= B_MIME_TYPE_LENGTH)
		signature.Truncate(B_MIME_TYPE_LENGTH - 1);
	return signature;
}

}	// namespace


//	#pragma mark - XClientApp


XClientApp::XClientApp(XHost* host, team_id team)
	:
	BLooper("x client"),
	fHost(host),
	fTeam(team)
{
}


bool
XClientApp::QuitRequested()
{
	// Quit from Deskbar (or BRoster): the client's windows are asked to
	// close; the registration goes with the client's process.
	fHost->CloseClientWindows(fTeam);
	return false;
}


void
XClientApp::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_ARGV_RECEIVED:
		case B_REFS_RECEIVED:
		case B_READY_TO_RUN:
		case B_APP_ACTIVATED:
			// what the roster sends a registered app; nothing to do for an
			// X client
			break;
		default:
			BLooper::MessageReceived(message);
			break;
	}
}


//	#pragma mark - XClients


XClients::XClients(XHost* host)
	:
	fHost(host),
	fLock("x clients")
{
}


XClients::~XClients()
{
	QuitAll();
}


team_id
XClients::ClientMapped(uint32 pid, const char* instance,
	const char* className)
{
	if (pid == 0)
		return -1;
	team_id team = (team_id)pid;
	if (team == getpid())
		return -1;

	BAutolock locker(fLock);
	if (fApps.find(team) != fApps.end() || fForeign.find(team) != fForeign.end())
		return team;
	if (fFailed.find(team) != fFailed.end())
		return -1;

	if (_Register(team, instance, className) != B_OK) {
		fFailed.insert(team);
		return -1;
	}
	return team;
}


void
XClients::AppQuit(team_id team)
{
	XClientApp* app = NULL;
	{
		BAutolock locker(fLock);
		fForeign.erase(team);
		fFailed.erase(team);
		std::map<team_id, XClientApp*>::iterator found = fApps.find(team);
		if (found == fApps.end())
			return;
		app = found->second;
		fApps.erase(found);
	}
	if (app->Lock())
		app->Quit();
}


void
XClients::QuitAll()
{
	std::map<team_id, XClientApp*> apps;
	{
		BAutolock locker(fLock);
		apps.swap(fApps);
		fForeign.clear();
	}
	BRoster::Private roster;
	for (std::map<team_id, XClientApp*>::iterator it = apps.begin();
			it != apps.end(); it++) {
		roster.RemoveApp(it->first);
		if (it->second->Lock())
			it->second->Quit();
	}
}


status_t
XClients::_Register(team_id team, const char* instance, const char* className)
{
	// a client of this machine, still running
	if (kill(team, 0) != 0 && errno == ESRCH)
		return B_BAD_TEAM_ID;
	BString program = program_of(team);
	if (program.IsEmpty())
		return B_NOT_ALLOWED;

	BRoster::Private roster;

	// Already the roster's? A launch through BRoster (a desktop entry, Tracker,
	// Deskbar) pre-registered it: completed here, with our port. x_host's own
	// executable as the ref, which nothing is launching right now: a ref
	// being launched would park the request until that launch has a team.
	app_info appInfo;
	be_app->GetAppInfo(&appInfo);
	entry_ref selfRef = appInfo.ref;
	bool preRegistered = false;
	app_info info;
	if (roster.IsAppRegistered(&selfRef, team, 0, &preRegistered, &info)
			== B_OK) {
		if (!preRegistered) {
			// a native program with X windows (a toolkit with both), or
			// registered before: its windows go to it
			fForeign.insert(team);
			return B_OK;
		}
		XClientApp* app = new(std::nothrow) XClientApp(fHost, team);
		if (app == NULL)
			return B_NO_MEMORY;
		app->Run();
		status_t error = roster.CompleteRegistration(team,
			info.thread >= 0 ? info.thread : team, _get_looper_port_(app));
		if (error != B_OK) {
			if (app->Lock())
				app->Quit();
			return error;
		}
		// The launch registered it B_ARGV_ONLY, which BMessengers refuse:
		// with a port now, Quit from Deskbar must reach it.
		roster.SetAppFlags(team, info.flags & ~B_ARGV_ONLY);
		fApps[team] = app;
		return B_OK;
	}

	// New: by its desktop entry, else by its WM_CLASS.
	BString signature;
	entry_ref ref;
	DesktopEntry entry;
	if (DesktopEntry::FindForClient(instance, className, program.String(),
			entry) == B_OK
		&& get_ref_for_path(entry.Path().String(), &ref) == B_OK) {
		signature = entry.Signature();
	}
	if (signature.IsEmpty()) {
		signature = fallback_signature(instance, className, program);
		if (signature.IsEmpty()
			|| get_ref_for_path(program.String(), &ref) != B_OK) {
			return B_BAD_VALUE;
		}
	}

	XClientApp* app = new(std::nothrow) XClientApp(fHost, team);
	if (app == NULL)
		return B_NO_MEMORY;
	app->Run();

	uint32 token = 0;
	team_id otherTeam = -1;
	// Not B_ARGV_ONLY: BMessengers refuse those, and Quit from Deskbar
	// must reach the looper.
	status_t error = roster.AddApplication(signature.String(), &ref,
		B_MULTIPLE_LAUNCH, team, team, _get_looper_port_(app), true,
		&token, &otherTeam);
	if (error != B_OK) {
		fprintf(stderr, "x_host: registering %s (team %" B_PRId32 "): %s\n",
			signature.String(), team, strerror(error));
		if (app->Lock())
			app->Quit();
		return error;
	}
	fApps[team] = app;
	return B_OK;
}
