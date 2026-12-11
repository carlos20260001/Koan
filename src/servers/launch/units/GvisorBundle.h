/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_GVISOR_BUNDLE_H
#define LAUNCH_UNITS_GVISOR_BUNDLE_H


//!	Units of the [Sandboxed] list run inside gVisor's runsc
//!	(docs/koan/LAUNCH-DAEMON-GVISOR.md, phase G2): an OCI bundle per unit,
//!	and the ExecRequest of a command rewritten to start runsc on it.
//!	POSIX only: launch_unit_test runs it on the build host.


#include <stdint.h>
#include <string>
#include <vector>

#include "ServiceExec.h"


namespace units {


extern const char* const kRunscPath;
	// where build/gvisor.cmake installs runsc
extern const uint64_t kDefaultOverlaySize;
	// 64 MiB; X-GvisorOverlaySize= in [Service] changes it per unit


/*!	Where runsc and the per-unit files are. The defaults are the running
	system's; the host test points them into a temporary directory and adds
	flags such as --rootless.
*/
struct GvisorSetup {
	std::string			runsc;			// kRunscPath
	std::string			bundleBase;		// /run/launch_daemon/gvisor
	std::string			stateRoot;		// /run/launch_daemon/runsc (--root)
	std::vector<std::string> extraFlags;
		// global flags after the launch_daemon's own

						GvisorSetup();
};


/*!	Writes one command's bundle and rewrites \a request so that it starts
	"runsc ... run --bundle <dir> <id>" in its place.
	The service's arguments, environment, working directory, umask, user,
	groups, rlimits and no-new-privileges go into config.json; the
	rewritten request keeps what applies to the sandbox as a whole (stdio,
	tty, nice, OOM score, I/O and CPU scheduling, the unit's cgroup) and
	drops the rest, so nothing is applied twice.
	Fails with "gVisor not installed" when runsc is missing.
*/
bool gvisor_prepare(const Unit& unit, const GvisorSetup& setup,
	ExecRequest& request, std::string* error);

/*!	The config.json text for \a request (the request before
	gvisor_prepare() rewrites it). */
std::string gvisor_bundle_json(const Unit& unit, const ExecRequest& request);

/*!	runsc's command line for \a unit, without the command
	("run --bundle ..."). */
std::vector<std::string> gvisor_global_flags(const Unit& unit,
	const GvisorSetup& setup, uint64_t overlaySize);

/*!	X-GvisorOverlaySize= of [Service] (bytes, or with a K, M, G or T
	suffix, base 1024), kDefaultOverlaySize without it. */
bool gvisor_overlay_size(const Unit& unit, uint64_t& bytes,
	std::string* error);

/*!	The container ID: the unit name with every byte outside
	[A-Za-z0-9.-] written as _XX (runsc refuses "@"). */
std::string gvisor_container_id(const Unit& unit);

std::string gvisor_bundle_directory(const Unit& unit,
	const GvisorSetup& setup);

/*!	The unit's RuntimeDirectory=, StateDirectory=, CacheDirectory= and
	LogsDirectory= paths: bound writable into the sandbox. */
std::vector<std::string> gvisor_writable_paths(const Unit& unit);

/*!	Sends \a signal to the service through "runsc kill" (\a all: to every
	process of the container). False when runsc fails, for instance
	because the container is gone. */
bool gvisor_kill(const Unit& unit, const GvisorSetup& setup, int signal,
	bool all, std::string* error = NULL);

/*!	"runsc delete --force": a container left behind by an earlier run
	(after a crash) makes "runsc run" with the same ID fail. */
void gvisor_delete(const Unit& unit, const GvisorSetup& setup);

/*!	gvisor_delete() and the bundle directory. */
void gvisor_cleanup(const Unit& unit, const GvisorSetup& setup);

/*!	"runsc run" exits with the service's exit status, or 128 + n when the
	service was killed by signal n: turns the latter back into a signal. */
void gvisor_exit_status(int& exitCode, int& exitSignal);

/*!	Log lines for the unit's [Service] keys that G2 does not map into the
	bundle (applied by later phases or covered by the sandbox). */
std::vector<std::string> gvisor_unmapped_keys(const Unit& unit);

/*!	A JSON string literal, quotes included. */
std::string json_quote(const std::string& text);


}	// namespace units


#endif	// LAUNCH_UNITS_GVISOR_BUNDLE_H
