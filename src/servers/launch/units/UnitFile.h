/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_UNIT_FILE_H
#define LAUNCH_UNITS_UNIT_FILE_H


//!	systemd unit file syntax (systemd.syntax(7), systemd.unit(5)).
//!	Standard C++ only: launch_unit_test runs it on the build host.


#include <map>
#include <stdint.h>
#include <string>
#include <utility>
#include <vector>


namespace units {


static const int64_t kInfinity = -1;
	// a time span of "infinity", in microseconds otherwise


/*!	One unit file plus its drop-ins. Every assignment is kept in order per
	section and key; an empty assignment drops the earlier ones, so list
	settings ("Wants=", "ExecStart=") reset the way systemd's do, and the
	last assignment of a single-value setting wins.
*/
class UnitFile {
public:
								UnitFile();

			bool				ParseFile(const std::string& path,
									std::string* error = NULL);
			void				ParseText(const std::string& text);

			bool				Has(const std::string& section,
									const std::string& key) const;
			std::vector<std::string>
								Values(const std::string& section,
									const std::string& key) const;
			std::string			Value(const std::string& section,
									const std::string& key,
									const std::string& fallback = "") const;
			bool				Bool(const std::string& section,
									const std::string& key,
									bool fallback) const;
			int64_t				TimeSpan(const std::string& section,
									const std::string& key,
									int64_t fallback) const;
				// microseconds, kInfinity for "infinity"
			std::vector<std::string>
								Words(const std::string& section,
									const std::string& key) const;
				// every value split at white space, in order

			std::vector<std::string>
								Keys(const std::string& section) const;
			std::vector<std::string>
								Sections() const;
			std::vector<std::pair<std::string, std::string> >
								Entries(const std::string& section) const;
				// every assignment of the section in order, (key, value)

			void				Assign(const std::string& section,
									const std::string& key,
									const std::string& value);

private:
	typedef std::vector<std::pair<std::string, std::string> > Assignments;

			std::vector<std::string>	fSectionOrder;
			std::map<std::string, Assignments> fSections;
};


bool parse_bool(const std::string& text, bool& value);
bool parse_time_span(const std::string& text, int64_t& microseconds);
	// "5", "5s", "1min 30s", "100ms", "2h", "infinity"
std::vector<std::string> split_words(const std::string& text);
	// white space separated, honouring "..." and '...'
std::string trim(const std::string& text);
bool glob_match(const std::string& pattern, const std::string& text);


/*!	One Exec*= line (systemd.service(5), "Command lines"). */
struct ExecCommand {
	std::vector<std::string> arguments;
		// arguments[0] is the program as written
	std::string			argv0;
		// "@": what the process sees as argv[0], else empty
	bool				ignoreFailure;	// "-"
	bool				noExpansion;	// ":"
	bool				privileged;		// "+", "!", "!!"

						ExecCommand();
};

bool parse_exec_line(const std::string& line, ExecCommand& command,
	std::string* error = NULL);

/*!	Expands $VAR and ${VAR}. "$VAR" alone in a word becomes as many words
	as its value has (split at white space); ${VAR} stays one word.
*/
std::vector<std::string> expand_variables(const std::vector<std::string>& words,
	const std::map<std::string, std::string>& environment);


/*!	What the specifiers (%n, %i, ...) of one unit stand for. */
struct Specifiers {
	std::string			unitName;		// %n "getty@tty2.service"
	std::string			prefix;			// %p "getty"
	std::string			instance;		// %i "tty2"
	std::string			fragmentPath;	// %f-ish
	std::string			userName;		// %u
	std::string			userId;			// %U
	std::string			home;			// %h
	std::string			hostName;		// %H
};

std::string expand_specifiers(const std::string& text,
	const Specifiers& specifiers);

std::string unescape_unit_name(const std::string& text);
	// %I, %P: "\x2d" back to "-", "-" to "/"


}	// namespace units


#endif	// LAUNCH_UNITS_UNIT_FILE_H
