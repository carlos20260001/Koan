/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Calendar.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <fstream>
#include <sstream>


namespace units {


static const int64_t kSecond = 1000000;
static const int64_t kMinimumYear = 1970;
static const int64_t kMaximumYear = 2199;
	// a field with no match up to here has no future event
static const size_t kMaximumZoneFile = 1024 * 1024;


static int64_t
floor_div(int64_t value, int64_t divisor)
{
	int64_t quotient = value / divisor;
	if ((value % divisor) != 0 && ((value < 0) != (divisor < 0)))
		quotient--;
	return quotient;
}


/*!	Days since 1970-01-01 of a date of the proleptic Gregorian calendar.
	The era arithmetic counts 400-year cycles of 146097 days from
	0000-03-01, so the leap day is the last day of its year.
*/
int64_t
days_from_civil(int64_t year, int month, int day)
{
	year -= month <= 2 ? 1 : 0;
	int64_t era = floor_div(year, 400);
	int64_t yearOfEra = year - era * 400;
	int64_t dayOfYear = (153 * (month > 2 ? month - 3 : month + 9) + 2) / 5
		+ day - 1;
	int64_t dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100
		+ dayOfYear;
	return era * 146097 + dayOfEra - 719468;
}


void
civil_from_days(int64_t days, int64_t& year, int& month, int& day)
{
	days += 719468;
	int64_t era = floor_div(days, 146097);
	int64_t dayOfEra = days - era * 146097;
	int64_t yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524
		- dayOfEra / 146096) / 365;
	int64_t dayOfYear = dayOfEra
		- (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
	int64_t shifted = (5 * dayOfYear + 2) / 153;
	day = (int)(dayOfYear - (153 * shifted + 2) / 5 + 1);
	month = (int)(shifted < 10 ? shifted + 3 : shifted - 9);
	year = yearOfEra + era * 400 + (month <= 2 ? 1 : 0);
}


static bool
is_leap_year(int64_t year)
{
	return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}


int
days_in_month(int64_t year, int month)
{
	static const int kLengths[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31,
		30, 31 };
	if (month < 1 || month > 12)
		return 0;
	if (month == 2 && is_leap_year(year))
		return 29;
	return kLengths[month - 1];
}


std::string
format_utc(int64_t microseconds)
{
	int64_t seconds = floor_div(microseconds, kSecond);
	int64_t days = floor_div(seconds, 86400);
	int64_t second = seconds - days * 86400;
	int64_t year;
	int month, day;
	civil_from_days(days, year, month, day);
	char text[64];
	snprintf(text, sizeof(text), "%04lld-%02d-%02d %02d:%02d:%02d UTC",
		(long long)year, month, day, (int)(second / 3600),
		(int)(second / 60 % 60), (int)(second % 60));
	return text;
}


static std::string
lower(const std::string& text)
{
	std::string result = text;
	for (size_t i = 0; i < result.size(); i++)
		result[i] = (char)tolower((unsigned char)result[i]);
	return result;
}


static std::vector<std::string>
split(const std::string& text, char separator)
{
	std::vector<std::string> parts;
	size_t start = 0;
	while (true) {
		size_t found = text.find(separator, start);
		if (found == std::string::npos) {
			parts.push_back(text.substr(start));
			return parts;
		}
		parts.push_back(text.substr(start, found - start));
		start = found + 1;
	}
}


// #pragma mark - TimeZone


static uint32_t
read32(const unsigned char* bytes)
{
	return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16)
		| ((uint32_t)bytes[2] << 8) | bytes[3];
}


static int64_t
read64(const unsigned char* bytes)
{
	return (int64_t)(((uint64_t)read32(bytes) << 32) | read32(bytes + 4));
}


TimeZone::TimeZone()
	:
	fName("UTC"),
	fInitialOffset(0),
	fHasRule(false),
	fStandardOffset(0),
	fDaylightOffset(0),
	fHasDaylight(false)
{
	memset(&fStart, 0, sizeof(fStart));
	memset(&fEnd, 0, sizeof(fEnd));
}


static bool
valid_zone_name(const std::string& name)
{
	if (name.empty() || name[0] == '/' || name[0] == '.')
		return false;
	if (name.find("..") != std::string::npos
		|| name.find("/.") != std::string::npos)
		return false;
	for (size_t i = 0; i < name.size(); i++) {
		char c = name[i];
		if (!isalnum((unsigned char)c) && c != '/' && c != '_' && c != '-'
			&& c != '+' && c != '.')
			return false;
	}
	return true;
}


bool
TimeZone::Load(const std::string& name, const std::string& root,
	std::string* error)
{
	*this = TimeZone();
	if (name == "UTC")
		return true;

	std::string path;
	if (name.empty())
		path = root + "/etc/localtime";
	else {
		if (!valid_zone_name(name)) {
			if (error != NULL)
				*error = "invalid time zone name '" + name + "'";
			return false;
		}
		path = root + "/usr/share/zoneinfo/" + name;
	}

	std::ifstream stream(path.c_str(), std::ios::binary);
	if (!stream) {
		if (name.empty()) {
			// no /etc/localtime: local time is UTC (tzset(3))
			fName.clear();
			return true;
		}
		if (error != NULL)
			*error = "unknown time zone '" + name + "'";
		return false;
	}
	std::string data;
	char buffer[4096];
	while (stream.read(buffer, sizeof(buffer)) || stream.gcount() > 0) {
		data.append(buffer, stream.gcount());
		if (data.size() > kMaximumZoneFile)
			break;
	}

	std::string why;
	if (!LoadData(data, &why)) {
		if (error != NULL)
			*error = "time zone '" + (name.empty() ? path : name) + "': " + why;
		return false;
	}
	fName = name;
	return true;
}


/*!	tzfile(5): a header, the version 1 data block and, for version 2 and
	later, a second header with 64-bit data and the TZ string footer.
*/
bool
TimeZone::LoadData(const std::string& data, std::string* error)
{
	std::string name = fName;
	*this = TimeZone();
	fName = name;

	const unsigned char* bytes = (const unsigned char*)data.data();
	size_t size = data.size();

	struct Header {
		uint64_t	utIndicators;
		uint64_t	standardIndicators;
		uint64_t	leapSeconds;
		uint64_t	transitions;
		uint64_t	types;
		uint64_t	characters;
	};
	struct Reader {
		static bool Read(const unsigned char* bytes, size_t size, size_t at,
			Header& header)
		{
			if (at + 44 > size || memcmp(bytes + at, "TZif", 4) != 0)
				return false;
			header.utIndicators = read32(bytes + at + 20);
			header.standardIndicators = read32(bytes + at + 24);
			header.leapSeconds = read32(bytes + at + 28);
			header.transitions = read32(bytes + at + 32);
			header.types = read32(bytes + at + 36);
			header.characters = read32(bytes + at + 40);
			return true;
		}
	};

	Header header;
	if (!Reader::Read(bytes, size, 0, header)) {
		if (error != NULL)
			*error = "not a TZif file";
		return false;
	}
	char version = (char)bytes[4];
	size_t position = 44;
	size_t timeSize = 4;
	if (version >= '2') {
		uint64_t version1 = header.transitions * 5 + header.types * 6
			+ header.characters + header.leapSeconds * 8
			+ header.standardIndicators + header.utIndicators;
		if (version1 > size || !Reader::Read(bytes, size, 44 + version1,
				header)) {
			if (error != NULL)
				*error = "truncated TZif file";
			return false;
		}
		position = 44 + version1 + 44;
		timeSize = 8;
	}

	uint64_t length = header.transitions * timeSize + header.transitions
		+ header.types * 6 + header.characters
		+ header.leapSeconds * (timeSize + 4) + header.standardIndicators
		+ header.utIndicators;
	if (header.types == 0 || position + length > size) {
		if (error != NULL)
			*error = "truncated TZif file";
		return false;
	}

	const unsigned char* times = bytes + position;
	const unsigned char* indices = times + header.transitions * timeSize;
	const unsigned char* types = indices + header.transitions;
	std::vector<int32_t> typeOffsets;
	for (uint64_t i = 0; i < header.types; i++)
		typeOffsets.push_back((int32_t)read32(types + i * 6));

	for (uint64_t i = 0; i < header.transitions; i++) {
		int64_t time = timeSize == 8 ? read64(times + i * 8)
			: (int64_t)(int32_t)read32(times + i * 4);
		unsigned index = indices[i];
		if (index >= header.types) {
			if (error != NULL)
				*error = "bad local time type in TZif file";
			return false;
		}
		if (!fTimes.empty() && time <= fTimes.back())
			continue;
		fTimes.push_back(time);
		fOffsets.push_back(typeOffsets[index]);
	}
	// "the first ttinfo structure" applies before the first transition
	fInitialOffset = typeOffsets[0];

	if (timeSize == 8) {
		size_t footer = position + length;
		if (footer < size && bytes[footer] == '\n') {
			size_t end = data.find('\n', footer + 1);
			if (end != std::string::npos && end > footer + 1)
				_ParseRule(data.substr(footer + 1, end - footer - 1));
		}
	}
	return true;
}


/*!	A TZ string, "std offset [dst [offset] [,start[/time],end[/time]]]"
	(tzset(3)), with the version 3 extensions of tzfile(5): signed hours
	up to 167 in transition times.
*/
bool
TimeZone::_ParseRule(const std::string& text)
{
	size_t position = 0;

	struct Parser {
		const std::string& text;
		size_t& position;

		bool Name()
		{
			if (position < text.size() && text[position] == '<') {
				size_t end = text.find('>', position);
				if (end == std::string::npos)
					return false;
				position = end + 1;
				return true;
			}
			size_t start = position;
			while (position < text.size()
				&& isalpha((unsigned char)text[position]))
				position++;
			return position - start >= 3;
		}

		bool Number(int& value, int maximumDigits)
		{
			size_t start = position;
			value = 0;
			while (position < text.size()
				&& isdigit((unsigned char)text[position])
				&& position - start < (size_t)maximumDigits) {
				value = value * 10 + (text[position] - '0');
				position++;
			}
			return position > start;
		}

		bool Time(int32_t& seconds, int maximumHours)
		{
			int sign = 1;
			if (position < text.size()
				&& (text[position] == '+' || text[position] == '-')) {
				if (text[position] == '-')
					sign = -1;
				position++;
			}
			int hours, minutes = 0, secs = 0;
			if (!Number(hours, 3) || hours > maximumHours)
				return false;
			if (position < text.size() && text[position] == ':') {
				position++;
				if (!Number(minutes, 2) || minutes > 59)
					return false;
				if (position < text.size() && text[position] == ':') {
					position++;
					if (!Number(secs, 2) || secs > 59)
						return false;
				}
			}
			seconds = sign * (hours * 3600 + minutes * 60 + secs);
			return true;
		}

		bool Date(RuleDate& date)
		{
			date.time = 7200;
			if (position >= text.size())
				return false;
			if (text[position] == 'J') {
				position++;
				date.kind = 'J';
				if (!Number(date.day, 3) || date.day < 1 || date.day > 365)
					return false;
			} else if (text[position] == 'M') {
				position++;
				date.kind = 'M';
				if (!Number(date.month, 2) || date.month < 1
					|| date.month > 12
					|| position >= text.size() || text[position++] != '.'
					|| !Number(date.week, 1) || date.week < 1
					|| date.week > 5
					|| position >= text.size() || text[position++] != '.'
					|| !Number(date.day, 1) || date.day > 6)
					return false;
			} else {
				date.kind = 'n';
				if (!Number(date.day, 3) || date.day > 365)
					return false;
			}
			if (position < text.size() && text[position] == '/') {
				position++;
				if (!Time(date.time, 167))
					return false;
			}
			return true;
		}
	} parser = { text, position };

	int32_t standard;
	if (!parser.Name() || !parser.Time(standard, 24))
		return false;
	fStandardOffset = -standard;
	if (position == text.size()) {
		fHasDaylight = false;
		fHasRule = true;
		return true;
	}

	if (!parser.Name())
		return false;
	fDaylightOffset = fStandardOffset + 3600;
	if (position < text.size() && text[position] != ',') {
		int32_t daylight;
		if (!parser.Time(daylight, 24))
			return false;
		fDaylightOffset = -daylight;
	}
	// Without rules the start and end would come from "posixrules";
	// then only the file's transitions are used.
	if (position >= text.size() || text[position] != ',')
		return false;
	position++;
	if (!parser.Date(fStart) || position >= text.size()
		|| text[position] != ',')
		return false;
	position++;
	if (!parser.Date(fEnd) || position != text.size())
		return false;

	fHasDaylight = true;
	fHasRule = true;
	return true;
}


/*!	The two transitions of the rule in \a year: the start of daylight
	time (given in standard time) and its end (given in daylight time),
	each with the offset that applies from then on.
*/
void
TimeZone::_RuleTransitions(int year,
	std::vector<std::pair<int64_t, int32_t> >& transitions) const
{
	struct Day {
		static int64_t Of(int64_t year, const RuleDate& date)
		{
			int64_t first = days_from_civil(year, 1, 1);
			switch (date.kind) {
				case 'J':
					return first + date.day - 1
						+ (is_leap_year(year) && date.day >= 60 ? 1 : 0);
				case 'n':
					return first + date.day;
				default:
				{
					int64_t monthStart = days_from_civil(year, date.month, 1);
					int weekday = (int)(((monthStart % 7) + 7 + 4) % 7);
						// 0 is Sunday; 1970-01-01 was a Thursday
					int day = 1 + (date.day - weekday + 7) % 7
						+ (date.week - 1) * 7;
					int length = days_in_month(year, date.month);
					while (day > length)
						day -= 7;
					return monthStart + day - 1;
				}
			}
		}
	};

	int64_t start = Day::Of(year, fStart) * 86400 + fStart.time
		- fStandardOffset;
	int64_t end = Day::Of(year, fEnd) * 86400 + fEnd.time - fDaylightOffset;
	transitions.push_back(std::make_pair(start, fDaylightOffset));
	transitions.push_back(std::make_pair(end, fStandardOffset));
}


struct TransitionOrder {
	bool operator()(const std::pair<int64_t, int32_t>& a,
		const std::pair<int64_t, int32_t>& b) const
	{
		return a.first < b.first;
	}
};


int32_t
TimeZone::_RuleOffset(int64_t seconds) const
{
	if (!fHasDaylight)
		return fStandardOffset;
	int64_t year;
	int month, day;
	civil_from_days(floor_div(seconds + fStandardOffset, 86400), year, month,
		day);
	std::vector<std::pair<int64_t, int32_t> > transitions;
	for (int64_t y = year - 1; y <= year + 1; y++)
		_RuleTransitions((int)y, transitions);
	// equal times keep their order: the later year's transition wins
	std::stable_sort(transitions.begin(), transitions.end(),
		TransitionOrder());
	int32_t offset = fStandardOffset;
	for (size_t i = 0; i < transitions.size(); i++) {
		if (transitions[i].first <= seconds)
			offset = transitions[i].second;
	}
	return offset;
}


int32_t
TimeZone::Offset(int64_t seconds) const
{
	if (!fTimes.empty() && (seconds < fTimes.back() || !fHasRule)) {
		std::vector<int64_t>::const_iterator found = std::upper_bound(
			fTimes.begin(), fTimes.end(), seconds);
		if (found == fTimes.begin())
			return fInitialOffset;
		return fOffsets[found - fTimes.begin() - 1];
	}
	if (fHasRule)
		return _RuleOffset(seconds);
	return fInitialOffset;
}


void
TimeZone::_TransitionsBetween(int64_t from, int64_t to,
	std::vector<int64_t>& times) const
{
	std::vector<int64_t>::const_iterator iterator = std::lower_bound(
		fTimes.begin(), fTimes.end(), from);
	for (; iterator != fTimes.end() && *iterator <= to; iterator++)
		times.push_back(*iterator);

	if (!fHasRule || !fHasDaylight)
		return;
	int64_t firstYear, lastYear;
	int month, day;
	civil_from_days(floor_div(from, 86400), firstYear, month, day);
	civil_from_days(floor_div(to, 86400), lastYear, month, day);
	std::vector<std::pair<int64_t, int32_t> > transitions;
	for (int64_t year = firstYear - 1; year <= lastYear + 1; year++)
		_RuleTransitions((int)year, transitions);
	for (size_t i = 0; i < transitions.size(); i++) {
		int64_t time = transitions[i].first;
		if (time >= from && time <= to
			&& (fTimes.empty() || time > fTimes.back()))
			times.push_back(time);
	}
	std::sort(times.begin(), times.end());
}


int64_t
TimeZone::ToUtc(int64_t local, bool* skipped) const
{
	if (skipped != NULL)
		*skipped = false;

	// UTC offsets stay within (-25 h, 26 h) (tzfile(5)), so every
	// offset that can apply is in effect somewhere in this window.
	const int64_t window = 2 * 27 * 3600;
	std::vector<int64_t> times;
	_TransitionsBetween(local - window, local + window, times);

	std::vector<int32_t> offsets;
	offsets.push_back(Offset(local - window));
	for (size_t i = 0; i < times.size(); i++)
		offsets.push_back(Offset(times[i]));

	bool found = false;
	int64_t best = 0;
	for (size_t i = 0; i < offsets.size(); i++) {
		int64_t candidate = local - offsets[i];
		if (Offset(candidate) == offsets[i] && (!found || candidate < best)) {
			best = candidate;
			found = true;
		}
	}
	if (found)
		return best;

	// A skipped local time: the clocks jumped over it at a transition.
	for (size_t i = 0; i < times.size(); i++) {
		int32_t before = Offset(times[i] - 1);
		int32_t after = Offset(times[i]);
		if (after > before && times[i] + before <= local
			&& local < times[i] + after) {
			if (skipped != NULL)
				*skipped = true;
			return times[i];
		}
	}
	return local - Offset(local);
}


// #pragma mark - CalendarEvent


static const char* const kWeekdayNames[] = { "monday", "tuesday",
	"wednesday", "thursday", "friday", "saturday", "sunday" };


static const struct {
	const char*	name;
	const char*	expression;
} kShorthands[] = {
	{ "minutely", "*-*-* *:*:00" },
	{ "hourly", "*-*-* *:00:00" },
	{ "daily", "*-*-* 00:00:00" },
	{ "weekly", "Mon *-*-* 00:00:00" },
	{ "monthly", "*-*-01 00:00:00" },
	{ "quarterly", "*-01,04,07,10-01 00:00:00" },
	{ "semiannually", "*-01,07-01 00:00:00" },
	{ "yearly", "*-01-01 00:00:00" },
	{ "annually", "*-01-01 00:00:00" },
	{ NULL, NULL }
};


CalendarEvent::CalendarEvent()
	:
	fWeekdays(0x7f),
	fDaysFromEnd(false)
{
}


bool
CalendarEvent::_Matches(const Field& field, int64_t value)
{
	for (size_t i = 0; i < field.size(); i++) {
		const Component& component = field[i];
		if (value >= component.start && value <= component.end
			&& (value - component.start) % component.step == 0)
			return true;
	}
	return false;
}


bool
CalendarEvent::_NextAtLeast(const Field& field, int64_t value,
	int64_t& found)
{
	bool any = false;
	for (size_t i = 0; i < field.size(); i++) {
		const Component& component = field[i];
		int64_t candidate;
		if (value <= component.start)
			candidate = component.start;
		else {
			int64_t steps = (value - component.start + component.step - 1)
				/ component.step;
			candidate = component.start + steps * component.step;
		}
		if (candidate > component.end)
			continue;
		if (!any || candidate < found) {
			found = candidate;
			any = true;
		}
	}
	return any;
}


/*!	A number of a field: digits, for seconds with a fraction of up to six
	digits; \a unit scales it (microseconds per second for seconds).
	With \a year, one or two digits mean 20YY.
*/
static bool
parse_number(const std::string& text, int64_t unit, bool fraction,
	bool year, int64_t& value)
{
	size_t position = 0;
	int64_t whole = 0;
	while (position < text.size() && isdigit((unsigned char)text[position])) {
		whole = whole * 10 + (text[position] - '0');
		if (whole > 100000)
			return false;
		position++;
	}
	if (position == 0)
		return false;
	if (year && position <= 2)
		whole += 2000;
	value = whole * unit;
	if (position == text.size())
		return true;
	if (!fraction || text[position] != '.' || position + 1 == text.size())
		return false;
	position++;
	int64_t scale = unit;
	int64_t part = 0;
	size_t digits = 0;
	while (position < text.size() && isdigit((unsigned char)text[position])) {
		if (++digits > 6)
			return false;
		scale /= 10;
		part += (text[position] - '0') * scale;
		position++;
	}
	value += part;
	return position == text.size();
}


/*!	A comma separated list of "*", "a", "a..b", "a/n", "*\/n" and
	"a..b/n" (every n from a up to b). \a minimum and \a maximum are the
	field's range, \a unit the step of "*" and of ranges.
*/
bool
CalendarEvent::_ParseField(const std::string& text, int64_t minimum,
	int64_t maximum, int64_t unit, bool fraction, bool year, Field& field,
	std::string& error)
{
	field.clear();
	std::vector<std::string> parts = split(text, ',');
	for (size_t i = 0; i < parts.size(); i++) {
		const std::string& part = parts[i];
		std::string base = part;
		std::string repeat;
		size_t slash = part.find('/');
		if (slash != std::string::npos) {
			base = part.substr(0, slash);
			repeat = part.substr(slash + 1);
		}

		Component component;
		component.step = unit;
		size_t dots = base.find("..");
		if (base == "*") {
			component.start = minimum;
			component.end = maximum;
		} else if (dots != std::string::npos) {
			if (!parse_number(base.substr(0, dots), unit, fraction, year,
					component.start)
				|| !parse_number(base.substr(dots + 2), unit, fraction, year,
					component.end)) {
				error = "invalid range '" + base + "'";
				return false;
			}
			if (component.start > component.end) {
				error = "range '" + base + "' ends before it starts";
				return false;
			}
		} else {
			if (!parse_number(base, unit, fraction, year, component.start)) {
				error = "invalid value '" + part + "'";
				return false;
			}
			component.end = slash == std::string::npos ? component.start
				: maximum;
		}

		if (slash != std::string::npos) {
			if (!parse_number(repeat, unit, fraction, false, component.step)
				|| component.step <= 0) {
				error = "invalid repetition '" + part + "'";
				return false;
			}
		}
		if (component.start < minimum || component.end > maximum) {
			error = "'" + part + "' is out of range";
			return false;
		}
		field.push_back(component);
	}
	return true;
}


bool
CalendarEvent::_ParseWeekdays(const std::string& text, unsigned& mask,
	std::string& error)
{
	struct Name {
		static int Index(const std::string& text)
		{
			std::string name = lower(text);
			for (int i = 0; i < 7; i++) {
				if (name == kWeekdayNames[i]
					|| name == std::string(kWeekdayNames[i], 3))
					return i;
			}
			return -1;
		}
	};

	mask = 0;
	std::vector<std::string> parts = split(text, ',');
	for (size_t i = 0; i < parts.size(); i++) {
		size_t dots = parts[i].find("..");
		int first, last;
		if (dots != std::string::npos) {
			first = Name::Index(parts[i].substr(0, dots));
			last = Name::Index(parts[i].substr(dots + 2));
		} else
			first = last = Name::Index(parts[i]);
		if (first < 0 || last < 0) {
			error = "invalid day of week '" + parts[i] + "'";
			return false;
		}
		// "Sat..Mon" wraps over the end of the week
		for (int day = first; ; day = (day + 1) % 7) {
			mask |= 1u << day;
			if (day == last)
				break;
		}
	}
	return true;
}


bool
CalendarEvent::_ParseDate(const std::string& text, std::string& error)
{
	std::vector<std::string> parts;
	size_t tilde = text.find('~');
	if (tilde != std::string::npos) {
		parts = split(text.substr(0, tilde), '-');
		parts.push_back(text.substr(tilde + 1));
		fDaysFromEnd = true;
	} else
		parts = split(text, '-');

	if (parts.size() == 2)
		parts.insert(parts.begin(), "*");
	if (parts.size() != 3) {
		error = "invalid date '" + text + "'";
		return false;
	}
	return _ParseField(parts[0], kMinimumYear, kMaximumYear, 1, false, true,
			fYears, error)
		&& _ParseField(parts[1], 1, 12, 1, false, false, fMonths, error)
		&& _ParseField(parts[2], 1, 31, 1, false, false, fDays, error);
}


bool
CalendarEvent::_ParseTime(const std::string& text, std::string& error)
{
	std::vector<std::string> parts = split(text, ':');
	if (parts.size() == 2)
		parts.push_back("00");
	if (parts.size() != 3) {
		error = "invalid time '" + text + "'";
		return false;
	}
	return _ParseField(parts[0], 0, 23, 1, false, false, fHours, error)
		&& _ParseField(parts[1], 0, 59, 1, false, false, fMinutes, error)
		&& _ParseField(parts[2], 0, 60 * kSecond - 1, kSecond, true, false,
			fSeconds, error);
}


bool
CalendarEvent::Parse(const std::string& text, std::string* _error,
	const std::string& root)
{
	*this = CalendarEvent();
	fText = text;
	fRoot = root;

	std::string error;
	std::string value;
	{
		std::istringstream stream(text);
		std::string word;
		while (stream >> word)
			value += (value.empty() ? "" : " ") + word;
	}
	for (int i = 0; kShorthands[i].name != NULL; i++) {
		if (lower(value) == kShorthands[i].name) {
			value = kShorthands[i].expression;
			break;
		}
	}

	Component any = { 0, 0, 1 };
	any.start = kMinimumYear;
	any.end = kMaximumYear;
	fYears.push_back(any);
	any.start = 1;
	any.end = 12;
	fMonths.push_back(any);
	any.end = 31;
	fDays.push_back(any);
	Component zero = { 0, 0, 1 };
	fHours.push_back(zero);
	fMinutes.push_back(zero);
	zero.step = kSecond;
	fSeconds.push_back(zero);

	std::vector<std::string> words;
	{
		std::istringstream stream(value);
		std::string word;
		while (stream >> word)
			words.push_back(word);
	}

	bool ok = true;
	size_t index = 0;
	bool something = false;
	if (words.empty()) {
		error = "empty expression";
		ok = false;
	}

	if (ok && index < words.size()
		&& isalpha((unsigned char)words[index][0])) {
		std::string weekdayError;
		if (_ParseWeekdays(words[index], fWeekdays, weekdayError)) {
			index++;
			something = true;
		} else if (index + 1 < words.size()) {
			error = weekdayError;
			ok = false;
		}
	}
	if (ok && index < words.size()) {
		const std::string& word = words[index];
		if ((isdigit((unsigned char)word[0]) || word[0] == '*')
			&& word.find(':') == std::string::npos
			&& (word.find('-') != std::string::npos
				|| word.find('~') != std::string::npos)) {
			ok = _ParseDate(word, error);
			index++;
			something = true;
		}
	}
	if (ok && index < words.size()) {
		const std::string& word = words[index];
		if ((isdigit((unsigned char)word[0]) || word[0] == '*')
			&& word.find(':') != std::string::npos) {
			ok = _ParseTime(word, error);
			index++;
			something = true;
		}
	}
	if (ok && index < words.size() && something) {
		TimeZone zone;
		ok = zone.Load(words[index], root, &error);
		if (ok)
			fZone = words[index];
		index++;
	}
	if (ok && index < words.size()) {
		error = "unexpected '" + words[index] + "'";
		ok = false;
	}
	if (ok && !something) {
		error = "no day, date or time";
		ok = false;
	}

	if (!ok) {
		if (_error != NULL)
			*_error = error;
		return false;
	}
	return true;
}


bool
CalendarEvent::_DayMatches(int year, int month, int day, int length) const
{
	if (day < 1 || day > length)
		return false;
	if (!_Matches(fDays, fDaysFromEnd ? length - day + 1 : day))
		return false;
	int64_t days = days_from_civil(year, month, day);
	int weekday = (int)(((days % 7) + 7 + 3) % 7);
		// 0 is Monday; 1970-01-01 was a Thursday
	return (fWeekdays & (1u << weekday)) != 0;
}


bool
CalendarEvent::Next(int64_t after, int64_t& next) const
{
	TimeZone zone;
	if (!zone.Load(fZone, fRoot))
		return false;
	return Next(after, next, zone);
}


/*!	Walks the local calendar from the local time of \a after: the first
	field (from the year down) that does not match moves to its next
	matching value and resets the fields below it; an overflow carries
	into the field above. Each local time found is mapped to UTC (the
	earlier of a repeated time, the end of a skip for a skipped one) and
	taken when it is after \a after. That mapping never goes backwards as
	local time goes forwards, so the first one taken is the earliest.
*/
bool
CalendarEvent::Next(int64_t after, int64_t& next, const TimeZone& zone) const
{
	int64_t afterSeconds = floor_div(after, kSecond);
	int64_t fraction = after - afterSeconds * kSecond;
	int64_t local = afterSeconds + zone.Offset(afterSeconds);
	int64_t days = floor_div(local, 86400);
	int64_t secondOfDay = local - days * 86400;

	int64_t year;
	int month, day;
	civil_from_days(days, year, month, day);
	int64_t hour = secondOfDay / 3600;
	int64_t minute = secondOfDay / 60 % 60;
	int64_t second = secondOfDay % 60 * kSecond + fraction;
	if (year < kMinimumYear) {
		year = kMinimumYear;
		month = day = 1;
		hour = minute = second = 0;
	}

	for (int guard = 0; guard < 4000000; guard++) {
		int64_t value;
		if (year > kMaximumYear)
			return false;
		if (!_Matches(fYears, year)) {
			if (!_NextAtLeast(fYears, year, value) || value > kMaximumYear)
				return false;
			year = value;
			month = day = 1;
			hour = minute = second = 0;
		}

		if (month > 12 || !_Matches(fMonths, month)) {
			if (month > 12 || !_NextAtLeast(fMonths, month, value)) {
				year++;
				month = day = 1;
				hour = minute = second = 0;
				continue;
			}
			month = (int)value;
			day = 1;
			hour = minute = second = 0;
		}

		int length = days_in_month(year, month);
		if (!_DayMatches((int)year, month, day, length)) {
			int found = day + 1;
			while (found <= length
				&& !_DayMatches((int)year, month, found, length))
				found++;
			if (day > length || found > length) {
				month++;
				day = 1;
				hour = minute = second = 0;
				continue;
			}
			day = found;
			hour = minute = second = 0;
		}

		if (!_Matches(fHours, hour)) {
			if (!_NextAtLeast(fHours, hour, value)) {
				day++;
				hour = minute = second = 0;
				continue;
			}
			hour = value;
			minute = second = 0;
		}

		if (!_Matches(fMinutes, minute)) {
			if (!_NextAtLeast(fMinutes, minute, value)) {
				hour++;
				minute = second = 0;
				continue;
			}
			minute = value;
			second = 0;
		}

		if (!_Matches(fSeconds, second)) {
			if (!_NextAtLeast(fSeconds, second, value)) {
				minute++;
				second = 0;
				continue;
			}
			second = value;
		}

		int64_t civil = days_from_civil(year, month, day) * 86400
			+ hour * 3600 + minute * 60 + second / kSecond;
		bool skipped;
		int64_t utc = zone.ToUtc(civil, &skipped);
		int64_t candidate = utc * kSecond + (skipped ? 0 : second % kSecond);
		if (candidate > after) {
			next = candidate;
			return true;
		}
		second++;
	}
	return false;
}


}	// namespace units
