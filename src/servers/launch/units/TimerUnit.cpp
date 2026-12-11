/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "TimerUnit.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <fstream>


namespace units {


static const char* const kStampDirectory = "/var/lib/launch_daemon/timers";
static const int64_t kDefaultAccuracy = 60000000LL;
static const int64_t kDefaultTriggerLimitInterval = 2000000LL;
static const int kDefaultTriggerLimitBurst = 200;


static int64_t
clock_microseconds(clockid_t clock)
{
	struct timespec now;
	clock_gettime(clock, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}


TimerClock
TimerClock::Now()
{
	TimerClock now;
	now.realtime = clock_microseconds(CLOCK_REALTIME);
	now.boottime = clock_microseconds(CLOCK_BOOTTIME);
	return now;
}


/*!	FNV-1a over the bytes, then the splitmix64 finalizer so that the low
	bits (which the modulo of a delay uses) depend on every input byte.
*/
uint64_t
stable_hash(const std::string& text)
{
	uint64_t hash = 0xcbf29ce484222325ULL;
	for (size_t i = 0; i < text.size(); i++) {
		hash ^= (unsigned char)text[i];
		hash *= 0x100000001b3ULL;
	}
	hash ^= hash >> 30;
	hash *= 0xbf58476d1ce4e5b9ULL;
	hash ^= hash >> 27;
	hash *= 0x94d049bb133111ebULL;
	hash ^= hash >> 31;
	return hash;
}


static void
make_directories(const std::string& path)
{
	for (size_t slash = path.find('/', 1); slash != std::string::npos;
			slash = path.find('/', slash + 1)) {
		mkdir(path.substr(0, slash).c_str(), 0755);
	}
	mkdir(path.c_str(), 0755);
}


TimerUnit::TimerUnit()
	:
	fPersistent(false),
	fRandomizedDelay(0),
	fFixedRandomDelay(false),
	fAccuracy(kDefaultAccuracy),
	fRemainAfterElapse(true),
	fTriggerLimitInterval(kDefaultTriggerLimitInterval),
	fTriggerLimitBurst(kDefaultTriggerLimitBurst),
	fActive(false),
	fStartup(0),
	fActivated(0),
	fServiceStartedAt(-1),
	fServiceStoppedAt(-1),
	fLastTrigger(-1),
	fLastTriggerBoot(-1),
	fReference(0),
	fCatchUp(false),
	fCalendarDirty(true),
	fMonotonicBase(-2),
	fNextMonotonic(-1),
	fRealtimeBase(-1),
	fNextRealtime(-1),
	fRandom(std::random_device()())
{
}


bool
TimerUnit::Configure(const Unit& unit, const std::string& root,
	std::string* error, std::vector<std::string>* notes)
{
	const UnitFile& file = unit.file;
	fName = unit.name;
	fRoot = root;
	fService = unit.triggers;
	if (fService.empty()) {
		fService = unit.prefix + (unit.instance.empty() ? ""
			: "@" + unit.instance) + ".service";
	}

	struct Spans {
		static bool Read(const UnitFile& file, const char* key,
			std::vector<int64_t>& spans, std::string* error)
		{
			spans.clear();
			std::vector<std::string> values = file.Values("Timer", key);
			for (size_t i = 0; i < values.size(); i++) {
				int64_t span;
				if (!parse_time_span(values[i], span)) {
					if (error != NULL) {
						*error = std::string("invalid ") + key + "= value '"
							+ values[i] + "'";
					}
					return false;
				}
				if (span != kInfinity)
					spans.push_back(span);
			}
			return true;
		}
	};
	if (!Spans::Read(file, "OnActiveSec", fOnActive, error)
		|| !Spans::Read(file, "OnBootSec", fOnBoot, error)
		|| !Spans::Read(file, "OnStartupSec", fOnStartup, error)
		|| !Spans::Read(file, "OnUnitActiveSec", fOnUnitActive, error)
		|| !Spans::Read(file, "OnUnitInactiveSec", fOnUnitInactive, error))
		return false;

	fCalendar.clear();
	std::vector<std::string> events = file.Values("Timer", "OnCalendar");
	for (size_t i = 0; i < events.size(); i++) {
		CalendarEvent event;
		std::string why;
		if (!event.Parse(events[i], &why, root)) {
			if (error != NULL) {
				*error = "invalid calendar expression '" + events[i] + "': "
					+ why;
			}
			return false;
		}
		fCalendar.push_back(event);
	}

	struct Span {
		static bool Read(const UnitFile& file, const char* key,
			int64_t fallback, int64_t& span, std::string* error)
		{
			span = fallback;
			std::string value = file.Value("Timer", key);
			if (value.empty())
				return true;
			if (!parse_time_span(value, span)) {
				if (error != NULL) {
					*error = std::string("invalid ") + key + "= value '"
						+ value + "'";
				}
				return false;
			}
			return true;
		}
	};
	if (!Span::Read(file, "RandomizedDelaySec", 0, fRandomizedDelay, error)
		|| !Span::Read(file, "AccuracySec", kDefaultAccuracy, fAccuracy,
			error)
		|| !Span::Read(file, "TriggerLimitIntervalSec",
			kDefaultTriggerLimitInterval, fTriggerLimitInterval, error))
		return false;
	if (fRandomizedDelay == kInfinity)
		fRandomizedDelay = 0;

	std::string burst = file.Value("Timer", "TriggerLimitBurst");
	fTriggerLimitBurst = kDefaultTriggerLimitBurst;
	if (!burst.empty()) {
		char* end;
		long value = strtol(burst.c_str(), &end, 10);
		if (*end != '\0' || value < 0) {
			if (error != NULL)
				*error = "invalid TriggerLimitBurst= value '" + burst + "'";
			return false;
		}
		fTriggerLimitBurst = (int)value;
	}

	fPersistent = file.Bool("Timer", "Persistent", false);
	fFixedRandomDelay = file.Bool("Timer", "FixedRandomDelay", false);
	fRemainAfterElapse = file.Bool("Timer", "RemainAfterElapse", true);
	if (file.Bool("Timer", "WakeSystem", false) && notes != NULL)
		notes->push_back(fName + ": WakeSystem= is not applied");

	fMachineId.clear();
	std::ifstream stream((root + "/etc/machine-id").c_str());
	std::getline(stream, fMachineId);
	fMachineId = trim(fMachineId);
	if (fFixedRandomDelay && fRandomizedDelay > 0 && fMachineId.empty()
		&& notes != NULL) {
		notes->push_back(fName
			+ ": no /etc/machine-id, FixedRandomDelay= uses the unit name only");
	}
	return true;
}


int64_t
TimerUnit::RandomDelay()
{
	if (fRandomizedDelay <= 0)
		return 0;
	if (fFixedRandomDelay)
		return (int64_t)(stable_hash(fMachineId + "\n" + fName)
			% (uint64_t)fRandomizedDelay);
	std::uniform_int_distribution<int64_t> distribution(0,
		fRandomizedDelay - 1);
	return distribution(fRandom);
}


std::string
TimerUnit::StampPath() const
{
	return fRoot + kStampDirectory + "/" + fName;
}


bool
TimerUnit::_ReadStamp(int64_t& realtime) const
{
	std::ifstream stream(StampPath().c_str());
	long long value;
	if (!(stream >> value))
		return false;
	realtime = value;
	return true;
}


void
TimerUnit::_WriteStamp(int64_t realtime) const
{
	make_directories(fRoot + kStampDirectory);
	std::string path = StampPath();
	std::string temporary = path + ".tmp";
	FILE* file = fopen(temporary.c_str(), "we");
	if (file == NULL)
		return;
	fprintf(file, "%lld\n", (long long)realtime);
	if (fclose(file) == 0)
		rename(temporary.c_str(), path.c_str());
	else
		unlink(temporary.c_str());
}


void
TimerUnit::Activate(const TimerClock& now)
{
	fActive = true;
	fActivated = now.boottime;
	fReference = now.realtime;
	fCatchUp = false;
	fCalendarDirty = true;
	fMonotonicBase = -2;

	int64_t stamp;
	if (fPersistent && !fCalendar.empty() && _ReadStamp(stamp)) {
		fLastTrigger = stamp;
		for (size_t i = 0; i < fCalendar.size(); i++) {
			int64_t next;
			if (fCalendar[i].Next(stamp, next) && next <= now.realtime)
				fCatchUp = true;
		}
	}
}


void
TimerUnit::Deactivate()
{
	fActive = false;
	fCatchUp = false;
	fNextMonotonic = -1;
	fNextRealtime = -1;
}


void
TimerUnit::ServiceStarted(int64_t boottime)
{
	fServiceStartedAt = boottime;
}


void
TimerUnit::ServiceStopped(int64_t boottime)
{
	fServiceStoppedAt = boottime;
}


void
TimerUnit::ClockChanged(const TimerClock& now)
{
	if (fReference > now.realtime)
		fReference = now.realtime;
	fCalendarDirty = true;
}


/*!	The earliest monotonic deadline (CLOCK_BOOTTIME) that has not elapsed
	yet: a deadline at or before the last trigger counts as elapsed.
*/
int64_t
TimerUnit::_MonotonicBase() const
{
	struct Earliest {
		int64_t	best;
		int64_t	lastTrigger;

		void Consider(int64_t deadline)
		{
			if (lastTrigger >= 0 && deadline <= lastTrigger)
				return;
			if (best < 0 || deadline < best)
				best = deadline;
		}
	} earliest = { -1, fLastTriggerBoot };

	for (size_t i = 0; i < fOnActive.size(); i++)
		earliest.Consider(fActivated + fOnActive[i]);
	for (size_t i = 0; i < fOnBoot.size(); i++)
		earliest.Consider(fOnBoot[i]);
	for (size_t i = 0; i < fOnStartup.size(); i++)
		earliest.Consider(fStartup + fOnStartup[i]);
	if (fServiceStartedAt >= 0) {
		for (size_t i = 0; i < fOnUnitActive.size(); i++)
			earliest.Consider(fServiceStartedAt + fOnUnitActive[i]);
	}
	if (fServiceStoppedAt >= 0) {
		for (size_t i = 0; i < fOnUnitInactive.size(); i++)
			earliest.Consider(fServiceStoppedAt + fOnUnitInactive[i]);
	}
	return earliest.best;
}


void
TimerUnit::Update(const TimerClock& now)
{
	if (!fActive) {
		fNextMonotonic = -1;
		fNextRealtime = -1;
		return;
	}

	int64_t base = _MonotonicBase();
	if (base != fMonotonicBase) {
		// a new deadline draws a new random delay
		fMonotonicBase = base;
		fNextMonotonic = base < 0 ? -1 : base + RandomDelay();
	}

	if (fCalendarDirty) {
		if (fReference > now.realtime)
			fReference = now.realtime;
		int64_t best = -1;
		for (size_t i = 0; i < fCalendar.size(); i++) {
			int64_t next;
			if (fCalendar[i].Next(fReference, next)
				&& (best < 0 || next < best))
				best = next;
		}
		fRealtimeBase = best;
		fNextRealtime = best < 0 ? -1 : best + RandomDelay();
		fCalendarDirty = false;
	}
}


bool
TimerUnit::Due(const TimerClock& now) const
{
	if (!fActive)
		return false;
	return fCatchUp
		|| (fNextMonotonic >= 0 && now.boottime >= fNextMonotonic)
		|| (fNextRealtime >= 0 && now.realtime >= fNextRealtime);
}


bool
TimerUnit::Trigger(const TimerClock& now)
{
	fTriggers.push_back(now.boottime);
	while (!fTriggers.empty() && fTriggerLimitInterval != kInfinity
		&& now.boottime - fTriggers.front() > fTriggerLimitInterval)
		fTriggers.pop_front();
	bool limited = fTriggerLimitInterval != 0 && fTriggerLimitBurst > 0
		&& (int)fTriggers.size() > fTriggerLimitBurst;

	fLastTrigger = now.realtime;
	fLastTriggerBoot = now.boottime;
	fReference = now.realtime;
	fCatchUp = false;
	fCalendarDirty = true;
	fMonotonicBase = -2;
	if (fPersistent)
		_WriteStamp(now.realtime);
	return !limited;
}


bool
TimerUnit::HasFurtherElapse() const
{
	return fCatchUp || fNextMonotonic >= 0 || fNextRealtime >= 0
		|| !fOnUnitActive.empty() || !fOnUnitInactive.empty();
}


int64_t
TimerUnit::NextElapse(const TimerClock& now) const
{
	if (!fActive)
		return -1;
	if (fCatchUp)
		return now.realtime;
	int64_t best = fNextRealtime;
	if (fNextMonotonic >= 0) {
		int64_t monotonic = now.realtime + (fNextMonotonic - now.boottime);
		if (best < 0 || monotonic < best)
			best = monotonic;
	}
	return best;
}


}	// namespace units
