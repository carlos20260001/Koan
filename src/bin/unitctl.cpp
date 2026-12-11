/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

//!	unitctl: controls the launch_daemon's units through its control socket
//!	(docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "unitctl"). The work is done by
//!	unitctl_main() in src/servers/launch/units/ControlProtocol.cpp, which
//!	launch_unit_test runs on the build host.


#include <stdio.h>

#include <string>
#include <vector>

#include "ControlProtocol.h"


int
main(int argc, char** argv)
{
	std::vector<std::string> arguments;
	for (int i = 1; i < argc; i++)
		arguments.push_back(argv[i]);

	std::string output;
	std::string errors;
	int status = units::unitctl_main(arguments, units::kControlSocketPath,
		output, errors);
	fputs(output.c_str(), stdout);
	fflush(stdout);
	fputs(errors.c_str(), stderr);
	return status;
}
