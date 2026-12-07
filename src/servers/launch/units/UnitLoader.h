/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_UNIT_LOADER_H
#define LAUNCH_UNITS_UNIT_LOADER_H


#include <map>
#include <set>
#include <string>
#include <vector>

#include "UnitFile.h"


namespace units {


struct Unit {
	std::string			name;
		// canonical name: an alias resolves to the unit it links to
	std::string			type;		// "service", "target", ...
	std::string			prefix;		// "getty" of "getty@tty2.service"
	std::string			instance;	// "tty2"
	std::string			fragmentPath;
	std::vector<std::string> dropIns;
	bool				found;
	bool				masked;
	bool				provided;
	bool				defaultDependencies;

	UnitFile			file;
	Specifiers			specifiers;

	std::set<std::string> wants;
	std::set<std::string> requirements;
		// Requires=, BindsTo= and Requisite=: failure propagates
	std::set<std::string> conflicts;
	std::set<std::string> partOf;
	std::set<std::string> onFailure;
	std::set<std::string> after;
	std::set<std::string> before;

						Unit();

			bool		IsService() const { return type == "service"; }
			bool		IsTarget() const { return type == "target"; }
			bool		Startable() const;
				// in the transaction and run by us (service or target)
};


/*!	Finds, reads and links unit files below a root directory ("" for the
	running system; the host test uses a temporary tree).
*/
class UnitLoader {
public:
								UnitLoader(const std::string& root = "");
								~UnitLoader();

			void				SetSearchPath(
									const std::vector<std::string>& paths);
				// relative to the root, first match wins
			void				SetProvided(
									const std::vector<std::string>& patterns);
			bool				ReadConfiguration(const std::string& path);
				// [Provided] patterns, one per line or several per line

			Unit*				Load(const std::string& name);
			Unit*				Find(const std::string& name) const;
				// a unit already loaded, by any of its names

			std::string			StartTarget(const std::string& commandLine);
				// systemd.unit=/launch.unit=, default.target, graphical.target

			/*!	The start unit and everything it pulls in, in the order they
				were reached. Units left out (missing, masked) are not in it;
				provided ones are, with provided set, and pull in nothing.
			*/
			std::vector<Unit*>	Transaction(const std::string& start,
									std::vector<std::string>* log = NULL);

			/*!	For every unit of the transaction the units it starts
				after, by name (After= and the other side's Before=, the
				default dependencies; nothing outside the transaction and
				no provided units). Ordering cycles are cut and logged.
			*/
			std::map<std::string, std::set<std::string> >
								Ordering(const std::vector<Unit*>& units,
									std::vector<std::string>* log = NULL);

			std::string			Canonical(const std::string& name) const;

private:
			std::string			_Path(const std::string& relative) const;
			bool				_FindFragment(const std::string& name,
									std::string& path, bool& masked,
									std::string& aliasTarget) const;
			void				_ReadDropIns(Unit* unit);
			void				_ReadDependencies(Unit* unit);
			void				_ReadDirectoryDependencies(Unit* unit,
									const std::string& name);
			bool				_IsProvided(const std::string& name) const;

			std::string			fRoot;
			std::vector<std::string> fSearchPath;
			std::vector<std::string> fProvided;
			std::map<std::string, Unit*> fUnits;
				// every name, aliases too
			std::map<std::string, std::string> fAliases;
			std::vector<Unit*>	fOwned;
};


bool split_unit_name(const std::string& name, std::string& prefix,
	std::string& instance, std::string& type);
	// "getty@tty2.service" -> "getty", "tty2", "service"


}	// namespace units


#endif	// LAUNCH_UNITS_UNIT_LOADER_H
