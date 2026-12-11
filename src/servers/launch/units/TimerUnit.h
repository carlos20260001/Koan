/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_TIMER_UNIT_H
#define LAUNCH_UNITS_TIMER_UNIT_H


//!	The [Timer] section of a .timer unit and when it elapses
//!	(docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "Timers").
//!	Standard C++ and POSIX only: launch_unit_test runs it on the build
//!	host. Not locked: the UnitManager calls it under its lock.


#include <deque>
#include <random>
#include <stdint.h>
#include <string>
#include <vector>

#include "Calendar.h"
#include "UnitLoader.h"


namespace units {


/*!	The two clocks a timer uses, in microseconds. */
struct TimerClock {
	int64_t				realtime;	// CLOCK_REALTIME
	int64_t				boottime;	// CLOCK_BOOTTIME

	static	TimerClock	Now();
};


class TimerUnit {
public:
								TimerUnit();

			/*!	Reads the unit's [Timer] section. \a root is prepended to
				the paths of the persistent stamps, /etc/machine-id and
				the time zone files. An invalid value fails with \a error;
				\a notes gets what is accepted and not applied.
			*/
			bool				Configure(const Unit& unit,
									const std::string& root,
									std::string* error,
									std::vector<std::string>* notes = NULL);

			const std::string&	Name() const { return fName; }
			const std::string&	Service() const { return fService; }
				// the unit it starts
			bool				RemainAfterElapse() const
									{ return fRemainAfterElapse; }
			bool				Active() const { return fActive; }

			void				SetStartup(int64_t boottime)
									{ fStartup = boottime; }
				// when the launch_daemon started, for OnStartupSec=

			/*!	The timer unit started: it is armed from now on. With
				Persistent= a calendar event missed since the stored last
				trigger makes it due at once.
			*/
			void				Activate(const TimerClock& now);
			void				Deactivate();

			void				ServiceStarted(int64_t boottime);
			void				ServiceStopped(int64_t boottime);
				// for OnUnitActiveSec= and OnUnitInactiveSec=
			void				ClockChanged(const TimerClock& now);
				// the wall clock or the time zone changed

			/*!	Computes the next elapse; the calendar is only computed
				again after a trigger or a clock change.
			*/
			void				Update(const TimerClock& now);
			bool				Due(const TimerClock& now) const;

			/*!	Records an elapse at \a now (and the stamp, with
				Persistent=). False when it exceeds the trigger limit; the
				service is not to be started then.
			*/
			bool				Trigger(const TimerClock& now);

			bool				HasFurtherElapse() const;
				// after Update(): whether it can elapse again
			int64_t				NextMonotonic() const { return fNextMonotonic; }
				// CLOCK_BOOTTIME, -1 for none
			int64_t				NextRealtime() const { return fNextRealtime; }
				// CLOCK_REALTIME, -1 for none
			int64_t				NextElapse(const TimerClock& now) const;
				// the earlier of both on the wall clock, -1 for none
			int64_t				LastTrigger() const { return fLastTrigger; }
				// CLOCK_REALTIME, -1 for none

			int64_t				RandomDelay();
				// a delay in [0, RandomizedDelaySec=)
			std::string			StampPath() const;

private:
			void				_WriteStamp(int64_t realtime) const;
			bool				_ReadStamp(int64_t& realtime) const;
			int64_t				_MonotonicBase() const;

			std::string			fName;
			std::string			fRoot;
			std::string			fService;
			std::string			fMachineId;

			std::vector<int64_t> fOnActive;
			std::vector<int64_t> fOnBoot;
			std::vector<int64_t> fOnStartup;
			std::vector<int64_t> fOnUnitActive;
			std::vector<int64_t> fOnUnitInactive;
			std::vector<CalendarEvent> fCalendar;
			bool				fPersistent;
			int64_t				fRandomizedDelay;
			bool				fFixedRandomDelay;
			int64_t				fAccuracy;
			bool				fRemainAfterElapse;
			int64_t				fTriggerLimitInterval;
			int					fTriggerLimitBurst;

			bool				fActive;
			int64_t				fStartup;
			int64_t				fActivated;			// boottime
			int64_t				fServiceStartedAt;	// boottime, -1
			int64_t				fServiceStoppedAt;	// boottime, -1
			int64_t				fLastTrigger;		// realtime, -1
			int64_t				fLastTriggerBoot;	// boottime, -1
			int64_t				fReference;
				// realtime the next calendar event comes after
			bool				fCatchUp;
			bool				fCalendarDirty;
			int64_t				fMonotonicBase;
			int64_t				fNextMonotonic;
			int64_t				fRealtimeBase;
			int64_t				fNextRealtime;
			std::deque<int64_t>	fTriggers;
				// boottimes of recent triggers, for the trigger limit
			std::mt19937_64		fRandom;
};


uint64_t stable_hash(const std::string& text);
	// FNV-1a (64 bit) followed by the splitmix64 finalizer


}	// namespace units


#endif	// LAUNCH_UNITS_TIMER_UNIT_H
