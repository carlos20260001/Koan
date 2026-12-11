/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_CALENDAR_H
#define LAUNCH_UNITS_CALENDAR_H


//!	Calendar events of timer units (docs/koan/LAUNCH-DAEMON-TRIGGERS.md,
//!	"Calendar events") and the time zones they are written in.
//!	Standard C++ only: launch_unit_test runs it on the build host.


#include <stdint.h>
#include <string>
#include <vector>


namespace units {


/*!	A time zone read from its TZif file (tzfile(5)): the transitions
	the file lists and, after the last one, the rule of its TZ string
	(tzset(3)). Nothing here touches the process's TZ or libc's time zone
	state, so it is safe in any thread. Leap second records are skipped:
	times are POSIX times.
*/
class TimeZone {
public:
								TimeZone();
									// UTC

			/*!	"UTC", "" for the local zone (the root's /etc/localtime;
				UTC when there is none), or an IANA name looked up in the
				root's /usr/share/zoneinfo.
			*/
			bool				Load(const std::string& name,
									const std::string& root = "",
									std::string* error = NULL);
			bool				LoadData(const std::string& data,
									std::string* error = NULL);
				// the contents of a TZif file

			const std::string&	Name() const { return fName; }

			int32_t				Offset(int64_t seconds) const;
				// seconds east of UTC in effect at that POSIX time

			/*!	The POSIX time of the local time \a local (seconds since
				the epoch as if local time were UTC). A local time that
				occurs twice (a repeated hour) gives the earlier one; one
				that does not exist (a skipped hour) gives the moment the
				skip happens, the first existing time after it, and sets
				\a skipped.
			*/
			int64_t				ToUtc(int64_t local,
									bool* skipped = NULL) const;

private:
	struct RuleDate {
		char			kind;		// 'J', 'n' (zero-based day), 'M'
		int				month;
		int				week;
		int				day;
		int32_t			time;		// seconds after local midnight
	};

			bool				_ParseRule(const std::string& text);
			void				_RuleTransitions(int year,
									std::vector<std::pair<int64_t, int32_t> >&
										transitions) const;
			int32_t				_RuleOffset(int64_t seconds) const;
			void				_TransitionsBetween(int64_t from, int64_t to,
									std::vector<int64_t>& times) const;

			std::string			fName;
			std::vector<int64_t> fTimes;
			std::vector<int32_t> fOffsets;
				// fOffsets[i] is in effect from fTimes[i] on
			int32_t				fInitialOffset;
				// before the first transition

			bool				fHasRule;
			int32_t				fStandardOffset;
			int32_t				fDaylightOffset;
			bool				fHasDaylight;
			RuleDate			fStart;
			RuleDate			fEnd;
};


/*!	One OnCalendar= expression:
	"[DayOfWeek] [Year-Month-Day] [Hour:Minute[:Second]] [TimeZone]",
	or one of the shorthands.
*/
class CalendarEvent {
public:
								CalendarEvent();

			/*!	Parses \a text; time zone names are checked against the
				zoneinfo files below \a root. The error says what is wrong.
			*/
			bool				Parse(const std::string& text,
									std::string* error = NULL,
									const std::string& root = "");

			const std::string&	Text() const { return fText; }
			const std::string&	ZoneName() const { return fZone; }
				// "" for the local time zone

			/*!	The earliest time strictly after \a after that matches,
				in microseconds since the epoch (CLOCK_REALTIME). False
				when there is none. The time zone is read again on each
				call, so a changed /etc/localtime is followed.
			*/
			bool				Next(int64_t after, int64_t& next) const;
			bool				Next(int64_t after, int64_t& next,
									const TimeZone& zone) const;

private:
	struct Component {
		int64_t			start;
		int64_t			end;		// inclusive
		int64_t			step;
	};
	typedef std::vector<Component> Field;

	static	bool				_Matches(const Field& field, int64_t value);
	static	bool				_NextAtLeast(const Field& field,
									int64_t value, int64_t& found);
	static	bool				_ParseField(const std::string& text,
									int64_t minimum, int64_t maximum,
									int64_t unit, bool fraction, bool year,
									Field& field, std::string& error);
	static	bool				_ParseWeekdays(const std::string& text,
									unsigned& mask, std::string& error);
			bool				_ParseDate(const std::string& text,
									std::string& error);
			bool				_ParseTime(const std::string& text,
									std::string& error);
			bool				_DayMatches(int year, int month, int day,
									int length) const;

			std::string			fText;
			std::string			fRoot;
			std::string			fZone;
			unsigned			fWeekdays;
				// bit 0 Monday ... bit 6 Sunday
			Field				fYears;
			Field				fMonths;
			Field				fDays;
			bool				fDaysFromEnd;
				// "Month~Day": days count back from the month's last
			Field				fHours;
			Field				fMinutes;
			Field				fSeconds;
				// in microseconds
};


int64_t days_from_civil(int64_t year, int month, int day);
void civil_from_days(int64_t days, int64_t& year, int& month, int& day);
int days_in_month(int64_t year, int month);
std::string format_utc(int64_t microseconds);
	// "2026-12-09 17:00:00 UTC"


}	// namespace units


#endif	// LAUNCH_UNITS_CALENDAR_H
