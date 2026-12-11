/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "UnitLoader.h"

#include <dirent.h>
#include <limits.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <sstream>


namespace units {


static const char* const kDefaultSearchPath[] = {
	"/etc/systemd/system",
	"/run/systemd/system",
	"/usr/local/lib/systemd/system",
	"/usr/lib/systemd/system",
	"/lib/systemd/system",
	NULL
};


Unit::Unit()
	:
	found(false),
	masked(false),
	provided(false),
	sandboxed(false),
	defaultDependencies(true)
{
}


bool
Unit::Startable() const
{
	return found && !masked && !provided
		&& (IsService() || IsTarget() || IsTimer() || IsSocket()
			|| IsPath());
}


bool
split_unit_name(const std::string& name, std::string& prefix,
	std::string& instance, std::string& type)
{
	size_t dot = name.rfind('.');
	if (dot == std::string::npos || dot == 0 || dot + 1 == name.size())
		return false;
	type = name.substr(dot + 1);
	std::string base = name.substr(0, dot);
	size_t at = base.find('@');
	if (at == std::string::npos) {
		prefix = base;
		instance.clear();
	} else {
		prefix = base.substr(0, at);
		instance = base.substr(at + 1);
	}
	return !prefix.empty();
}


static std::string
base_name(const std::string& path)
{
	size_t slash = path.rfind('/');
	return slash == std::string::npos ? path : path.substr(slash + 1);
}


static std::vector<std::string>
directory_entries(const std::string& path)
{
	std::vector<std::string> entries;
	DIR* directory = opendir(path.c_str());
	if (directory == NULL)
		return entries;
	while (struct dirent* entry = readdir(directory)) {
		if (entry->d_name[0] == '.')
			continue;
		entries.push_back(entry->d_name);
	}
	closedir(directory);
	std::sort(entries.begin(), entries.end());
	return entries;
}


// #pragma mark - UnitLoader


UnitLoader::UnitLoader(const std::string& root)
	:
	fRoot(root)
{
	for (int i = 0; kDefaultSearchPath[i] != NULL; i++)
		fSearchPath.push_back(kDefaultSearchPath[i]);
}


UnitLoader::~UnitLoader()
{
	for (size_t i = 0; i < fOwned.size(); i++)
		delete fOwned[i];
}


void
UnitLoader::SetSearchPath(const std::vector<std::string>& paths)
{
	fSearchPath = paths;
}


void
UnitLoader::SetProvided(const std::vector<std::string>& patterns)
{
	fProvided = patterns;
}


void
UnitLoader::SetSandboxed(const std::vector<std::string>& patterns)
{
	fSandboxed = patterns;
}


bool
UnitLoader::ReadConfiguration(const std::string& path)
{
	std::ifstream stream(_Path(path).c_str());
	if (!stream)
		return false;
	std::string line;
	std::vector<std::string>* list = NULL;
	while (std::getline(stream, line)) {
		line = trim(line);
		if (line.empty() || line[0] == '#' || line[0] == ';')
			continue;
		if (line[0] == '[') {
			if (line == "[Provided]")
				list = &fProvided;
			else if (line == "[Sandboxed]")
				list = &fSandboxed;
			else
				list = NULL;
			continue;
		}
		if (list == NULL)
			continue;
		std::vector<std::string> words = split_words(line);
		list->insert(list->end(), words.begin(), words.end());
	}
	return true;
}


std::string
UnitLoader::_Path(const std::string& relative) const
{
	return fRoot + relative;
}


bool
UnitLoader::_IsProvided(const std::string& name) const
{
	for (size_t i = 0; i < fProvided.size(); i++) {
		if (glob_match(fProvided[i], name))
			return true;
	}
	return false;
}


bool
UnitLoader::_IsSandboxed(const std::string& name) const
{
	for (size_t i = 0; i < fSandboxed.size(); i++) {
		if (glob_match(fSandboxed[i], name))
			return true;
	}
	return false;
}


/*!	The unit file for \a name: the first directory of the search path that
	has the name; a link to /dev/null masks it, a link to another unit file
	makes \a name an alias of that unit.
*/
bool
UnitLoader::_FindFragment(const std::string& name, std::string& path,
	bool& masked, std::string& aliasTarget) const
{
	masked = false;
	aliasTarget.clear();
	for (size_t i = 0; i < fSearchPath.size(); i++) {
		std::string candidate = _Path(fSearchPath[i] + "/" + name);
		struct stat st;
		if (lstat(candidate.c_str(), &st) != 0)
			continue;

		if (S_ISLNK(st.st_mode)) {
			char target[PATH_MAX];
			ssize_t length = readlink(candidate.c_str(), target,
				sizeof(target) - 1);
			if (length > 0) {
				target[length] = '\0';
				if (strcmp(target, "/dev/null") == 0) {
					masked = true;
					path = candidate;
					return true;
				}
				std::string targetName = base_name(target);
				if (targetName != name)
					aliasTarget = targetName;
			}
		} else if (S_ISCHR(st.st_mode)) {
			masked = true;
			path = candidate;
			return true;
		}
		path = candidate;
		return true;
	}
	return false;
}


void
UnitLoader::Forget(const std::string& name)
{
	std::map<std::string, Unit*>::iterator found = fUnits.find(name);
	if (found == fUnits.end())
		return;
	Unit* unit = found->second;
	for (std::map<std::string, Unit*>::const_iterator iterator
			= fUnits.begin(); iterator != fUnits.end(); iterator++) {
		if (iterator->second == unit && iterator->first != name)
			return;
				// an alias names it too: kept
	}
	fUnits.erase(found);
	fAliases.erase(name);
	std::vector<Unit*>::iterator owned = std::find(fOwned.begin(),
		fOwned.end(), unit);
	if (owned != fOwned.end())
		fOwned.erase(owned);
	delete unit;
}


std::string
UnitLoader::Canonical(const std::string& name) const
{
	std::map<std::string, std::string>::const_iterator found
		= fAliases.find(name);
	return found == fAliases.end() ? name : found->second;
}


Unit*
UnitLoader::Find(const std::string& name) const
{
	std::map<std::string, Unit*>::const_iterator found = fUnits.find(name);
	return found == fUnits.end() ? NULL : found->second;
}


Unit*
UnitLoader::Load(const std::string& name)
{
	if (Unit* unit = Find(name))
		return unit;

	std::string prefix, instance, type;
	if (!split_unit_name(name, prefix, instance, type))
		return NULL;

	std::string path;
	bool masked = false;
	std::string aliasTarget;
	bool found = _FindFragment(name, path, masked, aliasTarget);

	// An instance without a file of its own uses the template.
	if (!found && !instance.empty()) {
		found = _FindFragment(prefix + "@." + type, path, masked,
			aliasTarget);
		if (!aliasTarget.empty()) {
			// a template aliasing a template: "foo@.service" -> "bar@.service"
			std::string targetPrefix, targetInstance, targetType;
			if (split_unit_name(aliasTarget, targetPrefix, targetInstance,
					targetType)) {
				aliasTarget = targetPrefix + "@" + instance + "." + targetType;
			}
		}
	}

	if (found && !masked && !aliasTarget.empty() && aliasTarget != name) {
		// Aliases share the unit they link to.
		Unit* target = Load(aliasTarget);
		if (target != NULL) {
			fUnits[name] = target;
			fAliases[name] = target->name;
			return target;
		}
	}

	Unit* unit = new Unit;
	fOwned.push_back(unit);
	fUnits[name] = unit;

	unit->name = name;
	unit->type = type;
	unit->prefix = prefix;
	unit->instance = instance;
	unit->found = found;
	unit->masked = masked;
	unit->provided = _IsProvided(name);
	unit->sandboxed = !unit->provided && _IsSandboxed(name);
		// a unit in both lists is provided; Transaction() logs it
	unit->specifiers.unitName = name;
	unit->specifiers.prefix = prefix;
	unit->specifiers.instance = instance;
	// The system manager's own: %u, %U, %h are root's (systemd.unit(5)).
	unit->specifiers.userName = "root";
	unit->specifiers.userId = "0";
	unit->specifiers.home = "/root";
	char host[256];
	if (gethostname(host, sizeof(host)) == 0) {
		host[sizeof(host) - 1] = '\0';
		unit->specifiers.hostName = host;
	}

	if (!found || masked)
		return unit;

	unit->fragmentPath = path;
	unit->specifiers.fragmentPath = path;
	unit->file.ParseFile(path);
	_ReadDropIns(unit);

	unit->defaultDependencies
		= unit->file.Bool("Unit", "DefaultDependencies", true);
	if (unit->IsTimer()) {
		std::string service = unit->file.Value("Timer", "Unit");
		if (service.empty()) {
			service = prefix + (instance.empty() ? "" : "@" + instance)
				+ ".service";
		}
		unit->triggers = expand_specifiers(service, unit->specifiers);
	}
	if (unit->IsSocket()) {
		std::string service;
		if (unit->file.Bool("Socket", "Accept", false))
			service = prefix + "@.service";
		else {
			service = unit->file.Value("Socket", "Service");
			if (service.empty()) {
				service = prefix + (instance.empty() ? "" : "@" + instance)
					+ ".service";
			}
		}
		unit->triggers = expand_specifiers(service, unit->specifiers);
	}
	if (unit->IsPath()) {
		std::string service = unit->file.Value("Path", "Unit");
		if (service.empty()) {
			service = prefix + (instance.empty() ? "" : "@" + instance)
				+ ".service";
		}
		unit->triggers = expand_specifiers(service, unit->specifiers);
	}
	_ReadDependencies(unit);
	return unit;
}


/*!	name.type.d/, the template's, the prefixes' (foo-.service.d/) and the
	type's (service.d/) drop-ins, *.conf, ordered by file name; a file name
	in an earlier directory of the search path hides it in later ones.
*/
void
UnitLoader::_ReadDropIns(Unit* unit)
{
	std::vector<std::string> directories;
	directories.push_back(unit->type + ".d");
	// "foo-bar-baz.service": "foo-.service.d", "foo-bar-.service.d"
	std::string base = unit->prefix;
	for (size_t dash = base.find('-'); dash != std::string::npos;
			dash = base.find('-', dash + 1)) {
		directories.push_back(base.substr(0, dash + 1) + "." + unit->type
			+ ".d");
	}
	if (!unit->instance.empty())
		directories.push_back(unit->prefix + "@." + unit->type + ".d");
	directories.push_back(unit->name + ".d");

	std::map<std::string, std::string> files;
		// file name -> path, the search path's priority applied
	for (size_t d = 0; d < directories.size(); d++) {
		for (size_t i = 0; i < fSearchPath.size(); i++) {
			std::string directory = _Path(fSearchPath[i] + "/"
				+ directories[d]);
			std::vector<std::string> entries = directory_entries(directory);
			for (size_t e = 0; e < entries.size(); e++) {
				const std::string& entry = entries[e];
				if (entry.size() < 6
					|| entry.compare(entry.size() - 5, 5, ".conf") != 0)
					continue;
				if (files.find(entry) == files.end())
					files[entry] = directory + "/" + entry;
			}
		}
	}

	for (std::map<std::string, std::string>::const_iterator iterator
			= files.begin(); iterator != files.end(); iterator++) {
		struct stat st;
		if (lstat(iterator->second.c_str(), &st) == 0 && S_ISLNK(st.st_mode)) {
			char target[PATH_MAX];
			ssize_t length = readlink(iterator->second.c_str(), target,
				sizeof(target) - 1);
			if (length > 0) {
				target[length] = '\0';
				if (strcmp(target, "/dev/null") == 0)
					continue;
			}
		}
		std::string text;
		std::ifstream stream(iterator->second.c_str());
		if (!stream)
			continue;
		std::stringstream buffer;
		buffer << stream.rdbuf();
		unit->file.ParseText(buffer.str());
		unit->dropIns.push_back(iterator->second);
	}
}


static void
add_names(std::set<std::string>& set, const UnitFile& file,
	const char* key, const Specifiers& specifiers)
{
	std::vector<std::string> words = file.Words("Unit", key);
	for (size_t i = 0; i < words.size(); i++)
		set.insert(expand_specifiers(words[i], specifiers));
}


void
UnitLoader::_ReadDependencies(Unit* unit)
{
	const UnitFile& file = unit->file;
	const Specifiers& specifiers = unit->specifiers;
	add_names(unit->wants, file, "Wants", specifiers);
	add_names(unit->requirements, file, "Requires", specifiers);
	add_names(unit->requirements, file, "Requisite", specifiers);
	add_names(unit->requirements, file, "BindsTo", specifiers);
	add_names(unit->conflicts, file, "Conflicts", specifiers);
	add_names(unit->partOf, file, "PartOf", specifiers);
	add_names(unit->partOf, file, "BindsTo", specifiers);
	add_names(unit->onFailure, file, "OnFailure", specifiers);
	add_names(unit->after, file, "After", specifiers);
	add_names(unit->before, file, "Before", specifiers);

	_ReadDirectoryDependencies(unit, unit->name);
	if (!unit->instance.empty())
		_ReadDirectoryDependencies(unit, unit->prefix + "@." + unit->type);

	if (unit->defaultDependencies) {
		if (unit->IsService()) {
			unit->requirements.insert("sysinit.target");
			unit->after.insert("sysinit.target");
			unit->after.insert("basic.target");
		}
		if (unit->IsTimer()) {
			// docs/koan/LAUNCH-DAEMON-TRIGGERS.md: before timers.target
			// (which wants it, see Transaction()), after sysinit.target
			unit->before.insert("timers.target");
			unit->after.insert("sysinit.target");
		}
		if (unit->IsSocket()) {
			// the same with sockets.target
			unit->before.insert("sockets.target");
			unit->after.insert("sysinit.target");
		}
		if (unit->IsPath()) {
			// and with paths.target
			unit->before.insert("paths.target");
			unit->after.insert("sysinit.target");
		}
		unit->conflicts.insert("shutdown.target");
		unit->before.insert("shutdown.target");
	}
}


/*!	name.wants/ and name.requires/: what "systemctl enable" links. */
void
UnitLoader::_ReadDirectoryDependencies(Unit* unit, const std::string& name)
{
	for (size_t i = 0; i < fSearchPath.size(); i++) {
		std::vector<std::string> entries = directory_entries(
			_Path(fSearchPath[i] + "/" + name + ".wants"));
		unit->wants.insert(entries.begin(), entries.end());
		entries = directory_entries(
			_Path(fSearchPath[i] + "/" + name + ".requires"));
		unit->requirements.insert(entries.begin(), entries.end());
	}
}


std::string
UnitLoader::StartTarget(const std::string& commandLine)
{
	std::istringstream stream(commandLine);
	std::string word;
	std::string chosen;
	while (stream >> word) {
		if (word.compare(0, 13, "systemd.unit=") == 0)
			chosen = word.substr(13);
		else if (word.compare(0, 12, "launch.unit=") == 0)
			chosen = word.substr(12);
	}
	if (!chosen.empty())
		return chosen;

	std::string path;
	bool masked;
	std::string aliasTarget;
	if (_FindFragment("default.target", path, masked, aliasTarget)
		&& !masked && !aliasTarget.empty())
		return aliasTarget;
	return "graphical.target";
}


std::vector<Unit*>
UnitLoader::Transaction(const std::string& start,
	std::vector<std::string>* log)
{
	std::vector<Unit*> units;
	std::set<Unit*> seen;
	std::vector<std::string> queue;
	queue.push_back(start);

	for (size_t q = 0; q < queue.size(); q++) {
		Unit* unit = Load(queue[q]);
		if (unit == NULL) {
			if (log != NULL)
				log->push_back(queue[q] + ": not a unit name");
			continue;
		}
		if (seen.find(unit) != seen.end())
			continue;
		seen.insert(unit);

		if (!unit->found || unit->masked) {
			if (log != NULL) {
				log->push_back(unit->name
					+ (unit->masked ? ": masked" : ": not found"));
			}
			continue;
		}
		units.push_back(unit);
		if (unit->provided) {
			if (log != NULL && _IsSandboxed(unit->name)) {
				log->push_back(unit->name
					+ ": in [Provided] and [Sandboxed], taken as provided");
			}
			continue;
		}

		std::set<std::string> pulled(unit->wants);
		pulled.insert(unit->requirements.begin(), unit->requirements.end());
		for (std::set<std::string>::const_iterator iterator = pulled.begin();
				iterator != pulled.end(); iterator++) {
			queue.push_back(*iterator);
		}
	}

	std::set<std::string> inTransaction;
	for (size_t i = 0; i < units.size(); i++)
		inTransaction.insert(units[i]->name);

	// A timer with default dependencies is wanted by timers.target: when
	// both are in the transaction, the target wants the timer (and so
	// waits for it below).
	Unit* timers = Find("timers.target");
	if (timers != NULL
		&& inTransaction.find(timers->name) != inTransaction.end()) {
		for (size_t i = 0; i < units.size(); i++) {
			if (units[i]->IsTimer() && units[i]->defaultDependencies
				&& !units[i]->provided)
				timers->wants.insert(units[i]->name);
		}
	}
	// The same for path units and paths.target.
	Unit* paths = Find("paths.target");
	if (paths != NULL
		&& inTransaction.find(paths->name) != inTransaction.end()) {
		for (size_t i = 0; i < units.size(); i++) {
			if (units[i]->IsPath() && units[i]->defaultDependencies
				&& !units[i]->provided)
				paths->wants.insert(units[i]->name);
		}
	}
	// The same for sockets and sockets.target. A service that one of the
	// transaction's Accept=no socket units starts is ordered after it: its
	// sockets are bound before it runs.
	Unit* sockets = Find("sockets.target");
	bool socketsTarget = sockets != NULL
		&& inTransaction.find(sockets->name) != inTransaction.end();
	for (size_t i = 0; i < units.size(); i++) {
		Unit* socket = units[i];
		if (!socket->IsSocket() || socket->provided)
			continue;
		if (socketsTarget && socket->defaultDependencies)
			sockets->wants.insert(socket->name);
		if (socket->file.Bool("Socket", "Accept", false))
			continue;
		Unit* service = Find(socket->triggers);
		if (service != NULL && service != socket
			&& inTransaction.find(service->name) != inTransaction.end())
			service->after.insert(socket->name);
	}

	// A target waits for the units it pulls in, unless they opt out of
	// default dependencies (systemd.target(5)).
	for (size_t i = 0; i < units.size(); i++) {
		Unit* target = units[i];
		if (!target->IsTarget() || !target->defaultDependencies)
			continue;
		std::set<std::string> pulled(target->wants);
		pulled.insert(target->requirements.begin(), target->requirements.end());
		for (std::set<std::string>::const_iterator iterator = pulled.begin();
				iterator != pulled.end(); iterator++) {
			Unit* unit = Find(*iterator);
			if (unit != NULL && unit->defaultDependencies && unit != target
				&& inTransaction.find(unit->name) != inTransaction.end())
				target->after.insert(unit->name);
		}
	}
	return units;
}


std::map<std::string, std::set<std::string> >
UnitLoader::Ordering(const std::vector<Unit*>& units,
	std::vector<std::string>* log)
{
	std::map<std::string, Unit*> byName;
	for (size_t i = 0; i < units.size(); i++) {
		if (!units[i]->provided)
			byName[units[i]->name] = units[i];
	}

	std::map<std::string, std::set<std::string> > waitsFor;
	for (size_t i = 0; i < units.size(); i++) {
		Unit* unit = units[i];
		if (unit->provided)
			continue;
		std::set<std::string>& waits = waitsFor[unit->name];
		for (std::set<std::string>::const_iterator iterator
				= unit->after.begin(); iterator != unit->after.end();
				iterator++) {
			std::string other = Canonical(*iterator);
			if (other != unit->name && byName.find(other) != byName.end())
				waits.insert(other);
		}
		for (std::set<std::string>::const_iterator iterator
				= unit->before.begin(); iterator != unit->before.end();
				iterator++) {
			std::string other = Canonical(*iterator);
			if (other != unit->name && byName.find(other) != byName.end())
				waitsFor[other].insert(unit->name);
		}
	}

	// Cut cycles: depth first, an edge back into the current path closes
	// one; it goes, and the walk starts over until none is left.
	while (true) {
		std::map<std::string, int> state;
			// 0 new, 1 on the path, 2 done
		std::vector<std::string> path;
		std::string cutFrom, cutTo;

		struct Walker {
			std::map<std::string, std::set<std::string> >& graph;
			std::map<std::string, int>& state;
			std::vector<std::string>& path;
			std::string& cutFrom;
			std::string& cutTo;

			bool Visit(const std::string& node)
			{
				state[node] = 1;
				path.push_back(node);
				std::set<std::string>& edges = graph[node];
				for (std::set<std::string>::const_iterator iterator
						= edges.begin(); iterator != edges.end(); iterator++) {
					int s = state[*iterator];
					if (s == 1) {
						cutFrom = node;
						cutTo = *iterator;
						return true;
					}
					if (s == 0 && Visit(*iterator))
						return true;
				}
				path.pop_back();
				state[node] = 2;
				return false;
			}
		} walker = { waitsFor, state, path, cutFrom, cutTo };

		bool found = false;
		for (std::map<std::string, Unit*>::const_iterator iterator
				= byName.begin(); iterator != byName.end() && !found;
				iterator++) {
			if (state[iterator->first] == 0)
				found = walker.Visit(iterator->first);
		}
		if (!found)
			break;

		waitsFor[cutFrom].erase(cutTo);
		if (log != NULL) {
			std::string cycle;
			bool in = false;
			for (size_t i = 0; i < path.size(); i++) {
				if (path[i] == cutTo)
					in = true;
				if (in)
					cycle += path[i] + " -> ";
			}
			log->push_back("ordering cycle " + cycle + cutTo + "; "
				+ cutFrom + " no longer waits for " + cutTo);
		}
	}
	return waitsFor;
}


}	// namespace units
