/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "UnitFile.h"

#include <ctype.h>
#include <errno.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>

#include <fstream>
#include <sstream>


namespace units {


std::string
trim(const std::string& text)
{
	size_t start = 0;
	while (start < text.size() && isspace((unsigned char)text[start]))
		start++;
	size_t end = text.size();
	while (end > start && isspace((unsigned char)text[end - 1]))
		end--;
	return text.substr(start, end - start);
}


bool
glob_match(const std::string& pattern, const std::string& text)
{
	return fnmatch(pattern.c_str(), text.c_str(), 0) == 0;
}


// #pragma mark - UnitFile


UnitFile::UnitFile()
{
}


bool
UnitFile::ParseFile(const std::string& path, std::string* error)
{
	std::ifstream stream(path.c_str());
	if (!stream) {
		if (error != NULL)
			*error = path + ": " + strerror(errno);
		return false;
	}
	std::stringstream buffer;
	buffer << stream.rdbuf();
	ParseText(buffer.str());
	return true;
}


void
UnitFile::ParseText(const std::string& text)
{
	std::string section;
	std::string pending;
		// a line continued with "\"
	bool continued = false;

	std::istringstream stream(text);
	std::string rawLine;
	while (std::getline(stream, rawLine)) {
		if (!rawLine.empty() && rawLine[rawLine.size() - 1] == '\r')
			rawLine.erase(rawLine.size() - 1);
		std::string line = trim(rawLine);

		// Comment lines are skipped, also in the middle of a continuation.
		if (!line.empty() && (line[0] == '#' || line[0] == ';'))
			continue;

		if (!continued && line.empty())
			continue;

		if (!line.empty() && line[line.size() - 1] == '\\') {
			pending += line.substr(0, line.size() - 1) + " ";
			continued = true;
			continue;
		}
		line = pending + line;
		pending.clear();
		continued = false;

		if (line.empty())
			continue;
		if (line[0] == '[') {
			size_t end = line.find(']');
			if (end != std::string::npos) {
				section = line.substr(1, end - 1);
				if (fSections.find(section) == fSections.end()) {
					fSectionOrder.push_back(section);
					fSections[section];
				}
			}
			continue;
		}

		size_t equals = line.find('=');
		if (equals == std::string::npos || section.empty())
			continue;
		Assign(section, trim(line.substr(0, equals)),
			trim(line.substr(equals + 1)));
	}
	if (!pending.empty() && !section.empty()) {
		std::string line = trim(pending);
		size_t equals = line.find('=');
		if (equals != std::string::npos) {
			Assign(section, trim(line.substr(0, equals)),
				trim(line.substr(equals + 1)));
		}
	}
}


void
UnitFile::Assign(const std::string& section, const std::string& key,
	const std::string& value)
{
	if (fSections.find(section) == fSections.end())
		fSectionOrder.push_back(section);
	Assignments& assignments = fSections[section];

	if (value.empty()) {
		// "Key=" drops what came before (lists reset, single values unset).
		for (size_t i = 0; i < assignments.size();) {
			if (assignments[i].first == key)
				assignments.erase(assignments.begin() + i);
			else
				i++;
		}
		return;
	}
	assignments.push_back(std::make_pair(key, value));
}


bool
UnitFile::Has(const std::string& section, const std::string& key) const
{
	return !Values(section, key).empty();
}


std::vector<std::string>
UnitFile::Values(const std::string& section, const std::string& key) const
{
	std::vector<std::string> values;
	std::map<std::string, Assignments>::const_iterator found
		= fSections.find(section);
	if (found == fSections.end())
		return values;
	for (size_t i = 0; i < found->second.size(); i++) {
		if (found->second[i].first == key)
			values.push_back(found->second[i].second);
	}
	return values;
}


std::string
UnitFile::Value(const std::string& section, const std::string& key,
	const std::string& fallback) const
{
	std::vector<std::string> values = Values(section, key);
	return values.empty() ? fallback : values.back();
}


bool
UnitFile::Bool(const std::string& section, const std::string& key,
	bool fallback) const
{
	bool value;
	if (!parse_bool(Value(section, key), value))
		return fallback;
	return value;
}


int64_t
UnitFile::TimeSpan(const std::string& section, const std::string& key,
	int64_t fallback) const
{
	int64_t value;
	if (!parse_time_span(Value(section, key), value))
		return fallback;
	return value;
}


std::vector<std::string>
UnitFile::Words(const std::string& section, const std::string& key) const
{
	std::vector<std::string> words;
	std::vector<std::string> values = Values(section, key);
	for (size_t i = 0; i < values.size(); i++) {
		std::vector<std::string> split = split_words(values[i]);
		words.insert(words.end(), split.begin(), split.end());
	}
	return words;
}


std::vector<std::pair<std::string, std::string> >
UnitFile::Entries(const std::string& section) const
{
	std::map<std::string, Assignments>::const_iterator found
		= fSections.find(section);
	if (found == fSections.end())
		return Assignments();
	return found->second;
}


std::vector<std::string>
UnitFile::Keys(const std::string& section) const
{
	std::vector<std::string> keys;
	std::map<std::string, Assignments>::const_iterator found
		= fSections.find(section);
	if (found == fSections.end())
		return keys;
	for (size_t i = 0; i < found->second.size(); i++) {
		bool known = false;
		for (size_t j = 0; j < keys.size(); j++) {
			if (keys[j] == found->second[i].first) {
				known = true;
				break;
			}
		}
		if (!known)
			keys.push_back(found->second[i].first);
	}
	return keys;
}


std::vector<std::string>
UnitFile::Sections() const
{
	return fSectionOrder;
}


// #pragma mark - values


bool
parse_bool(const std::string& text, bool& value)
{
	std::string lower;
	for (size_t i = 0; i < text.size(); i++)
		lower += (char)tolower((unsigned char)text[i]);
	if (lower == "1" || lower == "yes" || lower == "true" || lower == "on"
		|| lower == "y" || lower == "t") {
		value = true;
		return true;
	}
	if (lower == "0" || lower == "no" || lower == "false" || lower == "off"
		|| lower == "n" || lower == "f") {
		value = false;
		return true;
	}
	return false;
}


bool
parse_time_span(const std::string& text, int64_t& microseconds)
{
	std::string value = trim(text);
	if (value.empty())
		return false;
	if (value == "infinity") {
		microseconds = kInfinity;
		return true;
	}

	static const struct {
		const char*	name;
		int64_t		factor;
	} kUnits[] = {
		{ "usec", 1 }, { "us", 1 }, { "\xc2\xb5s", 1 },
		{ "msec", 1000 }, { "ms", 1000 },
		{ "seconds", 1000000 }, { "second", 1000000 }, { "sec", 1000000 },
		{ "s", 1000000 },
		{ "minutes", 60000000LL }, { "minute", 60000000LL },
		{ "min", 60000000LL }, { "m", 60000000LL },
		{ "hours", 3600000000LL }, { "hour", 3600000000LL },
		{ "hr", 3600000000LL }, { "h", 3600000000LL },
		{ "days", 86400000000LL }, { "day", 86400000000LL },
		{ "d", 86400000000LL },
		{ "weeks", 604800000000LL }, { "week", 604800000000LL },
		{ "w", 604800000000LL },
		{ NULL, 0 }
	};

	int64_t total = 0;
	size_t position = 0;
	bool any = false;
	while (position < value.size()) {
		while (position < value.size() && isspace((unsigned char)value[position]))
			position++;
		if (position == value.size())
			break;

		char* end;
		const char* start = value.c_str() + position;
		double number = strtod(start, &end);
		if (end == start || number < 0)
			return false;
		position += end - start;
		while (position < value.size() && isspace((unsigned char)value[position]))
			position++;

		size_t unitEnd = position;
		while (unitEnd < value.size() && !isspace((unsigned char)value[unitEnd])
			&& !isdigit((unsigned char)value[unitEnd]) && value[unitEnd] != '.')
			unitEnd++;
		std::string unit = value.substr(position, unitEnd - position);
		position = unitEnd;

		int64_t factor = 0;
		if (unit.empty())
			factor = 1000000;
		else {
			for (int i = 0; kUnits[i].name != NULL; i++) {
				if (unit == kUnits[i].name) {
					factor = kUnits[i].factor;
					break;
				}
			}
		}
		if (factor == 0)
			return false;
		total += (int64_t)(number * factor);
		any = true;
	}
	if (!any)
		return false;
	microseconds = total;
	return true;
}


static bool
append_escape(const std::string& text, size_t& i, std::string& word)
{
	// text[i] is the character after the backslash
	char c = text[i];
	switch (c) {
		case 'n': word += '\n'; return true;
		case 't': word += '\t'; return true;
		case 'r': word += '\r'; return true;
		case 'a': word += '\a'; return true;
		case 'b': word += '\b'; return true;
		case 'f': word += '\f'; return true;
		case 'v': word += '\v'; return true;
		case 's': word += ' '; return true;
		case 'x':
			if (i + 2 < text.size() && isxdigit((unsigned char)text[i + 1])
				&& isxdigit((unsigned char)text[i + 2])) {
				word += (char)strtol(text.substr(i + 1, 2).c_str(), NULL, 16);
				i += 2;
				return true;
			}
			break;
		default:
			break;
	}
	word += c;
	return true;
}


std::vector<std::string>
split_words(const std::string& text)
{
	std::vector<std::string> words;
	std::string word;
	bool inWord = false;
	char quote = 0;

	for (size_t i = 0; i < text.size(); i++) {
		char c = text[i];
		if (quote != 0) {
			if (c == quote)
				quote = 0;
			else if (c == '\\' && i + 1 < text.size()) {
				i++;
				append_escape(text, i, word);
			} else
				word += c;
			continue;
		}
		if (isspace((unsigned char)c)) {
			if (inWord) {
				words.push_back(word);
				word.clear();
				inWord = false;
			}
			continue;
		}
		inWord = true;
		if (c == '"' || c == '\'')
			quote = c;
		else if (c == '\\' && i + 1 < text.size()) {
			i++;
			append_escape(text, i, word);
		} else
			word += c;
	}
	if (inWord)
		words.push_back(word);
	return words;
}


// #pragma mark - Exec lines


ExecCommand::ExecCommand()
	:
	ignoreFailure(false),
	noExpansion(false),
	privileged(false)
{
}


bool
parse_exec_line(const std::string& line, ExecCommand& command,
	std::string* error)
{
	command = ExecCommand();
	std::string text = trim(line);

	bool argv0Given = false;
	size_t position = 0;
	while (position < text.size()) {
		char c = text[position];
		if (c == '-')
			command.ignoreFailure = true;
		else if (c == '@')
			argv0Given = true;
		else if (c == ':')
			command.noExpansion = true;
		else if (c == '+' || c == '!')
			command.privileged = true;
		else if (c == '|') {
			// "|": run through the user's shell (systemd 256); rare
		} else
			break;
		position++;
	}

	std::vector<std::string> words = split_words(text.substr(position));
	// "a ; b": only oneshot services may chain commands like this; the
	// first is run, the others are dropped (systemd.service(5) discourages
	// it and the image has none).
	for (size_t i = 0; i < words.size(); i++) {
		if (words[i] == ";") {
			words.resize(i);
			break;
		}
	}
	if (words.empty()) {
		if (error != NULL)
			*error = "empty command line";
		return false;
	}

	if (argv0Given) {
		if (words.size() < 2) {
			if (error != NULL)
				*error = "\"@\" without argv[0]";
			return false;
		}
		command.argv0 = words[1];
		words.erase(words.begin() + 1);
	}
	command.arguments = words;
	return true;
}


static bool
is_variable_character(char c)
{
	return isalnum((unsigned char)c) || c == '_';
}


std::vector<std::string>
expand_variables(const std::vector<std::string>& words,
	const std::map<std::string, std::string>& environment)
{
	std::vector<std::string> result;
	for (size_t w = 0; w < words.size(); w++) {
		const std::string& word = words[w];

		// "$VAR" alone: one word per white-space separated part of it
		if (word.size() > 1 && word[0] == '$' && word[1] != '{') {
			bool whole = true;
			for (size_t i = 1; i < word.size(); i++) {
				if (!is_variable_character(word[i])) {
					whole = false;
					break;
				}
			}
			if (whole) {
				std::map<std::string, std::string>::const_iterator found
					= environment.find(word.substr(1));
				if (found != environment.end()) {
					std::istringstream stream(found->second);
					std::string part;
					while (stream >> part)
						result.push_back(part);
				}
				continue;
			}
		}

		std::string expanded;
		for (size_t i = 0; i < word.size(); i++) {
			if (word[i] != '$' || i + 1 >= word.size()) {
				expanded += word[i];
				continue;
			}
			if (word[i + 1] == '$') {
				expanded += '$';
				i++;
				continue;
			}
			std::string name;
			size_t end = i + 1;
			if (word[i + 1] == '{') {
				size_t close = word.find('}', i + 2);
				if (close == std::string::npos) {
					expanded += word[i];
					continue;
				}
				name = word.substr(i + 2, close - i - 2);
				end = close + 1;
			} else {
				while (end < word.size() && is_variable_character(word[end]))
					end++;
				name = word.substr(i + 1, end - i - 1);
				if (name.empty()) {
					expanded += word[i];
					continue;
				}
			}
			std::map<std::string, std::string>::const_iterator found
				= environment.find(name);
			if (found != environment.end())
				expanded += found->second;
			i = end - 1;
		}
		result.push_back(expanded);
	}
	return result;
}


// #pragma mark - specifiers


static std::string
first_line_of(const char* path)
{
	std::ifstream stream(path);
	std::string line;
	if (stream)
		std::getline(stream, line);
	return trim(line);
}


static std::string
os_release(const char* key)
{
	std::ifstream stream("/etc/os-release");
	std::string line;
	std::string prefix = std::string(key) + "=";
	while (std::getline(stream, line)) {
		if (line.compare(0, prefix.size(), prefix) != 0)
			continue;
		std::string value = line.substr(prefix.size());
		std::vector<std::string> words = split_words(value);
		return words.empty() ? "" : words[0];
	}
	return "";
}


std::string
unescape_unit_name(const std::string& text)
{
	std::string result;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] == '-')
			result += '/';
		else if (text[i] == '\\' && i + 3 < text.size() && text[i + 1] == 'x'
			&& isxdigit((unsigned char)text[i + 2])
			&& isxdigit((unsigned char)text[i + 3])) {
			result += (char)strtol(text.substr(i + 2, 2).c_str(), NULL, 16);
			i += 3;
		} else
			result += text[i];
	}
	return result;
}


std::string
expand_specifiers(const std::string& text, const Specifiers& specifiers)
{
	std::string result;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] != '%' || i + 1 >= text.size()) {
			result += text[i];
			continue;
		}
		char c = text[++i];
		std::string name = specifiers.unitName;
		size_t dot = name.rfind('.');
		switch (c) {
			case 'n': result += name; break;
			case 'N': result += name.substr(0, dot); break;
			case 'p': result += specifiers.prefix; break;
			case 'P': result += unescape_unit_name(specifiers.prefix); break;
			case 'i': result += specifiers.instance; break;
			case 'I': result += unescape_unit_name(specifiers.instance); break;
			case 'f':
				result += "/" + unescape_unit_name(specifiers.instance.empty()
					? specifiers.prefix : specifiers.instance);
				break;
			case 'j':
			{
				size_t dash = specifiers.prefix.rfind('-');
				result += dash == std::string::npos ? specifiers.prefix
					: specifiers.prefix.substr(dash + 1);
				break;
			}
			case 'v':
			{
				struct utsname name;
				if (uname(&name) == 0)
					result += name.release;
				break;
			}
			case 'a':
			{
				struct utsname name;
				if (uname(&name) == 0) {
					std::string machine = name.machine;
					result += machine == "x86_64" ? "x86-64"
						: machine == "aarch64" ? "arm64" : machine;
				}
				break;
			}
			case 'm': result += first_line_of("/etc/machine-id"); break;
			case 'b':
			{
				std::string id = first_line_of(
					"/proc/sys/kernel/random/boot_id");
				for (size_t c = 0; c < id.size(); c++) {
					if (id[c] != '-')
						result += id[c];
				}
				break;
			}
			case 'o': result += os_release("ID"); break;
			case 'w': result += os_release("VERSION_ID"); break;
			case 'B': result += os_release("BUILD_ID"); break;
			case 'W': result += os_release("VARIANT_ID"); break;
			case 'l':
			{
				std::string host = specifiers.hostName;
				result += host.substr(0, host.find('.'));
				break;
			}
			case 'u': result += specifiers.userName; break;
			case 'U': result += specifiers.userId; break;
			case 'h': result += specifiers.home; break;
			case 'H': result += specifiers.hostName; break;
			case 't': result += "/run"; break;
			case 'S': result += "/var/lib"; break;
			case 'C': result += "/var/cache"; break;
			case 'L': result += "/var/log"; break;
			case 'E': result += "/etc"; break;
			case 'T': result += "/tmp"; break;
			case 'V': result += "/var/tmp"; break;
			case '%': result += '%'; break;
			default:
				result += '%';
				result += c;
				break;
		}
	}
	return result;
}


}	// namespace units
