/*
 * What Messenger.cpp reaches outside the paths the host tests use: loopers
 * and handlers of this team, the roster and the launch daemon. Every stub
 * aborts.
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdio.h>
#include <stdlib.h>

#include <Handler.h>
#include <Looper.h>
#include <Message.h>
#include <Roster.h>

#include <LaunchRoster.h>
#include <LooperList.h>
#include <TokenSpace.h>

#define STUB() \
	do { \
		fprintf(stderr, "be-host: %s is a stub\n", __PRETTY_FUNCTION__); \
		abort(); \
	} while (false)


BLooper* BHandler::Looper() const { STUB(); }
bool BLooper::Lock() { STUB(); }
void BLooper::Unlock() { STUB(); }
status_t BLooper::LockWithTimeout(bigtime_t) { STUB(); }

bool BPrivate::BLooperList::Lock() { STUB(); }
void BPrivate::BLooperList::Unlock() { STUB(); }
bool BPrivate::BLooperList::IsLooperValid(const BLooper*) { STUB(); }
BLooper* BPrivate::BLooperList::LooperForPort(port_id) { STUB(); }

status_t
BPrivate::BTokenSpace::GetToken(int32, int16, void**) const
{
	STUB();
}

status_t
BRoster::GetAppInfo(const char*, app_info*) const
{
	STUB();
}

status_t
BRoster::GetRunningAppInfo(team_id, app_info*) const
{
	STUB();
}

BLaunchRoster::BLaunchRoster() { STUB(); }
BLaunchRoster::~BLaunchRoster() {}
status_t BLaunchRoster::GetData(const char*, BMessage&) { STUB(); }
