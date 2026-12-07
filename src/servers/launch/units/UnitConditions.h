/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_UNIT_CONDITIONS_H
#define LAUNCH_UNITS_UNIT_CONDITIONS_H


#include <set>
#include <string>
#include <vector>

#include "UnitLoader.h"


namespace units {


/*!	What conditions look at; the root and the facts can be set for tests. */
struct ConditionContext {
	std::string			root;
	std::string			commandLine;
	std::set<std::string> virtualization;
		// "vm", "container" and names ("kvm", "qemu"); empty on bare metal
	std::string			architecture;	// "x86-64", "arm64", ...
	std::string			hostName;

						ConditionContext();
			void		Detect();
				// reads /proc/cmdline, DMI, cpuinfo, uname, hostname
};


struct ConditionResult {
	enum Outcome {
		MET,
		SKIP,		// a Condition*= is false: the unit is skipped
		FAIL		// an Assert*= is false: the unit fails
	};

	Outcome				outcome;
	std::string			reason;
	std::vector<std::string> unknown;
		// condition names not understood (taken as true)

						ConditionResult() : outcome(MET) {}
};


ConditionResult check_conditions(const Unit& unit,
	const ConditionContext& context);


}	// namespace units


#endif	// LAUNCH_UNITS_UNIT_CONDITIONS_H
