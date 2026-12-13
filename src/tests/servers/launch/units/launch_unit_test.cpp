/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

//!	Host test of the launch_daemon's systemd unit support
//!	(docs/koan/LAUNCH-DAEMON-UNITS.md): parser, loader, transaction,
//!	ordering, conditions, the ordering kept by a parallel run, and the
//!	gVisor bundles of [Sandboxed] units (docs/koan/LAUNCH-DAEMON-GVISOR.md),
//!	calendar events, timer units, socket units and path units
//!	(docs/koan/LAUNCH-DAEMON-TRIGGERS.md). Socket-activated services are
//!	this program run again with "--socket-helper".
//!	With LAUNCH_UNIT_TEST_RUNSC set to a runsc binary, bundles are also run
//!	with "runsc --rootless".


#include <algorithm>
#include <arpa/inet.h>
#include <condition_variable>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <grp.h>
#include <limits.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/kvm.h>
#include <linux/seccomp.h>
#include <map>
#include <mutex>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pwd.h>
#include <set>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <string.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

#include "Calendar.h"
#include "ControlProtocol.h"
#include "ControlServer.h"
#include "DBusClient.h"
#include "GvisorBundle.h"
#include "PathUnit.h"
#include "SandboxMode.h"
#include "TimerUnit.h"
#include "UnitConditions.h"
#include "UnitFile.h"
#include "ServiceExec.h"
#include "SocketUnit.h"
#include "UnitLoader.h"


using namespace units;


static int sChecks = 0;
static int sFailures = 0;


#define CHECK(condition) \
	do { \
		sChecks++; \
		if (!(condition)) { \
			sFailures++; \
			fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, \
				#condition); \
		} \
	} while (false)


static std::string sRoot;
static std::string sSelf;
	// this program, run again as a socket-activated service or a helper


static void
write_file(const std::string& path, const std::string& text)
{
	std::string full = sRoot + path;
	for (size_t slash = full.find('/', sRoot.size() + 1);
			slash != std::string::npos; slash = full.find('/', slash + 1)) {
		mkdir(full.substr(0, slash).c_str(), 0755);
	}
	std::ofstream stream(full.c_str());
	stream << text;
}


static void
make_link(const std::string& target, const std::string& path)
{
	std::string full = sRoot + path;
	for (size_t slash = full.find('/', sRoot.size() + 1);
			slash != std::string::npos; slash = full.find('/', slash + 1)) {
		mkdir(full.substr(0, slash).c_str(), 0755);
	}
	if (symlink(target.c_str(), full.c_str()) != 0)
		perror(full.c_str());
}


static bool
has(const std::set<std::string>& set, const std::string& value)
{
	return set.find(value) != set.end();
}


// #pragma mark - parser


static void
test_parser()
{
	UnitFile file;
	file.ParseText(
		"# comment\n"
		"[Unit]\n"
		"Description=Test \\\n"
		"  continued\n"
		"; another comment\n"
		"Wants=a.service b.service\n"
		"Wants=c.service\n"
		"After=x.target\n"
		"After=\n"
		"After=y.target\n"
		"\n"
		"[Service]\n"
		"Type = oneshot\n"
		"RemainAfterExit=yes\n"
		"TimeoutSec=1min 30s\n"
		"RestartSec=250ms\n"
		"ExecStart=/bin/true\n");

	CHECK(file.Value("Unit", "Description") == "Test  continued");
	std::vector<std::string> wants = file.Words("Unit", "Wants");
	CHECK(wants.size() == 3 && wants[2] == "c.service");
	std::vector<std::string> after = file.Words("Unit", "After");
	CHECK(after.size() == 1 && after[0] == "y.target");
	CHECK(file.Value("Service", "Type") == "oneshot");
	CHECK(file.Bool("Service", "RemainAfterExit", false));
	CHECK(file.TimeSpan("Service", "TimeoutSec", 0) == 90000000LL);
	CHECK(file.TimeSpan("Service", "RestartSec", 0) == 250000);
	CHECK(file.TimeSpan("Service", "Missing", 7) == 7);

	int64_t span;
	CHECK(parse_time_span("infinity", span) && span == kInfinity);
	CHECK(parse_time_span("5", span) && span == 5000000);
	CHECK(!parse_time_span("5 parsecs", span));

	bool value;
	CHECK(parse_bool("on", value) && value);
	CHECK(parse_bool("No", value) && !value);
	CHECK(!parse_bool("maybe", value));

	std::vector<std::string> words = split_words(
		"one \"two words\" 'three \\\\u' \\x41");
	CHECK(words.size() == 4);
	CHECK(words[1] == "two words");
	CHECK(words[2] == "three \\u");
	CHECK(words[3] == "A");
}


static void
test_exec_lines()
{
	ExecCommand command;
	CHECK(parse_exec_line("-/sbin/agetty -o '-- \\\\u' --noreset - ${TERM}",
		command));
	CHECK(command.ignoreFailure);
	CHECK(command.arguments.size() == 6);
	CHECK(command.arguments[0] == "/sbin/agetty");
	CHECK(command.arguments[2] == "-- \\u");

	CHECK(parse_exec_line("@/bin/foo bar --x", command));
	CHECK(command.argv0 == "bar");
	CHECK(command.arguments.size() == 2 && command.arguments[1] == "--x");

	CHECK(parse_exec_line("!!/usr/lib/systemd/systemd-timesyncd", command));
	CHECK(command.privileged && !command.ignoreFailure);

	CHECK(parse_exec_line(":/bin/echo $HOME", command));
	CHECK(command.noExpansion);

	CHECK(!parse_exec_line("-", command));

	std::map<std::string, std::string> environment;
	environment["TERM"] = "linux";
	environment["OPTS"] = "-a  -b";
	std::vector<std::string> in;
	in.push_back("/bin/x");
	in.push_back("$OPTS");
	in.push_back("--term=${TERM}");
	in.push_back("$$literal");
	in.push_back("$MISSING");
	std::vector<std::string> out = expand_variables(in, environment);
	CHECK(out.size() == 5);
	CHECK(out[1] == "-a" && out[2] == "-b");
	CHECK(out[3] == "--term=linux");
	CHECK(out[4] == "$literal");
}


static void
test_specifiers()
{
	Specifiers specifiers;
	specifiers.unitName = "getty@tty2.service";
	specifiers.prefix = "getty";
	specifiers.instance = "tty2";
	specifiers.home = "/root";
	CHECK(expand_specifiers("/dev/%I %n %N %p %h %t %%",
		specifiers) == "/dev/tty2 getty@tty2.service getty@tty2 getty /root "
			"/run %");

	struct utsname name;
	uname(&name);
	CHECK(expand_specifiers("/lib/modules/%v/x", specifiers)
		== std::string("/lib/modules/") + name.release + "/x");
	CHECK(expand_specifiers("%a", specifiers).size() > 0);

	specifiers.instance = "dev-sda1";
	CHECK(expand_specifiers("%I", specifiers) == "dev/sda1");
	CHECK(unescape_unit_name("a\\x2db") == "a-b");
}


// #pragma mark - loader


static void
build_tree()
{
	char temp[] = "/tmp/launch_unit_test.XXXXXX";
	sRoot = mkdtemp(temp);

	const std::string lib = "/usr/lib/systemd/system/";
	const std::string etc = "/etc/systemd/system/";

	write_file(lib + "sysinit.target",
		"[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "basic.target",
		"[Unit]\nRequires=sysinit.target\nAfter=sysinit.target\n"
		"DefaultDependencies=no\n");
	write_file(lib + "multi-user.target",
		"[Unit]\nRequires=basic.target\nAfter=basic.target\n");
	write_file(lib + "graphical.target",
		"[Unit]\nRequires=multi-user.target\nAfter=multi-user.target\n"
		"Wants=display-manager.service\n");
	make_link(lib + "graphical.target", lib + "default.target");

	write_file(lib + "janus.service",
		"[Unit]\nDescription=janus\nDefaultDependencies=no\n"
		"After=seatd.service missing.service\n"
		"[Service]\nExecStart=/system/servers/janus\n");
	make_link(lib + "janus.service", etc + "display-manager.service");
	write_file(etc + "janus.service.d/splash.conf",
		"[Service]\nExecStartPre=-/usr/libexec/vos-splash --stage 7\n");
	write_file(lib + "service.d/10-all.conf",
		"[Service]\nEnvironment=ALL=1\n");
	write_file(lib + "janus.service.d/splash.conf",
		"[Service]\nExecStartPre=/hidden\n");

	write_file(lib + "seatd.service",
		"[Service]\nExecStart=seatd -g video\n"
		"[Install]\nWantedBy=multi-user.target\n");
	make_link(lib + "seatd.service",
		etc + "multi-user.target.wants/seatd.service");

	write_file(lib + "getty@.service",
		"[Unit]\nAfter=systemd-user-sessions.service\n"
		"[Service]\nTTYPath=/dev/%I\nExecStart=-/sbin/agetty - $TERM\n");
	make_link(lib + "getty@.service",
		etc + "getty.target.wants/getty@tty2.service");
	write_file(lib + "getty.target", "[Unit]\n");
	make_link(lib + "getty.target",
		etc + "multi-user.target.wants/getty.target");

	write_file(lib + "masked.service", "[Service]\nExecStart=/bin/true\n");
	make_link("/dev/null", etc + "masked.service");
	write_file(lib + "multi-user.target.d/50-more.conf",
		"[Unit]\nWants=masked.service dbus.service cycle-a.service\n");

	write_file(lib + "dbus.service",
		"[Service]\nExecStart=/usr/bin/dbus-daemon --system\n"
		"[Unit]\nWants=dbus.socket\n");

	write_file(lib + "cycle-a.service",
		"[Unit]\nWants=cycle-b.service\nAfter=cycle-b.service\n"
		"[Service]\nExecStart=/bin/true\n");
	write_file(lib + "cycle-b.service",
		"[Unit]\nAfter=cycle-a.service\n[Service]\nExecStart=/bin/true\n");
}


static void
test_loader()
{
	UnitLoader loader(sRoot);
	std::vector<std::string> provided;
	provided.push_back("dbus.*");
	loader.SetProvided(provided);

	CHECK(loader.StartTarget("quiet splash") == "graphical.target");
	CHECK(loader.StartTarget("systemd.unit=multi-user.target")
		== "multi-user.target");

	Unit* janus = loader.Load("display-manager.service");
	CHECK(janus != NULL && janus->name == "janus.service");
	CHECK(loader.Canonical("display-manager.service") == "janus.service");
	CHECK(!janus->defaultDependencies);
	// /etc's splash.conf hides /usr/lib's of the same name
	std::vector<std::string> pre = janus->file.Values("Service",
		"ExecStartPre");
	CHECK(pre.size() == 1 && pre[0] == "-/usr/libexec/vos-splash --stage 7");
	CHECK(janus->file.Value("Service", "Environment") == "ALL=1");
	CHECK(janus->dropIns.size() == 2);

	Unit* getty = loader.Load("getty@tty2.service");
	CHECK(getty != NULL && getty->found && getty->instance == "tty2");
	CHECK(expand_specifiers(getty->file.Value("Service", "TTYPath"),
		getty->specifiers) == "/dev/tty2");
	CHECK(has(getty->requirements, "sysinit.target"));
	CHECK(has(getty->after, "basic.target"));

	Unit* masked = loader.Load("masked.service");
	CHECK(masked != NULL && masked->masked);

	Unit* seatd = loader.Load("seatd.service");
	CHECK(seatd != NULL && has(seatd->before, "shutdown.target"));

	std::vector<std::string> log;
	std::vector<Unit*> transaction = loader.Transaction(
		loader.StartTarget(""), &log);
	std::set<std::string> names;
	for (size_t i = 0; i < transaction.size(); i++)
		names.insert(transaction[i]->name);
	CHECK(has(names, "graphical.target"));
	CHECK(has(names, "multi-user.target"));
	CHECK(has(names, "basic.target") && has(names, "sysinit.target"));
	CHECK(has(names, "janus.service"));
	CHECK(has(names, "seatd.service"));
	CHECK(has(names, "getty.target") && has(names, "getty@tty2.service"));
	CHECK(has(names, "dbus.service"));
	CHECK(!has(names, "dbus.socket"));
		// provided units pull in nothing
	CHECK(!has(names, "masked.service"));
	CHECK(loader.Find("dbus.service")->provided);

	// the multi-user target waits for what it wants
	Unit* multiUser = loader.Find("multi-user.target");
	CHECK(has(multiUser->after, "seatd.service"));

	std::map<std::string, std::set<std::string> > order
		= loader.Ordering(transaction, &log);
	CHECK(has(order["janus.service"], "seatd.service"));
	CHECK(!has(order["janus.service"], "missing.service"));
	CHECK(has(order["seatd.service"], "basic.target"));
	CHECK(has(order["basic.target"], "sysinit.target"));
	CHECK(has(order["graphical.target"], "multi-user.target"));
	CHECK(!has(order["seatd.service"], "dbus.service"));
	// the cycle a <-> b is cut, one edge stays
	CHECK(has(order["cycle-a.service"], "cycle-b.service")
		!= has(order["cycle-b.service"], "cycle-a.service"));
	bool cycleLogged = false;
	for (size_t i = 0; i < log.size(); i++) {
		if (log[i].find("ordering cycle") != std::string::npos)
			cycleLogged = true;
	}
	CHECK(cycleLogged);
}


// #pragma mark - conditions


static void
test_conditions()
{
	write_file("/var/lib/flag", "x");
	write_file("/var/lib/empty", "");
	mkdir((sRoot + "/srv").c_str(), 0755);

	ConditionContext context;
	context.root = sRoot;
	context.commandLine = "quiet splash vitruvian.safemode=1";
	context.virtualization.insert("vm");
	context.virtualization.insert("kvm");
	context.architecture = "x86-64";

	Unit unit;
	unit.file.ParseText(
		"[Unit]\n"
		"ConditionPathExists=/var/lib/flag\n"
		"ConditionPathExists=!/var/lib/none\n"
		"ConditionFileNotEmpty=/var/lib/flag\n"
		"ConditionKernelCommandLine=splash\n"
		"ConditionKernelCommandLine=vitruvian.safemode\n"
		"ConditionVirtualization=kvm\n"
		"ConditionArchitecture=x86-64\n"
		"ConditionPathIsDirectory=/srv\n");
	CHECK(check_conditions(unit, context).outcome == ConditionResult::MET);

	Unit skipped;
	skipped.file.ParseText("[Unit]\nConditionFileNotEmpty=/var/lib/empty\n");
	ConditionResult result = check_conditions(skipped, context);
	CHECK(result.outcome == ConditionResult::SKIP);
	CHECK(result.reason.find("FileNotEmpty") != std::string::npos);

	Unit triggering;
	triggering.file.ParseText(
		"[Unit]\nConditionPathExists=|/nope\n"
		"ConditionPathExists=|/var/lib/flag\n");
	CHECK(check_conditions(triggering, context).outcome
		== ConditionResult::MET);
	Unit noTrigger;
	noTrigger.file.ParseText(
		"[Unit]\nConditionPathExists=|/nope\nConditionPathExists=|/nope2\n");
	CHECK(check_conditions(noTrigger, context).outcome
		== ConditionResult::SKIP);

	Unit asserted;
	asserted.file.ParseText("[Unit]\nAssertVirtualization=no\n");
	CHECK(check_conditions(asserted, context).outcome
		== ConditionResult::FAIL);

	Unit unknown;
	unknown.file.ParseText("[Unit]\nConditionFoo=bar\n");
	result = check_conditions(unknown, context);
	CHECK(result.outcome == ConditionResult::MET && result.unknown.size() == 1);

	Unit firstBoot;
	firstBoot.file.ParseText("[Unit]\nConditionFirstBoot=yes\n");
	CHECK(check_conditions(firstBoot, context).outcome
		== ConditionResult::MET);
	write_file("/etc/machine-id", "0123456789abcdef0123456789abcdef\n");
	CHECK(check_conditions(firstBoot, context).outcome
		== ConditionResult::SKIP);
}


// #pragma mark - execution


static std::string
read_file(const std::string& path)
{
	std::ifstream stream(path.c_str());
	std::string text;
	std::getline(stream, text, '\0');
	return text;
}


static void
test_exec()
{
	std::string out = sRoot + "/exec-out";
	mkdir((sRoot + "/work").c_str(), 0755);

	Unit unit;
	unit.name = "exec-test.service";
	unit.type = "service";
	unit.file.ParseText(
		"[Service]\n"
		"Environment=FOO=bar \"GREETING=hello world\"\n"
		"Environment=OPTS=-n\n"
		"WorkingDirectory=" + sRoot + "/work\n"
		"StandardOutput=file:" + out + "\n"
		"UnsetEnvironment=LANG\n");

	UserInfo user;
	std::string error;
	CHECK(resolve_user(unit, user, &error));
	std::map<std::string, std::string> extra;
	extra["INVOCATION_ID"] = "0123";
	std::map<std::string, std::string> environment = unit_environment(unit,
		user, extra, sRoot);
	CHECK(environment["FOO"] == "bar");
	CHECK(environment["GREETING"] == "hello world");
	CHECK(environment["INVOCATION_ID"] == "0123");
	CHECK(environment.find("PATH") != environment.end());

	ExecCommand command;
	CHECK(parse_exec_line("sh -c 'echo $FOO:$GREETING:$(pwd)' $OPTS",
		command));
	ExecRequest request;
	CHECK(prepare_exec(unit, command, user, environment, "", "", request,
		&error));
	CHECK(request.path == "/usr/bin/sh" || request.path == "/bin/sh");
	CHECK(request.arguments.size() == 4 && request.arguments[3] == "-n");

	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0);
	int exitCode, exitSignal;
	CHECK(wait_child(pidfd, pid, 5000000, exitCode, exitSignal));
	CHECK(exitCode == 0 && exitSignal == 0);
	if (pidfd >= 0)
		close(pidfd);
	CHECK(read_file(out) == "bar:hello world:" + sRoot + "/work\n");

	// an exec failure is an error of spawn_process(), not an exit
	CHECK(parse_exec_line("/nonexistent/program", command));
	CHECK(prepare_exec(unit, command, user, environment, "", "", request,
		&error));
	error.clear();
	CHECK(spawn_process(request, &pidfd, &error) < 0);
	CHECK(error.find("No such file") != std::string::npos);

	// exit codes and timeouts
	CHECK(parse_exec_line("/bin/sh -c 'exit 3'", command));
	CHECK(prepare_exec(unit, command, user, environment, "", "", request,
		&error));
	pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0 && wait_child(pidfd, pid, kInfinity, exitCode, exitSignal));
	CHECK(exitCode == 3);
	if (pidfd >= 0)
		close(pidfd);

	CHECK(parse_exec_line("/bin/sleep 5", command));
	CHECK(prepare_exec(unit, command, user, environment, "", "", request,
		&error));
	pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0 && !wait_child(pidfd, pid, 100000, exitCode, exitSignal));
	kill(pid, SIGKILL);
	CHECK(wait_child(pidfd, pid, kInfinity, exitCode, exitSignal));
	CHECK(exitSignal == SIGKILL);
	if (pidfd >= 0)
		close(pidfd);

	std::map<std::string, std::string> file;
	parse_environment_file("# comment\nexport A=1\nB=\"two words\"\n"
		"C='x' \n", file);
	CHECK(file["A"] == "1" && file["B"] == "two words" && file["C"] == "x");
}


// #pragma mark - parallel run


/*!	Runs the ordering graph on \a workers threads, as the launch_daemon's
	worker pool does: a unit starts once everything it waits for finished.
	Checks that no unit started before those.
*/
static void
run_ordering(const std::map<std::string, std::set<std::string> >& order,
	int workers)
{
	std::mutex lock;
	std::condition_variable changed;
	std::set<std::string> finished;
	std::set<std::string> taken;
	std::map<std::string, std::set<std::string> > finishedWhenStarted;
	int running = 0;
	int maxRunning = 0;

	auto work = [&]() {
		while (true) {
			std::string name;
			{
				std::unique_lock<std::mutex> locker(lock);
				while (true) {
					if (taken.size() == order.size())
						return;
					for (auto iterator = order.begin();
							iterator != order.end(); iterator++) {
						if (taken.count(iterator->first) != 0)
							continue;
						bool ready = true;
						for (auto wait = iterator->second.begin();
								wait != iterator->second.end(); wait++) {
							if (finished.count(*wait) == 0) {
								ready = false;
								break;
							}
						}
						if (ready) {
							name = iterator->first;
							break;
						}
					}
					if (!name.empty())
						break;
					changed.wait(locker);
				}
				taken.insert(name);
				finishedWhenStarted[name] = finished;
				running++;
				if (running > maxRunning)
					maxRunning = running;
			}
			usleep(2000);
				// a unit's start takes a while
			{
				std::lock_guard<std::mutex> locker(lock);
				finished.insert(name);
				running--;
			}
			changed.notify_all();
		}
	};

	std::vector<std::thread> threads;
	for (int i = 0; i < workers; i++)
		threads.push_back(std::thread(work));
	for (size_t i = 0; i < threads.size(); i++)
		threads[i].join();

	CHECK(finished.size() == order.size());
	for (auto iterator = order.begin(); iterator != order.end(); iterator++) {
		const std::set<std::string>& before
			= finishedWhenStarted[iterator->first];
		for (auto wait = iterator->second.begin();
				wait != iterator->second.end(); wait++) {
			CHECK(before.count(*wait) != 0);
		}
	}
	CHECK(maxRunning <= workers);
	if (workers == 1)
		CHECK(maxRunning == 1);
	else
		CHECK(maxRunning > 1);
		// the test tree has independent units that run side by side
}


static void
test_parallel_order()
{
	UnitLoader loader(sRoot);
	std::vector<std::string> provided;
	provided.push_back("dbus.*");
	loader.SetProvided(provided);
	std::vector<Unit*> transaction = loader.Transaction("graphical.target");

	// More independent work, as on a real system.
	std::map<std::string, std::set<std::string> > order
		= loader.Ordering(transaction);
	for (int i = 0; i < 12; i++) {
		char name[32];
		snprintf(name, sizeof(name), "extra%d.service", i);
		order[name].insert("basic.target");
		order["multi-user.target"].insert(name);
	}

	run_ordering(order, 1);
	run_ordering(order, 8);
}


// #pragma mark - gVisor


static void
test_sandboxed_list()
{
	write_file("/system/data/launch_units.conf",
		"[Provided]\n"
		"dbus.*\n"
		"[Sandboxed]\n"
		"# comment\n"
		"seatd.service getty@*.service\n"
		"dbus.service\n"
		"[Other]\n"
		"janus.service\n");

	UnitLoader loader(sRoot);
	CHECK(loader.ReadConfiguration("/system/data/launch_units.conf"));
	std::vector<std::string> log;
	std::vector<Unit*> transaction = loader.Transaction("graphical.target",
		&log);
	CHECK(!transaction.empty());

	Unit* seatd = loader.Find("seatd.service");
	CHECK(seatd != NULL && seatd->sandboxed && !seatd->provided);
	Unit* getty = loader.Find("getty@tty2.service");
	CHECK(getty != NULL && getty->sandboxed);
	Unit* janus = loader.Find("janus.service");
	CHECK(janus != NULL && !janus->sandboxed);
		// [Other] is not [Sandboxed]
	Unit* dbus = loader.Find("dbus.service");
	CHECK(dbus != NULL && dbus->provided && !dbus->sandboxed);

	int overlap = 0;
	for (size_t i = 0; i < log.size(); i++) {
		if (log[i] == "dbus.service: in [Provided] and [Sandboxed], "
				"taken as provided")
			overlap++;
	}
	CHECK(overlap == 1);

	// SetSandboxed() replaces the list
	UnitLoader other(sRoot);
	std::vector<std::string> patterns;
	patterns.push_back("janus.*");
	other.SetSandboxed(patterns);
	CHECK(other.Load("janus.service")->sandboxed);
	CHECK(!other.Load("seatd.service")->sandboxed);
}


static void
check_text(const std::string& actual, const std::string& expected,
	const char* what)
{
	CHECK(actual == expected);
	if (actual != expected) {
		fprintf(stderr, "%s, expected:\n%s\nactual:\n%s\n", what,
			expected.c_str(), actual.c_str());
	}
}


static const char* const kRootUnitJson = R"({
	"ociVersion": "1.0.2",
	"process": {
		"terminal": false,
		"user": {
			"uid": 0,
			"gid": 0,
			"umask": 18
		},
		"args": [
			"/bin/echo",
			"hello world"
		],
		"env": [
			"MSG=tab\there \"q\" back\\slash\u0001",
			"PATH=/usr/bin:/bin"
		],
		"cwd": "/",
		"noNewPrivileges": false
	},
	"root": {
		"path": "/",
		"readonly": false
	},
	"mounts": [
		{
			"destination": "/proc",
			"type": "proc",
			"source": "proc"
		},
		{
			"destination": "/sys",
			"type": "sysfs",
			"source": "sysfs",
			"options": [
				"nosuid",
				"noexec",
				"nodev",
				"ro"
			]
		}
	],
	"linux": {
		"namespaces": [
			{
				"type": "pid"
			},
			{
				"type": "ipc"
			},
			{
				"type": "uts"
			},
			{
				"type": "mount"
			}
		]
	}
}
)";


static const char* const kWorkerUnitJson = R"({
	"ociVersion": "1.0.2",
	"process": {
		"terminal": false,
		"user": {
			"uid": 1000,
			"gid": 1001,
			"umask": 63,
			"additionalGids": [
				1001,
				27
			]
		},
		"args": [
			"/usr/bin/worker",
			"--state",
			"/var/lib/worker"
		],
		"env": [
			"PATH=/usr/bin:/bin",
			"STATE_DIRECTORY=/var/lib/worker"
		],
		"cwd": "/var/lib/worker",
		"rlimits": [
			{
				"type": "RLIMIT_CORE",
				"hard": 18446744073709551615,
				"soft": 18446744073709551615
			},
			{
				"type": "RLIMIT_NOFILE",
				"hard": 4096,
				"soft": 1024
			}
		],
		"noNewPrivileges": true
	},
	"root": {
		"path": "/",
		"readonly": false
	},
	"mounts": [
		{
			"destination": "/proc",
			"type": "proc",
			"source": "proc"
		},
		{
			"destination": "/sys",
			"type": "sysfs",
			"source": "sysfs",
			"options": [
				"nosuid",
				"noexec",
				"nodev",
				"ro"
			]
		},
		{
			"destination": "/run/worker",
			"type": "bind",
			"source": "/run/worker",
			"options": [
				"rbind",
				"rw"
			]
		},
		{
			"destination": "/var/lib/worker",
			"type": "bind",
			"source": "/var/lib/worker",
			"options": [
				"rbind",
				"rw"
			]
		},
		{
			"destination": "/var/cache/worker/sub",
			"type": "bind",
			"source": "/var/cache/worker/sub",
			"options": [
				"rbind",
				"rw"
			]
		},
		{
			"destination": "/var/log/worker",
			"type": "bind",
			"source": "/var/log/worker",
			"options": [
				"rbind",
				"rw"
			]
		}
	],
	"linux": {
		"namespaces": [
			{
				"type": "pid"
			},
			{
				"type": "ipc"
			},
			{
				"type": "uts"
			},
			{
				"type": "mount"
			}
		]
	}
}
)";


static void
make_unit(Unit& unit, const std::string& name, const std::string& text)
{
	unit.name = name;
	unit.type = "service";
	unit.found = true;
	unit.sandboxed = true;
	unit.specifiers.unitName = name;
	unit.file.ParseText(text);
}


static void
test_gvisor_bundle()
{
	CHECK(json_quote("a\"b\\c\n\t\r\b\f\x01\x1f\x7f/\xc3\xa9")
		== "\"a\\\"b\\\\c\\n\\t\\r\\b\\f\\u0001\\u001f\\u007f/\xc3\xa9\"");
	CHECK(json_quote("") == "\"\"");

	// a unit as root, with characters JSON escapes
	Unit plain;
	make_unit(plain, "plain.service",
		"[Service]\nExecStart=/bin/echo \"hello world\"\n");
	UserInfo root;
	std::map<std::string, std::string> environment;
	environment["PATH"] = "/usr/bin:/bin";
	environment["MSG"] = "tab\there \"q\" back\\slash\x01";
	ExecCommand command;
	ExecRequest request;
	std::string error;
	CHECK(parse_exec_line(plain.file.Value("Service", "ExecStart"), command));
	CHECK(prepare_exec(plain, command, root, environment, "", "", request,
		&error));
	check_text(gvisor_bundle_json(plain, request), kRootUnitJson,
		"plain.service");
	// the host's name, which the loader puts in the specifiers
	plain.specifiers.hostName = "board";
	std::string named = gvisor_bundle_json(plain, request);
	CHECK(named.find("\n\t},\n\t\"hostname\": \"board\",\n\t\"root\": {")
		!= std::string::npos);
	plain.specifiers.hostName.clear();

	// a unit with a user and the keys G2 maps
	Unit worker;
	make_unit(worker, "worker.service",
		"[Service]\n"
		"User=worker\n"
		"ExecStart=@/usr/bin/worker worker-main --state $STATE_DIRECTORY\n"
		"WorkingDirectory=-/var/lib/worker\n"
		"UMask=0077\n"
		"LimitNOFILE=1024:4096\n"
		"LimitCORE=infinity\n"
		"NoNewPrivileges=yes\n"
		"RuntimeDirectory=worker\n"
		"StateDirectory=worker\n"
		"CacheDirectory=worker/sub\n"
		"LogsDirectory=worker\n"
		"PrivateNetwork=yes\n"
		"ProtectSystem=strict\n"
		"MemoryMax=64M\n"
		"X-GvisorOverlaySize=128M\n");
	UserInfo user;
	user.known = true;
	user.name = "worker";
	user.uid = 1000;
	user.gid = 1001;
	user.home = "/var/lib/worker";
	user.groups.push_back(1001);
	user.groups.push_back(27);
	environment.clear();
	environment["PATH"] = "/usr/bin:/bin";
	environment["STATE_DIRECTORY"] = "/var/lib/worker";
	const std::string procs
		= "/sys/fs/cgroup/launch_daemon/worker.service/cgroup.procs";
	CHECK(parse_exec_line(worker.file.Value("Service", "ExecStart"),
		command));
	CHECK(prepare_exec(worker, command, user, environment, "/log", procs,
		request, &error));
	CHECK(request.arguments[0] == "worker-main");
	check_text(gvisor_bundle_json(worker, request), kWorkerUnitJson,
		"worker.service");

	std::vector<std::string> unmapped = gvisor_unmapped_keys(worker);
	CHECK(unmapped.size() == 2);
	CHECK(unmapped.size() == 2
		&& unmapped[0] == "worker.service: MemoryMax= not applied in the "
			"sandbox yet"
		&& unmapped[1] == "worker.service: ProtectSystem= covered by the "
			"sandbox");
	CHECK(gvisor_unmapped_keys(plain).empty());

	// the request rewrite
	GvisorSetup setup;
	CHECK(setup.runsc == "/usr/libexec/launch_daemon/gvisor/runsc");
	CHECK(setup.bundleBase == "/run/launch_daemon/gvisor");
	CHECK(setup.stateRoot == "/run/launch_daemon/runsc");
	setup.runsc = sRoot + "/gvisor/runsc";
	setup.bundleBase = sRoot + "/run/gvisor";
	setup.stateRoot = sRoot + "/run/runsc";
	write_file("/gvisor/runsc", "#!/bin/sh\nexit 0\n");
	chmod(setup.runsc.c_str(), 0755);

	ExecRequest original = request;
	CHECK(gvisor_prepare(worker, setup, request, &error));
	const std::string bundle = sRoot + "/run/gvisor/worker.service";
	std::vector<std::string> expected;
	expected.push_back(setup.runsc);
	expected.push_back("--root=" + setup.stateRoot);
	expected.push_back("--platform=systrap");
	expected.push_back("--network=none");
	expected.push_back("--overlay2=root:memory,size=134217728");
	expected.push_back("--ignore-cgroups");
	expected.push_back("run");
	expected.push_back("--bundle=" + bundle);
	expected.push_back("--pid-file=" + bundle + "/runsc.pid");
	expected.push_back("worker.service");
	CHECK(request.arguments == expected);
	CHECK(request.path == setup.runsc);
	CHECK(request.environment.size() == 1
		&& request.environment[0].compare(0, 5, "PATH=") == 0);
	CHECK(!request.dropPrivileges && request.uid == 0 && request.gid == 0
		&& request.groups.empty());
	CHECK(request.workingDirectory == "/"
		&& !request.workingDirectoryOptional);
	CHECK(request.umask == 022);
	CHECK(request.limits.empty());
	CHECK(!request.noNewPrivileges);
	// what applies to the sandbox as a whole stays
	CHECK(request.cgroupProcs == procs);
	CHECK(request.output.kind == original.output.kind
		&& request.output.path == "/log");
	CHECK(read_file(bundle + "/config.json") == kWorkerUnitJson);
	struct stat st;
	CHECK(stat(bundle.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);

	// without PrivateNetwork= the host's network
	request = original;
	Unit hostNet;
	make_unit(hostNet, "getty@tty2.service",
		"[Service]\nExecStart=/bin/true\n");
	CHECK(gvisor_prepare(hostNet, setup, request, &error));
	CHECK(request.arguments.size() == 10
		&& request.arguments[3] == "--network=host"
		&& request.arguments[4] == "--overlay2=root:memory,size=67108864"
		&& request.arguments[9] == "getty_40tty2.service");

	// cleanup removes the bundle directory
	gvisor_cleanup(worker, setup);
	CHECK(access(bundle.c_str(), F_OK) != 0);
	gvisor_cleanup(hostNet, setup);
	CHECK(access((sRoot + "/run/gvisor/getty@tty2.service").c_str(), F_OK)
		!= 0);

	// the overlay size
	struct {
		const char*	value;
		bool		valid;
		uint64_t	bytes;
	} sizes[] = {
		{ "", true, 64ULL << 20 },
		{ "128M", true, 128ULL << 20 },
		{ "64MiB", true, 64ULL << 20 },
		{ "2g", true, 2ULL << 30 },
		{ "512K", true, 512ULL << 10 },
		{ "1048576", true, 1048576 },
		{ "4096B", true, 4096 },
		{ "lots", false, 0 },
		{ "0", false, 0 },
		{ "-5M", false, 0 },
		{ "12Q", false, 0 },
		{ "99999999999999999999", false, 0 },
		{ NULL, false, 0 }
	};
	for (int i = 0; sizes[i].value != NULL; i++) {
		Unit sized;
		make_unit(sized, "sized.service", std::string("[Service]\n")
			+ (sizes[i].value[0] != '\0'
				? std::string("X-GvisorOverlaySize=") + sizes[i].value + "\n"
				: std::string()));
		uint64_t bytes = 0;
		error.clear();
		bool valid = gvisor_overlay_size(sized, bytes, &error);
		CHECK(valid == sizes[i].valid);
		if (valid)
			CHECK(bytes == sizes[i].bytes);
		else
			CHECK(error.find("X-GvisorOverlaySize=") != std::string::npos);
	}
	Unit badSize;
	make_unit(badSize, "bad.service",
		"[Service]\nExecStart=/bin/true\nX-GvisorOverlaySize=lots\n");
	request = original;
	CHECK(!gvisor_prepare(badSize, setup, request, &error));
	CHECK(request.arguments == original.arguments);

	// runsc missing
	setup.runsc = sRoot + "/gvisor/missing";
	request = original;
	error.clear();
	CHECK(!gvisor_prepare(worker, setup, request, &error));
	CHECK(error.compare(0, 19, "runsc not installed") == 0);
	CHECK(request.path == original.path
		&& request.arguments == original.arguments);
	CHECK(access(bundle.c_str(), F_OK) != 0);

	// container IDs and exit statuses
	Unit odd;
	make_unit(odd, "a_b\\x2dc.service", "");
	CHECK(gvisor_container_id(odd) == "a_5fb_5cx2dc.service");
	int exitCode = 137, exitSignal = 0;
	gvisor_exit_status(exitCode, exitSignal);
	CHECK(exitSignal == 9 && exitCode == -1);
	exitCode = 7;
	exitSignal = 0;
	gvisor_exit_status(exitCode, exitSignal);
	CHECK(exitCode == 7 && exitSignal == 0);
	exitCode = 255;
	gvisor_exit_status(exitCode, exitSignal);
	CHECK(exitCode == 255 && exitSignal == 0);
}


static std::string
read_directory(const std::string& path)
{
	std::string names;
	DIR* directory = opendir(path.c_str());
	if (directory == NULL)
		return names;
	while (struct dirent* entry = readdir(directory))
		names += std::string(entry->d_name) + " ";
	closedir(directory);
	return names;
}


/*!	Runs a generated bundle with a real runsc, rootless (needs no root):
	the exit status comes back, the service is PID 1, its kernel is
	gVisor's, it has the host name, it sees neither the host's processes nor writes outside its
	bound directories reach the host, and "runsc kill" reaches it.
*/
static void
test_gvisor_end_to_end()
{
	const char* runsc = getenv("LAUNCH_UNIT_TEST_RUNSC");
	if (runsc == NULL || runsc[0] == '\0') {
		printf("launch_unit_test: gVisor end-to-end skipped "
			"(LAUNCH_UNIT_TEST_RUNSC not set)\n");
		return;
	}
	char runtimeBase[64];
	snprintf(runtimeBase, sizeof(runtimeBase), "/run/user/%d",
		(int)getuid());
	if (access(runtimeBase, W_OK) != 0) {
		printf("launch_unit_test: gVisor end-to-end skipped "
			"(%s not writable)\n", runtimeBase);
		return;
	}

	GvisorSetup setup;
	setup.runsc = runsc;
	setup.bundleBase = sRoot + "/e2e/gvisor";
	setup.stateRoot = sRoot + "/e2e/runsc";
	setup.extraFlags.push_back("--rootless");

	char directory[96];
	snprintf(directory, sizeof(directory), "user/%d/launch-unit-test-%d",
		(int)getuid(), (int)getpid());
	const std::string bound = std::string("/run/") + directory;
	char hostOnly[64];
	snprintf(hostOnly, sizeof(hostOnly), "/tmp/launch-unit-test-%d",
		(int)getpid());
	char hostProc[32];
	snprintf(hostProc, sizeof(hostProc), "/proc/%d", (int)getpid());
	const std::string log = sRoot + "/e2e.log";

	Unit unit;
	make_unit(unit, "e2e@one.service",
		std::string("[Service]\n"
		"Type=oneshot\n"
		"PrivateNetwork=yes\n"
		"RuntimeDirectory=") + directory + "\n"
		"ExecStart=/bin/sh -c 'echo pid=$$$$; dmesg | head -n 1; hostname; "
			"test -e " + hostProc + " && echo host-process-visible; "
			"echo inside > " + hostOnly + " && echo overlay-write; "
			"echo bound > $RUNTIME_DIRECTORY/file; exit 7'\n"
		"StandardOutput=file:" + log + "\n");
	unit.specifiers.hostName = "e2e-host";
	UserInfo user;
	std::string error;
	std::map<std::string, std::string> environment;
	environment["PATH"] = "/usr/bin:/bin";
	CHECK(create_unit_directories(unit, user, environment, &error));
	ExecCommand command;
	ExecRequest request;
	CHECK(parse_exec_line(unit.file.Value("Service", "ExecStart"), command));
	CHECK(prepare_exec(unit, command, user, environment, log, "", request,
		&error));
	CHECK(gvisor_prepare(unit, setup, request, &error));

	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0);
	int exitCode = -1, exitSignal = 0;
	CHECK(pid > 0 && wait_child(pidfd, pid, 60000000, exitCode, exitSignal));
	if (pidfd >= 0)
		close(pidfd);
	gvisor_exit_status(exitCode, exitSignal);
	CHECK(exitCode == 7 && exitSignal == 0);

	std::string output = read_file(log);
	CHECK(output.find("pid=1\n") != std::string::npos);
	CHECK(output.find("gVisor") != std::string::npos);
	CHECK(output.find("\ne2e-host\n") != std::string::npos);
	CHECK(output.find("host-process-visible") == std::string::npos);
	CHECK(output.find("overlay-write") != std::string::npos);
	CHECK(access(hostOnly, F_OK) != 0);
	CHECK(read_file(bound + "/file") == "bound\n");
	printf("launch_unit_test: sandbox output:\n%s", output.c_str());

	// "runsc run" removed its container; cleanup removes the bundle
	gvisor_cleanup(unit, setup);
	CHECK(access(gvisor_bundle_directory(unit, setup).c_str(), F_OK) != 0);

	// a running service stops through "runsc kill"
	Unit service;
	make_unit(service, "e2e-stop.service",
		std::string("[Service]\n"
		"PrivateNetwork=yes\n"
		"RuntimeDirectory=") + directory + "\n"
		"ExecStart=/bin/sh -c 'trap \"exit 42\" TERM; "
			"touch $RUNTIME_DIRECTORY/ready; "
			"while true; do sleep 0.1; done'\n");
	unlink((bound + "/ready").c_str());
	CHECK(parse_exec_line(service.file.Value("Service", "ExecStart"),
		command));
	CHECK(prepare_exec(service, command, user, environment, log, "", request,
		&error));
	gvisor_delete(service, setup);
	CHECK(gvisor_prepare(service, setup, request, &error));
	pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0);
	if (pid <= 0)
		fprintf(stderr, "e2e-stop.service: %s\n", error.c_str());
	for (int i = 0; i < 300 && access((bound + "/ready").c_str(), F_OK) != 0;
			i++)
		usleep(100000);
	CHECK(access((bound + "/ready").c_str(), F_OK) == 0);
	bool killed = gvisor_kill(service, setup, SIGTERM, false, &error);
	CHECK(killed);
	if (!killed) {
		fprintf(stderr, "runsc kill: %s\n", error.c_str());
		if (pid > 0)
			kill(pid, SIGKILL);
	}
	CHECK(pid > 0 && wait_child(pidfd, pid, 30000000, exitCode, exitSignal));
	if (pidfd >= 0)
		close(pidfd);
	gvisor_exit_status(exitCode, exitSignal);
	CHECK(exitCode == 42 && exitSignal == 0);
	CHECK(!gvisor_kill(service, setup, SIGTERM, false, NULL));
		// the container is gone
	gvisor_cleanup(service, setup);
	CHECK(access(gvisor_bundle_directory(service, setup).c_str(), F_OK)
		!= 0);
	// no container state left under --root
	std::string state = read_directory(setup.stateRoot);
	CHECK(state.find("e2e") == std::string::npos);
	if (state.find("e2e") != std::string::npos)
		fprintf(stderr, "left in %s: %s\n", setup.stateRoot.c_str(),
			state.c_str());

	remove_runtime_directories(unit);
	CHECK(access(bound.c_str(), F_OK) != 0);
}


// #pragma mark - sandbox modes (G7)


/*!	The mode choice with every combination of the probes: KVM is asked
	only with runsc installed, and nothing runs unsandboxed. */
static void
test_sandbox_mode()
{
	CHECK(std::string(sandbox_mode_name(SANDBOX_GVISOR_KVM)) == "gvisor-kvm");
	CHECK(std::string(sandbox_mode_name(SANDBOX_GVISOR_SYSTRAP))
		== "gvisor-systrap");
	CHECK(std::string(sandbox_mode_name(SANDBOX_NONE)) == "none");
	CHECK(sandbox_mode("gvisor-kvm") == SANDBOX_GVISOR_KVM);
	CHECK(sandbox_mode("gvisor-systrap") == SANDBOX_GVISOR_SYSTRAP);
	CHECK(sandbox_mode("other") == SANDBOX_NONE);
	CHECK(std::string(sandbox_mode_platform(SANDBOX_GVISOR_KVM)) == "kvm");
	CHECK(std::string(sandbox_mode_platform(SANDBOX_GVISOR_SYSTRAP))
		== "systrap");
	CHECK(sandbox_mode_platform(SANDBOX_NONE) == NULL);
	CHECK(std::string(kNoSandboxError) == "no sandbox available");

	for (int runsc = 0; runsc < 2; runsc++) {
		for (int kvm = 0; kvm < 2; kvm++) {
			int runscCalls = 0;
			int kvmCalls = 0;
			SandboxProbes probes;
			probes.runscInstalled = [&]() {
				runscCalls++;
				return runsc != 0;
			};
			probes.kvmUsable = [&](std::string* problem) {
				kvmCalls++;
				if (kvm == 0 && problem != NULL)
					*problem = "/dev/kvm: No such file or directory";
				return kvm != 0;
			};
			SandboxChoice choice = choose_sandbox_mode(probes);
			CHECK(runscCalls == 1);
			CHECK(kvmCalls == (runsc ? 1 : 0));
			CHECK(choice.runsc == (runsc != 0));
			CHECK(choice.kvmChecked == (runsc != 0));
			if (runsc && kvm) {
				CHECK(choice.mode == SANDBOX_GVISOR_KVM);
				CHECK(choice.fallback.empty() && choice.kvmProblem.empty()
					&& choice.kvm);
			} else if (runsc) {
				CHECK(choice.mode == SANDBOX_GVISOR_SYSTRAP);
				CHECK(choice.fallback == "KVM not usable: /dev/kvm: No such "
					"file or directory");
				CHECK(choice.kvmProblem
					== "/dev/kvm: No such file or directory" && !choice.kvm);
			} else {
				CHECK(choice.mode == SANDBOX_NONE);
				CHECK(choice.fallback == "no sandbox available");
				CHECK(!choice.kvm && choice.kvmProblem.empty());
			}
		}
	}
	// probes left out count as "no"
	SandboxProbes empty;
	CHECK(choose_sandbox_mode(empty).mode == SANDBOX_NONE);
	SandboxProbes noKvm;
	noKvm.runscInstalled = []() { return true; };
	SandboxChoice choice = choose_sandbox_mode(noKvm);
	CHECK(choice.mode == SANDBOX_GVISOR_SYSTRAP
		&& choice.fallback == "KVM not usable: not checked");

	// the real probes
	std::string problem;
	CHECK(!kvm_usable(sRoot + "/no-kvm", &problem));
	CHECK(problem == sRoot + "/no-kvm: No such file or directory");
	problem.clear();
	CHECK(!kvm_usable("/dev/null", &problem));
	CHECK(problem.compare(0, 21, "KVM_GET_API_VERSION: ") == 0);
	write_file("/modes/runsc", "#!/bin/sh\nexit 0\n");
	chmod((sRoot + "/modes/runsc").c_str(), 0755);
	choice = choose_sandbox_mode(system_sandbox_probes(sRoot + "/modes/runsc",
		sRoot + "/no-kvm"));
	CHECK(choice.mode == SANDBOX_GVISOR_SYSTRAP && choice.fallback
		== "KVM not usable: " + sRoot + "/no-kvm: No such file or directory");
	choice = choose_sandbox_mode(system_sandbox_probes(sRoot + "/modes/none",
		sRoot + "/no-kvm"));
	CHECK(choice.mode == SANDBOX_NONE);
	problem.clear();
	bool usable = kvm_usable(kKvmDevice, &problem);
	printf("launch_unit_test: %s here is %s%s%s\n", kKvmDevice,
		usable ? "usable" : "not usable", usable ? "" : ": ",
		problem.c_str());
	choice = choose_sandbox_mode(system_sandbox_probes(sRoot + "/modes/runsc"));
	CHECK(choice.mode == (usable ? SANDBOX_GVISOR_KVM : SANDBOX_GVISOR_SYSTRAP));

	// the platform in runsc's command line
	Unit unit;
	make_unit(unit, "mode.service", "[Service]\nExecStart=/bin/true\n");
	GvisorSetup setup;
	setup.runsc = sRoot + "/modes/runsc";
	setup.bundleBase = sRoot + "/modes/gvisor";
	setup.stateRoot = sRoot + "/modes/state";
	UserInfo root;
	std::map<std::string, std::string> environment;
	environment["PATH"] = "/usr/bin:/bin";
	ExecCommand command;
	ExecRequest request;
	std::string error;
	CHECK(parse_exec_line(unit.file.Value("Service", "ExecStart"), command));
	CHECK(prepare_exec(unit, command, root, environment, "", "", request,
		&error));
	ExecRequest kvmRequest = request;
	CHECK(gvisor_prepare(unit, setup, kvmRequest, &error, "kvm"));
	CHECK(kvmRequest.arguments.size() > 2
		&& kvmRequest.arguments[2] == "--platform=kvm");
	ExecRequest systrapRequest = request;
	CHECK(gvisor_prepare(unit, setup, systrapRequest, &error, "systrap"));
	CHECK(systrapRequest.arguments.size() > 2
		&& systrapRequest.arguments[2] == "--platform=systrap");
	gvisor_cleanup(unit, setup);
}


/*!	The KVM start failure: the signal on measured runsc output, and the
	retry with systrap through a stand-in runsc that fails with
	--platform=kvm as the real one does. */
static void
test_kvm_fallback()
{
	// runsc release-20261130.0, KVM_CREATE_VM refused (measured)
	static const char* const kNone = "running container: starting container: "
		"setting up network: creating default loopback interface: creating "
		"loopback link and routes: urpc method "
		"\"containerManager.SetNetworkArgs\" failed: connection reset by "
		"peer: the sandbox exited before the container started (see the "
		"sandbox logs)\n";
	static const char* const kHost = "running container: starting container: "
		"starting root container: urpc method \"containerManager.StartRoot\" "
		"failed: connection reset by peer: the sandbox exited before the "
		"container started (see the sandbox logs)\n";
	CHECK(gvisor_kvm_start_failed(128, 0, kNone));
	CHECK(gvisor_kvm_start_failed(128, 0, std::string("service line\n")
		+ kHost));
	CHECK(gvisor_run_error(std::string("a\n") + kHost + "b\n")
		== std::string(kHost).substr(0, strlen(kHost) - 1));
	CHECK(gvisor_run_error("no error here\n").empty());
	// a service that exits 128 itself, or another status with the text
	CHECK(!gvisor_kvm_start_failed(128, 0, "service output\n"));
	CHECK(!gvisor_kvm_start_failed(128, 0, ""));
	CHECK(!gvisor_kvm_start_failed(7, 0, kNone));
	CHECK(!gvisor_kvm_start_failed(-1, 9, kNone));
	CHECK(!gvisor_kvm_start_failed(128, 0, std::string("x ") + kNone));

	// the retry, as UnitManager runs it for a oneshot
	write_file("/fallback/runsc",
		"#!/bin/sh\n"
		"for a in \"$@\"; do\n"
		"  if [ \"$a\" = --platform=kvm ]; then\n"
		"    printf '%s' '" + std::string(kHost).substr(0, strlen(kHost) - 1)
			+ "' >&2; echo >&2; exit 128\n"
		"  fi\n"
		"done\n"
		"echo service-ran; exit 0\n");
	chmod((sRoot + "/fallback/runsc").c_str(), 0755);
	GvisorSetup setup;
	setup.runsc = sRoot + "/fallback/runsc";
	setup.bundleBase = sRoot + "/fallback/gvisor";
	setup.stateRoot = sRoot + "/fallback/state";
	Unit unit;
	make_unit(unit, "fallback.service",
		"[Service]\nType=oneshot\nExecStart=/bin/true\n");
	const std::string log = sRoot + "/fallback.log";
	write_file("/fallback.log", "earlier line\n");
	UserInfo root;
	std::map<std::string, std::string> environment;
	environment["PATH"] = "/usr/bin:/bin";
	ExecCommand command;
	ExecRequest original;
	std::string error;
	CHECK(parse_exec_line(unit.file.Value("Service", "ExecStart"), command));
	CHECK(prepare_exec(unit, command, root, environment, log, "", original,
		&error));
	CHECK(original.output.kind == StdioSpec::FILE_APPEND
		&& original.error.kind == StdioSpec::INHERIT);

	const char* platforms[] = { "kvm", "systrap" };
	int statuses[2] = { -1, -1 };
	bool failed[2] = { false, false };
	for (int attempt = 0; attempt < 2; attempt++) {
		ExecRequest request = original;
		CHECK(gvisor_prepare(unit, setup, request, &error,
			platforms[attempt]));
		size_t offset = read_file(log).size();
		int pidfd;
		pid_t pid = spawn_process(request, &pidfd, &error);
		CHECK(pid > 0);
		int exitCode = -1, exitSignal = 0;
		CHECK(pid > 0 && wait_child(pidfd, pid, 10000000, exitCode,
			exitSignal));
		if (pidfd >= 0)
			close(pidfd);
		statuses[attempt] = exitCode;
		failed[attempt] = gvisor_kvm_start_failed(exitCode, exitSignal,
			read_file(log).substr(offset));
	}
	CHECK(statuses[0] == 128 && failed[0]);
	CHECK(statuses[1] == 0 && !failed[1]);
	CHECK(read_file(log).find("service-ran\n") != std::string::npos);
	gvisor_cleanup(unit, setup);
}


/*!	Runs runsc (LAUNCH_UNIT_TEST_RUNSC) with --platform=kvm, rootless:
	the service runs as PID 1 under KVM, "runsc kill" reaches it, and a
	KVM refused by a seccomp filter around runsc (this program with
	--kvm-block) gives the failure signal, after which systrap runs. */
static void
test_gvisor_kvm_end_to_end()
{
	const char* runsc = getenv("LAUNCH_UNIT_TEST_RUNSC");
	if (runsc == NULL || runsc[0] == '\0') {
		printf("launch_unit_test: gVisor KVM end-to-end skipped "
			"(LAUNCH_UNIT_TEST_RUNSC not set)\n");
		return;
	}
	std::string problem;
	if (!kvm_usable(kKvmDevice, &problem)) {
		printf("launch_unit_test: gVisor KVM end-to-end skipped (%s)\n",
			problem.c_str());
		return;
	}

	GvisorSetup setup;
	setup.runsc = runsc;
	setup.bundleBase = sRoot + "/kvm/gvisor";
	setup.stateRoot = sRoot + "/kvm/runsc";
	setup.extraFlags.push_back("--rootless");
	UserInfo root;
	std::map<std::string, std::string> environment;
	environment["PATH"] = "/usr/bin:/bin";
	std::string error;
	const std::string log = sRoot + "/kvm.log";

	// a oneshot under KVM
	Unit unit;
	make_unit(unit, "kvm-one.service",
		"[Service]\nType=oneshot\nPrivateNetwork=yes\n"
		"ExecStart=/bin/sh -c 'echo pid=$$$$; dmesg | head -n 1; exit 7'\n");
	ExecCommand command;
	ExecRequest original;
	CHECK(parse_exec_line(unit.file.Value("Service", "ExecStart"), command));
	CHECK(prepare_exec(unit, command, root, environment, log, "", original,
		&error));
	ExecRequest request = original;
	CHECK(gvisor_prepare(unit, setup, request, &error, "kvm"));
	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, &error);
	int exitCode = -1, exitSignal = 0;
	CHECK(pid > 0 && wait_child(pidfd, pid, 60000000, exitCode, exitSignal));
	if (pidfd >= 0)
		close(pidfd);
	CHECK(exitCode == 7 && exitSignal == 0);
	CHECK(!gvisor_kvm_start_failed(exitCode, exitSignal, read_file(log)));
	std::string output = read_file(log);
	CHECK(output.find("pid=1\n") != std::string::npos);
	CHECK(output.find("gVisor") != std::string::npos);
	printf("launch_unit_test: KVM sandbox output:\n%s", output.c_str());
	gvisor_cleanup(unit, setup);

	// KVM refused around runsc: the failure signal, then systrap
#if defined(__x86_64__) || defined(__aarch64__)
	size_t offset = read_file(log).size();
	request = original;
	CHECK(gvisor_prepare(unit, setup, request, &error, "kvm"));
	request.arguments.insert(request.arguments.begin(), "--kvm-block");
	request.arguments.insert(request.arguments.begin(), sSelf);
	request.path = sSelf;
	pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0 && wait_child(pidfd, pid, 60000000, exitCode, exitSignal));
	if (pidfd >= 0)
		close(pidfd);
	output = read_file(log).substr(offset);
	CHECK(exitCode == 128 && exitSignal == 0);
	CHECK(gvisor_kvm_start_failed(exitCode, exitSignal, output));
	CHECK(output.find("pid=1") == std::string::npos);
	printf("launch_unit_test: runsc with KVM refused: %s\n",
		gvisor_run_error(output).c_str());
	gvisor_delete(unit, setup);
	offset = read_file(log).size();
	request = original;
	CHECK(gvisor_prepare(unit, setup, request, &error, "systrap"));
	pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0 && wait_child(pidfd, pid, 60000000, exitCode, exitSignal));
	if (pidfd >= 0)
		close(pidfd);
	CHECK(exitCode == 7 && exitSignal == 0);
	CHECK(read_file(log).substr(offset).find("pid=1\n") != std::string::npos);
	gvisor_cleanup(unit, setup);
#else
	printf("launch_unit_test: KVM refusal not checked (architecture)\n");
#endif

	// a running service under KVM stops through "runsc kill" (which is
	// given the default --platform=systrap)
	Unit service;
	make_unit(service, "kvm-stop.service",
		"[Service]\nPrivateNetwork=yes\n"
		"ExecStart=/bin/sh -c 'trap \"exit 42\" TERM; echo ready; "
			"while true; do sleep 0.1; done'\n");
	CHECK(parse_exec_line(service.file.Value("Service", "ExecStart"),
		command));
	CHECK(prepare_exec(service, command, root, environment, log, "", request,
		&error));
	gvisor_delete(service, setup);
	size_t before = read_file(log).size();
	CHECK(gvisor_prepare(service, setup, request, &error, "kvm"));
	pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0);
	for (int i = 0; i < 300 && read_file(log).find("ready\n", before)
			== std::string::npos; i++)
		usleep(100000);
	bool killed = gvisor_kill(service, setup, SIGTERM, false, &error);
	CHECK(killed);
	if (!killed && pid > 0) {
		fprintf(stderr, "runsc kill: %s\n", error.c_str());
		kill(pid, SIGKILL);
	}
	CHECK(pid > 0 && wait_child(pidfd, pid, 30000000, exitCode, exitSignal));
	if (pidfd >= 0)
		close(pidfd);
	gvisor_exit_status(exitCode, exitSignal);
	CHECK(exitCode == 42 && exitSignal == 0);
	gvisor_cleanup(service, setup);

	std::string version = gvisor_version(setup);
	printf("launch_unit_test: runsc version %s\n", version.c_str());
	CHECK(version.compare(0, 8, "release-") == 0);
	CHECK(gvisor_version(setup) == version);
}


/*!	--kvm-block <program> <arguments>: runs the program with the ioctls
	KVM_CREATE_VM and KVM_GET_API_VERSION failing with EPERM (a seccomp
	filter, seccomp(2)), so that runsc's KVM platform cannot start. */
static int
kvm_block(char** argv)
{
#if defined(__x86_64__) || defined(__aarch64__)
#	ifdef __x86_64__
	const uint32_t arch = AUDIT_ARCH_X86_64;
#	else
	const uint32_t arch = AUDIT_ARCH_AARCH64;
#	endif
	struct sock_filter filter[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ioctl, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS,
			offsetof(struct seccomp_data, args[1])),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, KVM_CREATE_VM, 2, 0),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, KVM_GET_API_VERSION, 1, 0),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
	};
	struct sock_fprog program = {
		(unsigned short)(sizeof(filter) / sizeof(filter[0])), filter };
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
		|| syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &program) != 0) {
		perror("seccomp");
		return 126;
	}
	execv(argv[0], argv);
	perror(argv[0]);
	return 127;
#else
	(void)argv;
	return 126;
#endif
}


// #pragma mark - calendar events and timers


static const int64_t kUs = 1000000;


static int64_t
utc(int year, int month, int day, int hour = 0, int minute = 0,
	int second = 0, int64_t microseconds = 0)
{
	return (days_from_civil(year, month, day) * 86400 + hour * 3600
		+ minute * 60 + second) * kUs + microseconds;
}


/*!	The next elapse of \a expression after \a after in \a zone, or -1. */
static int64_t
next_of(const std::string& expression, int64_t after,
	const TimeZone& zone, const std::string& root = "")
{
	CalendarEvent event;
	std::string error;
	if (!event.Parse(expression, &error, root)) {
		fprintf(stderr, "'%s': %s\n", expression.c_str(), error.c_str());
		return -2;
	}
	int64_t next;
	if (!event.Next(after, next, zone))
		return -1;
	return next;
}


static int64_t
next_in_its_zone(const std::string& expression, int64_t after,
	const std::string& root = "")
{
	CalendarEvent event;
	std::string error;
	if (!event.Parse(expression, &error, root)) {
		fprintf(stderr, "'%s': %s\n", expression.c_str(), error.c_str());
		return -2;
	}
	int64_t next;
	if (!event.Next(after, next))
		return -1;
	return next;
}


#define CHECK_TIME(actual, expected) \
	do { \
		int64_t _actual = (actual); \
		int64_t _expected = (expected); \
		CHECK(_actual == _expected); \
		if (_actual != _expected) { \
			fprintf(stderr, "  got %s (%lld), expected %s\n", \
				_actual >= 0 ? format_utc(_actual).c_str() : "none", \
				(long long)_actual, format_utc(_expected).c_str()); \
		} \
	} while (false)


static void
test_calendar_parse()
{
	static const char* const kValid[] = {
		"minutely", "hourly", "daily", "weekly", "monthly", "quarterly",
		"semiannually", "yearly", "annually", "Daily", "  daily  ",
		"Mon..Fri 09:00", "Sat,Sun *-*-* 10:30:15", "*-*-* *:*:*",
		"2026-12-25", "12-25 18:00", "*-02~1", "*-*~7 00:00", "*:0/15",
		"*-*-1/10", "8..18/2:00", "*-*-* 00:00:00.5", "*:*:0/0.25",
		"26-01-01", "*-*-* 00:00 UTC", "*-*-* 00:00 Europe/Madrid",
		"Monday 12:00", "fri..mon 1:2:3", "Sat..Mon", "*-*", "Mon UTC",
		"*-1..3,6-1 6,18:00", "2026/2-01-01", NULL
	};
	for (int i = 0; kValid[i] != NULL; i++) {
		CalendarEvent event;
		std::string error;
		bool parsed = event.Parse(kValid[i], &error);
		CHECK(parsed);
		if (!parsed)
			fprintf(stderr, "  '%s': %s\n", kValid[i], error.c_str());
	}

	static const char* const kInvalid[] = {
		"", "   ", "foo", "*-13-01", "*-*-32", "*-0-01", "25:00", "*:60",
		"*:*:60", "Mon..Funday 12:00", "*-*-* 00:00 Nowhere/Zone",
		"*:0/0", "5..3:00", "*-*-* 00:00 UTC extra",
		"*-*-* 00:00 ../../etc/passwd", "*-*-* 00:00:00.1234567",
		"1969-01-01", "UTC", "1:2:3:4", "1-2-3-4", "daily UTC",
		"*-*-* 1a:00", "*-*-* :00", "Mon,,Tue", NULL
	};
	for (int i = 0; kInvalid[i] != NULL; i++) {
		CalendarEvent event;
		std::string error;
		bool parsed = event.Parse(kInvalid[i], &error);
		CHECK(!parsed && !error.empty());
		if (parsed)
			fprintf(stderr, "  '%s' parsed\n", kInvalid[i]);
	}

	CalendarEvent event;
	std::string error;
	CHECK(!event.Parse("*-*-* 00:00 Nowhere/Zone", &error));
	CHECK(error.find("Nowhere/Zone") != std::string::npos);
	CHECK(!event.Parse("*-13-01", &error));
	CHECK(error.find("13") != std::string::npos);
	CHECK(event.Parse("*-*-* 06:00 Europe/Madrid", &error));
	CHECK(event.ZoneName() == "Europe/Madrid");
	CHECK(event.Parse("*-*-* 06:00", &error) && event.ZoneName().empty());
}


static void
test_calendar_next()
{
	TimeZone zone;
	CHECK(zone.Name() == "UTC");
	// Wednesday, 2026-05-13 10:20:30.5 UTC
	const int64_t reference = utc(2026, 5, 13, 10, 20, 30, 500000);

	// every shorthand
	CHECK_TIME(next_of("minutely", reference, zone),
		utc(2026, 5, 13, 10, 21));
	CHECK_TIME(next_of("hourly", reference, zone), utc(2026, 5, 13, 11));
	CHECK_TIME(next_of("daily", reference, zone), utc(2026, 5, 14));
	CHECK_TIME(next_of("weekly", reference, zone), utc(2026, 5, 18));
	CHECK_TIME(next_of("monthly", reference, zone), utc(2026, 6, 1));
	CHECK_TIME(next_of("quarterly", reference, zone), utc(2026, 7, 1));
	CHECK_TIME(next_of("semiannually", reference, zone), utc(2026, 7, 1));
	CHECK_TIME(next_of("yearly", reference, zone), utc(2027, 1, 1));
	CHECK_TIME(next_of("annually", reference, zone), utc(2027, 1, 1));
	CHECK_TIME(next_of("quarterly", utc(2026, 10, 1), zone),
		utc(2027, 1, 1));

	// strictly after
	CHECK_TIME(next_of("daily", utc(2026, 5, 14), zone), utc(2026, 5, 15));
	CHECK_TIME(next_of("daily", utc(2026, 5, 14) - 1, zone),
		utc(2026, 5, 14));

	// month ends with ~
	CHECK_TIME(next_of("*-*~1", utc(2026, 4, 15), zone), utc(2026, 4, 30));
	CHECK_TIME(next_of("*-*~7", utc(2026, 4, 15), zone), utc(2026, 4, 24));
	CHECK_TIME(next_of("*-*~1", utc(2026, 4, 30), zone), utc(2026, 5, 31));
	CHECK_TIME(next_of("*-02~1", utc(2027, 1, 1), zone), utc(2027, 2, 28));
	CHECK_TIME(next_of("*-02~1", utc(2027, 3, 1), zone), utc(2028, 2, 29));
	CHECK_TIME(next_of("*-*~1..3 12:00", utc(2026, 2, 1), zone),
		utc(2026, 2, 26, 12));

	// leap years
	CHECK_TIME(next_of("*-02-29", utc(2026, 1, 1), zone), utc(2028, 2, 29));
	CHECK_TIME(next_of("*-02-29", utc(2096, 3, 1), zone), utc(2104, 2, 29));
		// 2100 is no leap year
	CHECK_TIME(next_of("*-02-30", utc(2026, 1, 1), zone), -1);

	// weekday filters
	CHECK_TIME(next_of("Fri *-*-13", utc(2026, 1, 1), zone),
		utc(2026, 2, 13));
	CHECK_TIME(next_of("Fri *-*-13", utc(2026, 2, 13), zone),
		utc(2026, 3, 13));
	CHECK_TIME(next_of("Mon..Fri 09:00", utc(2026, 5, 16, 12), zone),
		utc(2026, 5, 18, 9));
	CHECK_TIME(next_of("Sat..Mon 12:00", utc(2026, 5, 12), zone),
		utc(2026, 5, 16, 12));
	CHECK_TIME(next_of("Sat..Mon 12:00", utc(2026, 5, 17, 12), zone),
		utc(2026, 5, 18, 12));
	CHECK_TIME(next_of("sunday", reference, zone), utc(2026, 5, 17));

	// repetitions
	CHECK_TIME(next_of("*:0/15", reference, zone), utc(2026, 5, 13, 10, 30));
	CHECK_TIME(next_of("*-*-1/10", reference, zone), utc(2026, 5, 21));
	CHECK_TIME(next_of("*-*-1/10", utc(2026, 5, 21), zone),
		utc(2026, 5, 31));
	CHECK_TIME(next_of("*-*-1/10", utc(2026, 5, 31), zone), utc(2026, 6, 1));
	CHECK_TIME(next_of("8..18/2:00", reference, zone), utc(2026, 5, 13, 12));
	CHECK_TIME(next_of("8..18/2:00", utc(2026, 5, 13, 18, 30), zone),
		utc(2026, 5, 14, 8));
	CHECK_TIME(next_of("*/5:00", utc(2026, 5, 13, 21), zone),
		utc(2026, 5, 14, 0));
	CHECK_TIME(next_of("2026/2-01-01", reference, zone), utc(2028, 1, 1));

	// ranges and lists
	CHECK_TIME(next_of("Mon..Fri 08..10:30", reference, zone),
		utc(2026, 5, 13, 10, 30));
	CHECK_TIME(next_of("Mon..Fri 08..10:30", utc(2026, 5, 13, 10, 30),
		zone), utc(2026, 5, 14, 8, 30));
	CHECK_TIME(next_of("*-1..3,6-1 6,18:00", reference, zone),
		utc(2026, 6, 1, 6));

	// fractions of seconds
	CHECK_TIME(next_of("*-*-* 00:00:00.5", reference, zone),
		utc(2026, 5, 14, 0, 0, 0, 500000));
	CHECK_TIME(next_of("*:*:0/0.25", reference, zone),
		utc(2026, 5, 13, 10, 20, 30, 750000));
	CHECK_TIME(next_of("*:*:10.5..12", reference, zone),
		utc(2026, 5, 13, 10, 21, 10, 500000));

	// two-digit years, events in the past
	CHECK_TIME(next_of("26-12-25", reference, zone), utc(2026, 12, 25));
	CHECK_TIME(next_of("26-12-25", utc(2027, 1, 1), zone), -1);
	CHECK_TIME(next_of("2001-01-01", reference, zone), -1);
}


/*!	TimeZone against libc's localtime_r() with TZ set, over instants
	from 1971 to 2099. Run while the test has one thread.
*/
static void
test_time_zones()
{
	static const char* const kZones[] = { "Europe/Madrid",
		"America/New_York", "Australia/Sydney", "Europe/Dublin",
		"Asia/Kolkata", "Pacific/Chatham", "America/Sao_Paulo",
		"Africa/Casablanca", "America/St_Johns", "UTC", NULL };
	const char* saved = getenv("TZ");
	std::string savedTZ = saved != NULL ? saved : "";

	for (int z = 0; kZones[z] != NULL; z++) {
		TimeZone zone;
		std::string error;
		bool loaded = zone.Load(kZones[z], "", &error);
		CHECK(loaded);
		if (!loaded) {
			fprintf(stderr, "  %s: %s\n", kZones[z], error.c_str());
			continue;
		}
		setenv("TZ", (std::string(":") + kZones[z]).c_str(), 1);
		tzset();
		int mismatches = 0;
		int roundTrips = 0;
		for (int64_t t = 31536000; t < 4102444800LL; t += 86400 * 3 + 3607) {
			time_t value = (time_t)t;
			struct tm local;
			localtime_r(&value, &local);
			if (zone.Offset(t) != local.tm_gmtoff) {
				if (mismatches++ < 3) {
					fprintf(stderr, "  %s at %lld: %d, libc %ld\n",
						kZones[z], (long long)t, zone.Offset(t),
						(long)local.tm_gmtoff);
				}
			}
			// local -> UTC gives this instant, or the earlier one of a
			// repeated local time
			int64_t back = zone.ToUtc(t + zone.Offset(t));
			if (back != t && !(back < t
					&& back + zone.Offset(back) == t + zone.Offset(t)))
				roundTrips++;
		}
		CHECK(mismatches == 0);
		CHECK(roundTrips == 0);
	}

	if (saved != NULL)
		setenv("TZ", savedTZ.c_str(), 1);
	else
		unsetenv("TZ");
	tzset();

	TimeZone zone;
	std::string error;
	CHECK(!zone.Load("Nowhere/Zone", "", &error));
	CHECK(!zone.Load("../etc/passwd", "", &error));
	CHECK(!zone.LoadData("not a zone file", &error));
}


static void
test_calendar_zones()
{
	TimeZone madrid;
	CHECK(madrid.Load("Europe/Madrid"));

	// UTC against a fixed zone: 12:00 is 10:00 UTC in summer (CEST),
	// 11:00 UTC in winter (CET)
	CHECK_TIME(next_in_its_zone("*-*-* 12:00 UTC", utc(2026, 5, 13)),
		utc(2026, 5, 13, 12));
	CHECK_TIME(next_in_its_zone("*-*-* 12:00 Europe/Madrid",
		utc(2026, 5, 13)), utc(2026, 5, 13, 10));
	CHECK_TIME(next_in_its_zone("*-*-* 12:00 Europe/Madrid",
		utc(2026, 1, 10)), utc(2026, 1, 10, 11));
	CHECK_TIME(next_in_its_zone("daily", utc(2026, 5, 13, 23),
		"/nonexistent-root"), utc(2026, 5, 14));
		// no /etc/localtime: local time is UTC

	// the local zone is the root's /etc/localtime
	std::string root = sRoot + "/zone-root";
	write_file("/zone-root/etc/.keep", "");
	make_link("/usr/share/zoneinfo/Europe/Madrid", "/zone-root/etc/localtime");
	CHECK_TIME(next_in_its_zone("*-*-* 12:00", utc(2026, 5, 13), root),
		utc(2026, 5, 13, 10));

	// DST forward (2026-03-29: 02:00 CET becomes 03:00 CEST at 01:00
	// UTC). 02:30 does not exist: it elapses when the hour is skipped.
	CHECK_TIME(next_of("*-*-* 02:30", utc(2026, 3, 28, 12), madrid),
		utc(2026, 3, 29, 1));
	CHECK_TIME(next_of("*-*-* 02:30", utc(2026, 3, 29, 1), madrid),
		utc(2026, 3, 30, 0, 30));
	CHECK_TIME(next_of("*-*-* 03:00", utc(2026, 3, 28, 12), madrid),
		utc(2026, 3, 29, 1));
	// every minute of the skipped hour elapses once, at the skip
	CHECK_TIME(next_of("minutely", utc(2026, 3, 29, 0, 59, 30), madrid),
		utc(2026, 3, 29, 1));
	CHECK_TIME(next_of("minutely", utc(2026, 3, 29, 1), madrid),
		utc(2026, 3, 29, 1, 1));
	CHECK_TIME(next_of("hourly", utc(2026, 3, 29, 0, 30), madrid),
		utc(2026, 3, 29, 1));
	CHECK_TIME(next_of("hourly", utc(2026, 3, 29, 1), madrid),
		utc(2026, 3, 29, 2));

	// DST backward (2026-10-25: 03:00 CEST becomes 02:00 CET at 01:00
	// UTC). 02:30 happens twice and elapses once, the first time.
	CHECK_TIME(next_of("*-*-* 02:30", utc(2026, 10, 24, 12), madrid),
		utc(2026, 10, 25, 0, 30));
	CHECK_TIME(next_of("*-*-* 02:30", utc(2026, 10, 25, 0, 30), madrid),
		utc(2026, 10, 26, 1, 30));
	// hourly: 02:00 CEST, then 03:00 CET two hours later
	CHECK_TIME(next_of("hourly", utc(2026, 10, 24, 23, 30), madrid),
		utc(2026, 10, 25, 0));
	CHECK_TIME(next_of("hourly", utc(2026, 10, 25, 0), madrid),
		utc(2026, 10, 25, 2));
	// started inside the repeated hour: its times have passed
	CHECK_TIME(next_of("*:15", utc(2026, 10, 25, 1, 5), madrid),
		utc(2026, 10, 25, 2, 15));
	CHECK_TIME(next_of("daily", utc(2026, 10, 24, 12), madrid),
		utc(2026, 10, 24, 22));
	CHECK_TIME(next_of("daily", utc(2026, 10, 24, 22), madrid),
		utc(2026, 10, 25, 23));

	bool skipped = false;
	CHECK(madrid.ToUtc(utc(2026, 3, 29, 2, 30) / kUs, &skipped)
		== utc(2026, 3, 29, 1) / kUs && skipped);
	CHECK(madrid.ToUtc(utc(2026, 10, 25, 2, 30) / kUs, &skipped)
		== utc(2026, 10, 25, 0, 30) / kUs && !skipped);

	// a southern zone: Sydney leaves DST on the first Sunday of April
	// (2026-04-05, 03:00 AEDT becomes 02:00 AEST at 16:00 UTC the day
	// before)
	TimeZone sydney;
	CHECK(sydney.Load("Australia/Sydney"));
	CHECK_TIME(next_of("*-*-* 02:30", utc(2026, 4, 4, 12), sydney),
		utc(2026, 4, 4, 15, 30));
	CHECK_TIME(next_of("*-*-* 02:30", utc(2026, 4, 4, 15, 30), sydney),
		utc(2026, 4, 5, 16, 30));
}


static void
timer_unit(Unit& unit, const std::string& name, const std::string& text)
{
	unit = Unit();
	unit.name = name;
	split_unit_name(name, unit.prefix, unit.instance, unit.type);
	unit.found = true;
	unit.specifiers.unitName = name;
	unit.file.ParseText(text);
}


static TimerClock
clock_at(int64_t realtime, int64_t boottime)
{
	TimerClock clock;
	clock.realtime = realtime;
	clock.boottime = boottime;
	return clock;
}


static void
test_timer_monotonic()
{
	const int64_t day = utc(2026, 5, 13);
	Unit unit;
	std::string error;
	std::vector<std::string> notes;

	timer_unit(unit, "t1.timer",
		"[Timer]\nOnActiveSec=10s\nOnBootSec=1min\nWakeSystem=yes\n");
	TimerUnit timer;
	CHECK(timer.Configure(unit, sRoot, &error, &notes));
	CHECK(timer.Service() == "t1.service");
	CHECK(timer.RemainAfterElapse());
	CHECK(notes.size() == 1
		&& notes[0].find("WakeSystem= is not applied") != std::string::npos);
	timer.Activate(clock_at(day, 5 * kUs));
	timer.Update(clock_at(day, 5 * kUs));
	CHECK(timer.NextMonotonic() == 15 * kUs);
	CHECK(timer.NextRealtime() == -1);
	CHECK(timer.NextElapse(clock_at(day, 5 * kUs)) == day + 10 * kUs);
	CHECK(!timer.Due(clock_at(day, 15 * kUs - 1)));
	CHECK(timer.Due(clock_at(day, 15 * kUs)));
	CHECK(timer.Trigger(clock_at(day, 15 * kUs)));
	timer.Update(clock_at(day, 15 * kUs));
	CHECK(timer.NextMonotonic() == 60 * kUs);
	CHECK(timer.Trigger(clock_at(day, 60 * kUs)));
	timer.Update(clock_at(day, 60 * kUs));
	CHECK(timer.NextMonotonic() == -1 && !timer.HasFurtherElapse());
	CHECK(!timer.Due(clock_at(day, 3600 * kUs)));

	// a timer started after OnBootSec= passed elapses at once
	TimerUnit late;
	timer_unit(unit, "late.timer", "[Timer]\nOnBootSec=1min\n");
	CHECK(late.Configure(unit, sRoot, &error));
	late.Activate(clock_at(day, 120 * kUs));
	late.Update(clock_at(day, 120 * kUs));
	CHECK(late.Due(clock_at(day, 120 * kUs)));

	// OnUnitActiveSec=: from the service's last start
	TimerUnit active;
	timer_unit(unit, "a.timer", "[Timer]\nOnUnitActiveSec=1h\n"
		"RemainAfterElapse=no\nUnit=other.service\n");
	unit.triggers = "other.service";
	CHECK(active.Configure(unit, sRoot, &error));
	CHECK(active.Service() == "other.service");
	CHECK(!active.RemainAfterElapse());
	active.Activate(clock_at(day, 10 * kUs));
	active.Update(clock_at(day, 10 * kUs));
	CHECK(active.NextMonotonic() == -1 && active.HasFurtherElapse());
	active.ServiceStarted(100 * kUs);
	active.Update(clock_at(day, 100 * kUs));
	CHECK(active.NextMonotonic() == 3700 * kUs);
	CHECK(active.Trigger(clock_at(day, 3700 * kUs)));
	active.Update(clock_at(day, 3700 * kUs));
	CHECK(active.NextMonotonic() == -1);
		// until the service starts again
	active.ServiceStarted(3701 * kUs);
	active.Update(clock_at(day, 3701 * kUs));
	CHECK(active.NextMonotonic() == 7301 * kUs);

	// OnUnitInactiveSec=: from the service's last stop
	TimerUnit inactive;
	timer_unit(unit, "i.timer", "[Timer]\nOnUnitInactiveSec=30s\n");
	CHECK(inactive.Configure(unit, sRoot, &error));
	inactive.Activate(clock_at(day, 10 * kUs));
	inactive.ServiceStopped(50 * kUs);
	inactive.Update(clock_at(day, 50 * kUs));
	CHECK(inactive.NextMonotonic() == 80 * kUs);

	// OnStartupSec=, and an empty value resets a list
	TimerUnit startup;
	timer_unit(unit, "s.timer", "[Timer]\nOnStartupSec=20s\n"
		"OnBootSec=1min\nOnBootSec=\nOnBootSec=2min\n");
	CHECK(startup.Configure(unit, sRoot, &error));
	startup.SetStartup(3 * kUs);
	startup.Activate(clock_at(day, 4 * kUs));
	startup.Update(clock_at(day, 4 * kUs));
	CHECK(startup.NextMonotonic() == 23 * kUs);
	CHECK(startup.Trigger(clock_at(day, 23 * kUs)));
	startup.Update(clock_at(day, 23 * kUs));
	CHECK(startup.NextMonotonic() == 120 * kUs);

	// a stopped timer is disarmed
	startup.Deactivate();
	startup.Update(clock_at(day, 200 * kUs));
	CHECK(!startup.Due(clock_at(day, 200 * kUs)));
	CHECK(startup.NextElapse(clock_at(day, 200 * kUs)) == -1);

	// invalid values fail the timer, with the expression in the reason
	TimerUnit invalid;
	timer_unit(unit, "bad.timer", "[Timer]\nOnCalendar=*-13-01\n");
	CHECK(!invalid.Configure(unit, sRoot, &error));
	CHECK(error.find("'*-13-01'") != std::string::npos);
	timer_unit(unit, "bad.timer", "[Timer]\nOnBootSec=soon\n");
	CHECK(!invalid.Configure(unit, sRoot, &error));
	CHECK(error.find("OnBootSec") != std::string::npos);

	// the default service of a template instance
	timer_unit(unit, "job@x.timer", "[Timer]\nOnBootSec=1s\n");
	CHECK(invalid.Configure(unit, sRoot, &error));
	CHECK(invalid.Service() == "job@x.service");
}


static void
test_timer_calendar()
{
	Unit unit;
	std::string error;
	timer_unit(unit, "c.timer", "[Timer]\nOnCalendar=*-*-* 12:00 UTC\n"
		"OnCalendar=*-*-* 18:00 UTC\nAccuracySec=1s\n");
	TimerUnit timer;
	CHECK(timer.Configure(unit, sRoot, &error));
	int64_t now = utc(2026, 5, 13, 10, 20, 30, 500000);
	timer.Activate(clock_at(now, kUs));
	timer.Update(clock_at(now, kUs));
	CHECK_TIME(timer.NextRealtime(), utc(2026, 5, 13, 12));
	CHECK(!timer.Due(clock_at(utc(2026, 5, 13, 11, 59, 59), 2 * kUs)));
	CHECK(timer.Due(clock_at(utc(2026, 5, 13, 12), 3 * kUs)));
	CHECK(timer.Trigger(clock_at(utc(2026, 5, 13, 12), 3 * kUs)));
	timer.Update(clock_at(utc(2026, 5, 13, 12), 3 * kUs));
	CHECK_TIME(timer.NextRealtime(), utc(2026, 5, 13, 18));
	CHECK_TIME(timer.NextElapse(clock_at(utc(2026, 5, 13, 12), 3 * kUs)),
		utc(2026, 5, 13, 18));

	// the wall clock goes back a day: the next elapse follows it
	timer.ClockChanged(clock_at(utc(2026, 5, 12, 12), 4 * kUs));
	timer.Update(clock_at(utc(2026, 5, 12, 12), 4 * kUs));
	CHECK_TIME(timer.NextRealtime(), utc(2026, 5, 12, 18));

	// an expression with no future event gives no elapse from it
	timer_unit(unit, "old.timer", "[Timer]\nOnCalendar=2001-01-01\n");
	TimerUnit old;
	CHECK(old.Configure(unit, sRoot, &error));
	old.Activate(clock_at(now, kUs));
	old.Update(clock_at(now, kUs));
	CHECK(old.NextRealtime() == -1 && !old.HasFurtherElapse());
}


static void
test_timer_persistent()
{
	std::string root = sRoot + "/timer-root";
	mkdir(root.c_str(), 0755);
	Unit unit;
	std::string error;
	timer_unit(unit, "backup.timer",
		"[Timer]\nOnCalendar=*-*-* 12:00 UTC\nPersistent=yes\n");

	TimerUnit first;
	CHECK(first.Configure(unit, root, &error));
	CHECK(first.StampPath()
		== root + "/var/lib/launch_daemon/timers/backup.timer");
	// no stamp yet: nothing was missed
	first.Activate(clock_at(utc(2026, 5, 1, 13), kUs));
	first.Update(clock_at(utc(2026, 5, 1, 13), kUs));
	CHECK(!first.Due(clock_at(utc(2026, 5, 1, 13), kUs)));
	CHECK_TIME(first.NextRealtime(), utc(2026, 5, 2, 12));
	CHECK(first.Trigger(clock_at(utc(2026, 5, 2, 12), 2 * kUs)));
	CHECK(access(first.StampPath().c_str(), F_OK) == 0);

	// "rebooted" two days later: the event of the 3rd was missed and
	// elapses at once, once
	TimerUnit second;
	CHECK(second.Configure(unit, root, &error));
	second.Activate(clock_at(utc(2026, 5, 4, 8), kUs));
	second.Update(clock_at(utc(2026, 5, 4, 8), kUs));
	CHECK(second.LastTrigger() == utc(2026, 5, 2, 12));
	CHECK(second.Due(clock_at(utc(2026, 5, 4, 8), kUs)));
	CHECK(second.NextElapse(clock_at(utc(2026, 5, 4, 8), kUs))
		== utc(2026, 5, 4, 8));
	CHECK(second.Trigger(clock_at(utc(2026, 5, 4, 8), kUs)));
	second.Update(clock_at(utc(2026, 5, 4, 8), kUs));
	CHECK(!second.Due(clock_at(utc(2026, 5, 4, 8, 0, 1), 2 * kUs)));
	CHECK_TIME(second.NextRealtime(), utc(2026, 5, 4, 12));

	// started before the next event: nothing missed
	TimerUnit third;
	CHECK(third.Configure(unit, root, &error));
	third.Activate(clock_at(utc(2026, 5, 4, 9), kUs));
	third.Update(clock_at(utc(2026, 5, 4, 9), kUs));
	CHECK(!third.Due(clock_at(utc(2026, 5, 4, 9), kUs)));

	// without Persistent= the stamp is not looked at
	timer_unit(unit, "backup.timer", "[Timer]\nOnCalendar=*-*-* 12:00 UTC\n");
	TimerUnit plain;
	CHECK(plain.Configure(unit, root, &error));
	plain.Activate(clock_at(utc(2026, 5, 9, 8), kUs));
	plain.Update(clock_at(utc(2026, 5, 9, 8), kUs));
	CHECK(!plain.Due(clock_at(utc(2026, 5, 9, 8), kUs)));
}


static void
test_timer_random_delay()
{
	std::string root = sRoot + "/timer-root";
	write_file("/timer-root/etc/machine-id",
		"0123456789abcdef0123456789abcdef\n");
	std::string otherRoot = sRoot + "/timer-root2";
	write_file("/timer-root2/etc/machine-id",
		"fedcba9876543210fedcba9876543210\n");
	const int64_t hour = 3600 * kUs;
	Unit unit;
	std::string error;

	timer_unit(unit, "r.timer",
		"[Timer]\nOnBootSec=1min\nRandomizedDelaySec=1h\n");
	TimerUnit random;
	CHECK(random.Configure(unit, root, &error));
	std::set<int64_t> values;
	bool inRange = true;
	for (int i = 0; i < 200; i++) {
		int64_t delay = random.RandomDelay();
		inRange = inRange && delay >= 0 && delay < hour;
		values.insert(delay);
	}
	CHECK(inRange);
	CHECK(values.size() > 100);

	timer_unit(unit, "r.timer", "[Timer]\nOnBootSec=1min\n"
		"RandomizedDelaySec=1h\nFixedRandomDelay=yes\n");
	TimerUnit fixed, again, elsewhere;
	CHECK(fixed.Configure(unit, root, &error));
	CHECK(again.Configure(unit, root, &error));
	CHECK(elsewhere.Configure(unit, otherRoot, &error));
	int64_t delay = fixed.RandomDelay();
	CHECK(delay >= 0 && delay < hour);
	CHECK(fixed.RandomDelay() == delay && again.RandomDelay() == delay);
	CHECK(elsewhere.RandomDelay() != delay);
	CHECK((int64_t)(stable_hash("0123456789abcdef0123456789abcdef\nr.timer")
		% (uint64_t)hour) == delay);
	CHECK(stable_hash("a") != stable_hash("b"));

	// the delay is added to the elapse
	fixed.Activate(clock_at(utc(2026, 5, 1), kUs));
	fixed.Update(clock_at(utc(2026, 5, 1), kUs));
	CHECK(fixed.NextMonotonic() == 60 * kUs + delay);

	// other names get other delays
	std::set<int64_t> names;
	for (int i = 0; i < 8; i++) {
		char name[32];
		snprintf(name, sizeof(name), "n%d.timer", i);
		timer_unit(unit, name, "[Timer]\nRandomizedDelaySec=1h\n"
			"FixedRandomDelay=yes\n");
		TimerUnit named;
		CHECK(named.Configure(unit, root, &error));
		int64_t value = named.RandomDelay();
		CHECK(value >= 0 && value < hour);
		names.insert(value);
	}
	CHECK(names.size() == 8);
}


static void
test_timer_limit()
{
	Unit unit;
	std::string error;
	timer_unit(unit, "l.timer", "[Timer]\nOnBootSec=1s\n"
		"TriggerLimitIntervalSec=2s\nTriggerLimitBurst=3\n");
	TimerUnit limited;
	CHECK(limited.Configure(unit, sRoot, &error));
	int64_t day = utc(2026, 5, 1);
	CHECK(limited.Trigger(clock_at(day, 1000000)));
	CHECK(limited.Trigger(clock_at(day, 1100000)));
	CHECK(limited.Trigger(clock_at(day, 1200000)));
	CHECK(!limited.Trigger(clock_at(day, 1300000)));

	TimerUnit spaced;
	CHECK(spaced.Configure(unit, sRoot, &error));
	bool all = true;
	for (int i = 0; i < 10; i++)
		all = spaced.Trigger(clock_at(day, (int64_t)i * 1500000)) && all;
	CHECK(all);

	// default: 200 within 2 s
	timer_unit(unit, "d.timer", "[Timer]\nOnBootSec=1s\n");
	TimerUnit defaults;
	CHECK(defaults.Configure(unit, sRoot, &error));
	all = true;
	for (int i = 0; i < 200; i++)
		all = defaults.Trigger(clock_at(day, i * 1000)) && all;
	CHECK(all);
	CHECK(!defaults.Trigger(clock_at(day, 200 * 1000)));

	timer_unit(unit, "e.timer", "[Timer]\nTriggerLimitBurst=many\n");
	CHECK(!defaults.Configure(unit, sRoot, &error));
}


static void
test_timer_loader()
{
	const std::string lib = "/timers-tree/usr/lib/systemd/system/";
	const std::string etc = "/timers-tree/etc/systemd/system/";
	write_file(lib + "sysinit.target", "[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "timers.target", "[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "multi-user.target",
		"[Unit]\nWants=timers.target sysinit.target pulled.timer\n");
	write_file(lib + "pulled.timer", "[Timer]\nOnBootSec=1h\n");
	write_file(lib + "backup.timer", "[Timer]\nOnCalendar=daily\n");
	write_file(lib + "backup.service",
		"[Service]\nType=oneshot\nExecStart=/bin/true\n");
	make_link(lib + "backup.timer", etc + "timers.target.wants/backup.timer");
	write_file(lib + "other.timer",
		"[Timer]\nOnBootSec=5min\nUnit=special-%p.service\n");
	make_link(lib + "other.timer", etc + "timers.target.wants/other.timer");
	write_file(lib + "job@.timer", "[Timer]\nOnBootSec=1h\n");
	write_file(lib + "plain.timer",
		"[Unit]\nDefaultDependencies=no\n[Timer]\nOnBootSec=1h\n");

	UnitLoader loader(sRoot + "/timers-tree");
	Unit* backup = loader.Load("backup.timer");
	CHECK(backup != NULL && backup->IsTimer() && backup->Startable());
	CHECK(backup->triggers == "backup.service");
	CHECK(has(backup->before, "timers.target"));
	CHECK(has(backup->after, "sysinit.target"));
	CHECK(has(backup->conflicts, "shutdown.target"));
	CHECK(!has(backup->requirements, "sysinit.target"));

	Unit* other = loader.Load("other.timer");
	CHECK(other != NULL && other->triggers == "special-other.service");
	Unit* job = loader.Load("job@nightly.timer");
	CHECK(job != NULL && job->found && job->triggers == "job@nightly.service");
	Unit* plain = loader.Load("plain.timer");
	CHECK(plain != NULL && !has(plain->before, "timers.target")
		&& !has(plain->after, "sysinit.target"));

	std::vector<Unit*> transaction = loader.Transaction("multi-user.target");
	std::set<std::string> names;
	for (size_t i = 0; i < transaction.size(); i++)
		names.insert(transaction[i]->name);
	CHECK(has(names, "backup.timer") && has(names, "other.timer"));
	CHECK(!has(names, "backup.service"));
		// started by the timer, not at boot
	Unit* timers = loader.Find("timers.target");
	CHECK(timers != NULL && has(timers->wants, "backup.timer"));
	CHECK(timers != NULL && has(timers->wants, "pulled.timer"));
		// wanted by timers.target as a default dependency
	std::map<std::string, std::set<std::string> > order
		= loader.Ordering(transaction);
	CHECK(has(order["timers.target"], "backup.timer"));
	CHECK(has(order["timers.target"], "pulled.timer"));
	CHECK(has(order["backup.timer"], "sysinit.target"));

	TimerUnit timer;
	std::string error;
	CHECK(timer.Configure(*backup, "", &error));
	CHECK(timer.Service() == "backup.service");
	CHECK(timer.Configure(*other, "", &error));
	CHECK(timer.Service() == "special-other.service");
}


/*!	A timer elapsing on the real clocks starts a service, as the
	launch_daemon's monitor thread does: OnActiveSec= of 200 ms, then the
	service's ExecStart=.
*/
static void
test_timer_starts_service()
{
	std::string out = sRoot + "/timer-out";
	Unit unit;
	std::string error;
	timer_unit(unit, "touch.timer", "[Timer]\nOnActiveSec=200ms\n"
		"AccuracySec=1us\n");
	TimerUnit timer;
	CHECK(timer.Configure(unit, sRoot, &error));
	CHECK(timer.Service() == "touch.service");

	Unit service;
	service.name = "touch.service";
	service.type = "service";
	service.found = true;
	service.file.ParseText("[Service]\nType=oneshot\n"
		"ExecStart=/bin/sh -c 'echo started > " + out + "'\n");

	TimerClock start = TimerClock::Now();
	timer.Activate(start);
	timer.Update(start);
	CHECK(!timer.Due(start));
	TimerClock now = start;
	while (!timer.Due(now) && now.boottime - start.boottime < 3000000) {
		usleep(5000);
		now = TimerClock::Now();
		timer.Update(now);
	}
	CHECK(timer.Due(now));
	CHECK(now.boottime - start.boottime >= 200000);
	CHECK(now.boottime - start.boottime < 1000000);
	CHECK(timer.Trigger(now));
	timer.Update(now);
	CHECK(!timer.HasFurtherElapse());

	UserInfo user;
	CHECK(resolve_user(service, user, &error));
	std::map<std::string, std::string> extra;
	std::map<std::string, std::string> environment = unit_environment(
		service, user, extra, sRoot);
	std::vector<std::string> lines = service.file.Values("Service",
		"ExecStart");
	CHECK(lines.size() == 1);
	ExecCommand command;
	ExecRequest request;
	CHECK(parse_exec_line(lines[0], command, &error));
	CHECK(prepare_exec(service, command, user, environment,
		sRoot + "/touch.service.log", "", request, &error));
	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, &error);
	CHECK(pid > 0);
	if (pid <= 0)
		fprintf(stderr, "  spawn: %s\n", error.c_str());
	int exitCode = -1, exitSignal = 0;
	if (pid > 0)
		CHECK(wait_child(pidfd, pid, 5000000, exitCode, exitSignal));
	CHECK(exitCode == 0 && exitSignal == 0);
	if (pidfd >= 0)
		close(pidfd);
	CHECK(read_file(out) == "started\n");
}


// #pragma mark - sockets


static int
free_port(int family)
{
	int fd = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_storage storage;
	memset(&storage, 0, sizeof(storage));
	socklen_t length;
	if (family == AF_INET) {
		struct sockaddr_in* in = (struct sockaddr_in*)&storage;
		in->sin_family = AF_INET;
		in->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		length = sizeof(*in);
	} else {
		struct sockaddr_in6* in6 = (struct sockaddr_in6*)&storage;
		in6->sin6_family = AF_INET6;
		in6->sin6_addr = in6addr_loopback;
		length = sizeof(*in6);
	}
	int port = -1;
	if (bind(fd, (struct sockaddr*)&storage, length) == 0
		&& getsockname(fd, (struct sockaddr*)&storage, &length) == 0) {
		port = ntohs(family == AF_INET
			? ((struct sockaddr_in*)&storage)->sin_port
			: ((struct sockaddr_in6*)&storage)->sin6_port);
	}
	close(fd);
	return port;
}


static bool
ipv6_available()
{
	return free_port(AF_INET6) > 0;
}


static std::string
number(int value)
{
	char text[16];
	snprintf(text, sizeof(text), "%d", value);
	return text;
}


static int
socket_option(int fd, int level, int name)
{
	int value = -1;
	socklen_t length = sizeof(value);
	if (getsockopt(fd, level, name, &value, &length) != 0)
		return -1;
	return value;
}


static int
connect_unix(const std::string& path, bool abstract = false)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	socklen_t length;
	if (abstract) {
		memcpy(address.sun_path + 1, path.c_str(), path.size());
		length = offsetof(struct sockaddr_un, sun_path) + 1 + path.size();
	} else {
		snprintf(address.sun_path, sizeof(address.sun_path), "%s",
			path.c_str());
		length = sizeof(address);
	}
	if (connect(fd, (struct sockaddr*)&address, length) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


static int
connect_inet(int port, int* localPort = NULL)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons(port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		close(fd);
		return -1;
	}
	if (localPort != NULL) {
		socklen_t length = sizeof(address);
		getsockname(fd, (struct sockaddr*)&address, &length);
		*localPort = ntohs(address.sin_port);
	}
	return fd;
}


static std::string
read_line(int fd, int timeoutMs = 5000)
{
	std::string line;
	while (true) {
		struct pollfd pfd = { fd, POLLIN, 0 };
		if (poll(&pfd, 1, timeoutMs) <= 0)
			return line + "<timeout>";
		char c;
		ssize_t bytes = read(fd, &c, 1);
		if (bytes <= 0)
			return line + (bytes == 0 ? "<eof>" : "<error>");
		if (c == '\n')
			return line;
		line += c;
	}
}


static bool
readable(int fd, int timeoutMs)
{
	struct pollfd pfd = { fd, POLLIN, 0 };
	return poll(&pfd, 1, timeoutMs) > 0 && (pfd.revents & POLLIN) != 0;
}


/*!	Runs \a arguments as the service's main process with \a fds passed
	(and \a extra in its environment), as UnitManager::_StartService()
	does. Returns the pid; \a _pidfd gets its pidfd.
*/
static pid_t
spawn_activated(const std::vector<std::string>& arguments,
	const std::vector<int>& fds, const std::vector<std::string>& names,
	const std::map<std::string, std::string>& extra, int* _pidfd,
	const std::string& output = "", std::string* _error = NULL)
{
	Unit service;
	service.name = "activated.service";
	service.type = "service";
	service.found = true;
	service.file.ParseText("[Service]\nEnvironment=LISTEN_FDS=99 KEPT=1\n"
		"StandardOutput=file:" + (output.empty()
			? sRoot + "/activated.log" : output) + "\n");
	UserInfo user;
	std::string error;
	resolve_user(service, user, &error);
	std::map<std::string, std::string> environment = unit_environment(
		service, user, extra, sRoot);
	ExecCommand command;
	command.arguments = arguments;
	command.noExpansion = true;
	ExecRequest request;
	if (!prepare_exec(service, command, user, environment, "", "", request,
			&error)) {
		if (_error != NULL)
			*_error = error;
		return -1;
	}
	pass_descriptors(request, fds, names);
	pid_t pid = spawn_process(request, _pidfd, &error);
	if (_error != NULL)
		*_error = error;
	return pid;
}


static int
wait_exit(pid_t pid, int pidfd)
{
	int exitCode = -1, exitSignal = 0;
	if (pid <= 0)
		return -1;
	if (!wait_child(pidfd, pid, 10000000, exitCode, exitSignal)) {
		kill(pid, SIGKILL);
		wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
		exitCode = -2;
	}
	if (pidfd >= 0)
		close(pidfd);
	return exitSignal != 0 ? 128 + exitSignal : exitCode;
}


/*!	The service side, run by spawn_activated() through sSelf:
	"listen": accepts one connection on descriptor 3 and answers;
	"connection": descriptor 3 is the connection (Accept=yes).
	Exit status 0 when LISTEN_PID, LISTEN_FDS and descriptor 3 are right.
*/
static int
socket_helper(const char* mode)
{
	const char* pid = getenv("LISTEN_PID");
	const char* fds = getenv("LISTEN_FDS");
	if (pid == NULL || atoi(pid) != (int)getpid())
		return 10;
	if (fds == NULL || strcmp(fds, "1") != 0)
		return 11;
	int type = socket_option(3, SOL_SOCKET, SO_TYPE);
	if (type != SOCK_STREAM)
		return 12;
	if ((fcntl(3, F_GETFD) & FD_CLOEXEC) != 0)
		return 13;
	if (fcntl(4, F_GETFD) >= 0)
		return 14;
	if (strcmp(mode, "listen") == 0) {
		if (socket_option(3, SOL_SOCKET, SO_ACCEPTCONN) != 1)
			return 15;
		int connection = accept(3, NULL, NULL);
		if (connection < 0)
			return 16;
		const char* text = "accepted\n";
		if (write(connection, text, strlen(text)) < 0)
			return 17;
		close(connection);
		return 0;
	}
	struct sockaddr_storage peer;
	socklen_t length = sizeof(peer);
	if (getpeername(3, (struct sockaddr*)&peer, &length) != 0)
		return 18;
	const char* address = getenv("REMOTE_ADDR");
	const char* port = getenv("REMOTE_PORT");
	std::string text = std::string("instance ") + (address ? address : "-")
		+ " " + (port ? port : "-") + " " + getenv("LISTEN_FDNAMES") + "\n";
	if (write(3, text.c_str(), text.size()) < 0)
		return 19;
	return 0;
}


static void
test_socket_parse()
{
	ListenAddress address;
	std::string error;
	CHECK(parse_listen_address(ListenAddress::STREAM, "/run/foo.sock",
		address, &error));
	CHECK(address.form == ListenAddress::UNIX_PATH
		&& address.path == "/run/foo.sock" && address.IsUnix());
	CHECK(parse_listen_address(ListenAddress::STREAM, "@foo", address,
		&error));
	CHECK(address.form == ListenAddress::ABSTRACT && address.path == "foo");
	CHECK(parse_listen_address(ListenAddress::STREAM, "80", address, &error));
	CHECK(address.form == ListenAddress::PORT && address.port == 80
		&& address.IsIP());
	CHECK(parse_listen_address(ListenAddress::STREAM, "127.0.0.1:8080",
		address, &error));
	CHECK(address.form == ListenAddress::IPV4 && address.port == 8080
		&& address.address == "127.0.0.1");
	CHECK(parse_listen_address(ListenAddress::STREAM, "[::1]:443", address,
		&error));
	CHECK(address.form == ListenAddress::IPV6 && address.port == 443
		&& address.address == "::1" && address.interface.empty());
	CHECK(parse_listen_address(ListenAddress::STREAM, "[fe80::1%eth0]:22",
		address, &error));
	CHECK(address.form == ListenAddress::IPV6 && address.address == "fe80::1"
		&& address.interface == "eth0" && address.port == 22);
	CHECK(parse_listen_address(ListenAddress::STREAM, "[::]:65535", address,
		&error));
	CHECK(address.port == 65535);
	CHECK(parse_listen_address(ListenAddress::DATAGRAM, "514", address,
		&error));
	CHECK(address.kind == ListenAddress::DATAGRAM
		&& address.form == ListenAddress::PORT);
	CHECK(parse_listen_address(ListenAddress::DATAGRAM, "0.0.0.0:53",
		address, &error));
	CHECK(parse_listen_address(ListenAddress::SEQPACKET, "/run/seq", address,
		&error));
	CHECK(address.kind == ListenAddress::SEQPACKET);
	CHECK(parse_listen_address(ListenAddress::SEQPACKET, "@seq", address,
		&error));
	CHECK(parse_listen_address(ListenAddress::FIFO, "/run/fifo", address,
		&error));
	CHECK(address.form == ListenAddress::FIFO_PATH);

	struct Invalid {
		ListenAddress::Kind	kind;
		const char*			text;
		const char*			error;
	};
	static const Invalid kInvalid[] = {
		{ ListenAddress::STREAM, "", "empty address" },
		{ ListenAddress::STREAM, "relative/path", "invalid address" },
		{ ListenAddress::STREAM, "0", "invalid address '0'" },
		{ ListenAddress::STREAM, "65536", "invalid address" },
		{ ListenAddress::STREAM, "http", "invalid address" },
		{ ListenAddress::STREAM, "1.2.3:80", "not an IPv4 address" },
		{ ListenAddress::STREAM, "300.1.1.1:80", "not an IPv4 address" },
		{ ListenAddress::STREAM, "localhost:80", "not an IPv4 address" },
		{ ListenAddress::STREAM, "127.0.0.1:", "bad port" },
		{ ListenAddress::STREAM, "127.0.0.1:x", "bad port" },
		{ ListenAddress::STREAM, "::1:80", "needs [brackets]" },
		{ ListenAddress::STREAM, "[::1]", "invalid address" },
		{ ListenAddress::STREAM, "[::1]80", "invalid address" },
		{ ListenAddress::STREAM, "[::1]:0", "bad port" },
		{ ListenAddress::STREAM, "[nothere]:80", "not an IPv6 address" },
		{ ListenAddress::STREAM, "[127.0.0.1]:80", "not an IPv6 address" },
		{ ListenAddress::STREAM, "[::1%]:80", "bad interface" },
		{ ListenAddress::STREAM, "@", "bad abstract socket name" },
		{ ListenAddress::SEQPACKET, "80", "Unix only" },
		{ ListenAddress::SEQPACKET, "127.0.0.1:80", "Unix only" },
		{ ListenAddress::FIFO, "fifo", "absolute path" },
		{ ListenAddress::FIFO, "@fifo", "absolute path" },
	};
	for (size_t i = 0; i < sizeof(kInvalid) / sizeof(kInvalid[0]); i++) {
		error.clear();
		bool parsed = parse_listen_address(kInvalid[i].kind, kInvalid[i].text,
			address, &error);
		CHECK(!parsed);
		CHECK(error.find(kInvalid[i].error) != std::string::npos);
		if (parsed || error.find(kInvalid[i].error) == std::string::npos) {
			fprintf(stderr, "  '%s': '%s'\n", kInvalid[i].text,
				error.c_str());
		}
	}
	std::string longPath = "/" + std::string(107, 'x');
	CHECK(!parse_listen_address(ListenAddress::STREAM, longPath, address,
		&error) && error.find("too long") != std::string::npos);
	CHECK(parse_listen_address(ListenAddress::STREAM, longPath.substr(0, 107),
		address, &error));
}


static void
test_socket_configure()
{
	Unit unit;
	std::string error;
	std::vector<std::string> notes;

	// defaults; Listen*= lines keep their order across the keys, and an
	// empty value resets that key
	timer_unit(unit, "web.socket", "[Socket]\n"
		"ListenStream=/run/a.sock\n"
		"ListenDatagram=/run/b.sock\n"
		"ListenStream=\n"
		"ListenFIFO=/run/c.fifo\n"
		"ListenStream=127.0.0.1:81\n"
		"ListenSequentialPacket=@d\n");
	SocketUnit socket;
	CHECK(socket.Configure(unit, &error, &notes));
	CHECK(socket.Service() == "web.service");
	CHECK(!socket.Accept());
	CHECK(socket.MaxConnections() == 64);
	CHECK(socket.DescriptorName() == "web.socket");
	const std::vector<ListenAddress>& addresses = socket.Addresses();
	CHECK(addresses.size() == 4);
	if (addresses.size() == 4) {
		CHECK(addresses[0].text == "/run/b.sock"
			&& addresses[0].kind == ListenAddress::DATAGRAM);
		CHECK(addresses[1].text == "/run/c.fifo"
			&& addresses[1].kind == ListenAddress::FIFO);
		CHECK(addresses[2].text == "127.0.0.1:81"
			&& addresses[2].kind == ListenAddress::STREAM);
		CHECK(addresses[3].text == "@d"
			&& addresses[3].kind == ListenAddress::SEQPACKET);
	}

	timer_unit(unit, "web.socket", "[Socket]\nListenStream=80\n"
		"Service=other.service\nFileDescriptorName=http\n"
		"MaxConnections=5\n");
	CHECK(socket.Configure(unit, &error));
	CHECK(socket.Service() == "other.service");
	CHECK(socket.DescriptorName() == "http");
	CHECK(socket.MaxConnections() == 5);

	// Service= with a specifier, an instance's default
	timer_unit(unit, "web.socket", "[Socket]\nListenStream=80\n"
		"Service=%p-main.service\n");
	unit.specifiers.prefix = "web";
	CHECK(socket.Configure(unit, &error) && socket.Service()
		== "web-main.service");
	timer_unit(unit, "getty@tty3.socket", "[Socket]\nListenStream=@x\n");
	CHECK(socket.Configure(unit, &error) && socket.Service()
		== "getty@tty3.service");

	// Accept=yes: the template
	timer_unit(unit, "echo.socket", "[Socket]\nListenStream=7\nAccept=yes\n");
	CHECK(socket.Configure(unit, &error));
	CHECK(socket.Accept() && socket.Service() == "echo@.service");

	struct Invalid {
		const char*	text;
		const char*	error;
	};
	static const Invalid kInvalid[] = {
		{ "[Socket]\nAccept=yes\n", "no Listen*= address" },
		{ "[Socket]\nListenStream=80\nAccept=maybe\n", "invalid Accept=" },
		{ "[Socket]\nListenStream=nowhere\n", "ListenStream=: invalid address" },
		{ "[Socket]\nListenFIFO=x\n", "ListenFIFO=:" },
		{ "[Socket]\nListenStream=80\nAccept=yes\nService=x.service\n",
			"Service= is not allowed with Accept=yes" },
		{ "[Socket]\nListenDatagram=80\nAccept=yes\n",
			"Accept=yes needs stream or sequential packet sockets" },
		{ "[Socket]\nListenFIFO=/run/f\nAccept=yes\n", "Accept=yes needs" },
		{ "[Socket]\nListenStream=80\nMaxConnections=0\n",
			"invalid MaxConnections=" },
		{ "[Socket]\nListenStream=80\nBacklog=-1\n", "invalid Backlog=" },
		{ "[Socket]\nListenStream=/run/s\nSocketMode=0999\n",
			"invalid SocketMode=" },
		{ "[Socket]\nListenStream=/run/s\nDirectoryMode=rwx\n",
			"invalid DirectoryMode=" },
		{ "[Socket]\nListenStream=/run/s\nSocketUser=no-such-user-xyz\n",
			"SocketUser=: unknown user" },
		{ "[Socket]\nListenStream=/run/s\nSocketGroup=no-such-group-xyz\n",
			"SocketGroup=: unknown group" },
		{ "[Socket]\nListenStream=/run/s\nSymlinks=relative\n",
			"Symlinks=: not an absolute path" },
		{ "[Socket]\nListenStream=80\nBindIPv6Only=sometimes\n",
			"invalid BindIPv6Only=" },
		{ "[Socket]\nListenStream=80\nBindIPv6Only=ipv4-only\n",
			"invalid BindIPv6Only=" },
		{ "[Socket]\nListenStream=80\nBindIPv6Only=yes please\n",
			"invalid BindIPv6Only=" },
		{ "[Socket]\nListenStream=80\nBindToDevice=averyveryverylongname\n",
			"invalid BindToDevice=" },
		{ "[Socket]\nListenStream=80\nKeepAlive=perhaps\n",
			"invalid KeepAlive=" },
		{ "[Socket]\nListenStream=80\nReceiveBuffer=lots\n",
			"invalid ReceiveBuffer=" },
		{ "[Socket]\nListenStream=80\nSendBuffer=4T\n", "invalid SendBuffer=" },
		{ "[Socket]\nListenStream=80\nMark=-3\n", "invalid Mark=" },
		{ "[Socket]\nListenStream=80\nIPTOS=fast\n", "invalid IPTOS=" },
		{ "[Socket]\nListenStream=80\nIPTTL=0\n", "invalid IPTTL=" },
		{ "[Socket]\nListenStream=80\nIPTTL=256\n", "invalid IPTTL=" },
		{ "[Socket]\nListenStream=80\nPriority=high\n", "invalid Priority=" },
		{ "[Socket]\nListenStream=80\nFileDescriptorName=a:b\n",
			"invalid FileDescriptorName=" },
		{ "[Socket]\nListenStream=80\nTriggerLimitBurst=x\n",
			"invalid TriggerLimitBurst=" },
		{ "[Socket]\nListenStream=80\nTriggerLimitIntervalSec=soon\n",
			"invalid TriggerLimitIntervalSec=" },
	};
	for (size_t i = 0; i < sizeof(kInvalid) / sizeof(kInvalid[0]); i++) {
		timer_unit(unit, "bad.socket", kInvalid[i].text);
		error.clear();
		SocketUnit bad;
		bool configured = bad.Configure(unit, &error);
		CHECK(!configured);
		CHECK(error.find(kInvalid[i].error) != std::string::npos);
		if (configured || error.find(kInvalid[i].error) == std::string::npos)
			fprintf(stderr, "  %zu: '%s'\n", i, error.c_str());
	}

	// accepted values
	timer_unit(unit, "opts.socket", "[Socket]\nListenStream=80\n"
		"ReceiveBuffer=8M\nSendBuffer=64K\nIPTOS=low-delay\nIPTTL=64\n"
		"Mark=7\nPriority=6\nBacklog=16\nBindIPv6Only=ipv6-only\n"
		"TriggerLimitBurst=0\nSymlinks=/run/link\n");
	notes.clear();
	CHECK(socket.Configure(unit, &error, &notes));
	CHECK(notes.size() == 1 && notes[0].find("Symlinks= not applied")
		!= std::string::npos);
	CHECK(socket.BindIPv6Only() == "ipv6-only");

	// BindIPv6Only=: the three values, and booleans (true means
	// ipv6-only, false means both)
	struct BindValue {
		const char*	value;
		const char*	result;
	};
	static const BindValue kBindValues[] = {
		{ "default", "default" },
		{ "both", "both" },
		{ "ipv6-only", "ipv6-only" },
		{ "yes", "ipv6-only" },
		{ "true", "ipv6-only" },
		{ "on", "ipv6-only" },
		{ "1", "ipv6-only" },
		{ "no", "both" },
		{ "false", "both" },
		{ "off", "both" },
		{ "0", "both" },
	};
	for (size_t i = 0; i < sizeof(kBindValues) / sizeof(kBindValues[0]);
			i++) {
		timer_unit(unit, "bind.socket", std::string("[Socket]\n"
			"ListenStream=80\nBindIPv6Only=") + kBindValues[i].value + "\n");
		SocketUnit bind;
		CHECK(bind.Configure(unit, &error));
		CHECK(bind.BindIPv6Only() == kBindValues[i].result);
	}
	timer_unit(unit, "bind.socket", "[Socket]\nListenStream=80\n");
	SocketUnit unset;
	CHECK(unset.Configure(unit, &error));
	CHECK(unset.BindIPv6Only() == "default");

	// SocketUser= and SocketGroup= resolve names and numbers (applying
	// another owner needs root; see test_socket_open())
	timer_unit(unit, "own.socket", "[Socket]\nListenStream=/run/s\n"
		"SocketUser=0\nSocketGroup=0\n");
	CHECK(socket.Configure(unit, &error));
	struct passwd* nobody = getpwnam("nobody");
	if (nobody != NULL) {
		timer_unit(unit, "own.socket", "[Socket]\nListenStream=/run/s\n"
			"SocketUser=nobody\n");
		CHECK(socket.Configure(unit, &error));
	}
}


static void
test_socket_open()
{
	const std::string dir = sRoot + "/sockets";
	mkdir(dir.c_str(), 0755);
	struct passwd* me = getpwuid(getuid());
	struct group* myGroup = getgrgid(getgid());
	CHECK(me != NULL && myGroup != NULL);
	if (me == NULL || myGroup == NULL)
		return;
	int tcpPort = free_port(AF_INET);
	int anyPort = free_port(AF_INET);
	bool ipv6 = ipv6_available();
	int udp6Port = ipv6 ? free_port(AF_INET6) : -1;
	std::string tag = number((int)getpid());

	std::string text = "[Socket]\n"
		"ListenStream=" + dir + "/run/a/stream.sock\n"
		"ListenDatagram=" + dir + "/dgram.sock\n"
		"ListenSequentialPacket=@launch-unit-test-seq-" + tag + "\n"
		"ListenStream=@launch-unit-test-stream-" + tag + "\n"
		"ListenStream=127.0.0.1:" + number(tcpPort) + "\n"
		"ListenStream=" + number(anyPort) + "\n"
		"ListenFIFO=" + dir + "/run/b/fifo\n"
		+ (ipv6 ? "ListenDatagram=[::1]:" + number(udp6Port) + "\n" : "")
		+ "SocketMode=0640\nDirectoryMode=0750\n"
		"SocketUser=" + me->pw_name + "\nSocketGroup=" + myGroup->gr_name
		+ "\n"
		"Symlinks=" + dir + "/link1 " + dir + "/links/link2\n"
		"RemoveOnStop=yes\nBacklog=16\nReusePort=yes\nKeepAlive=yes\n"
		"NoDelay=yes\nReceiveBuffer=64K\nPassCredentials=yes\n"
		"BindIPv6Only=both\n";
	Unit unit;
	timer_unit(unit, "all.socket", text);
	SocketUnit socket;
	std::string error;
	std::vector<std::string> notes;
	CHECK(socket.Configure(unit, &error, &notes));
	CHECK(socket.Open(&error, &notes));
	if (!socket.IsOpen()) {
		fprintf(stderr, "  open: %s\n", error.c_str());
		return;
	}
	for (size_t i = 0; i < notes.size(); i++)
		printf("launch_unit_test: %s\n", notes[i].c_str());
	const std::vector<int>& fds = socket.Descriptors();
	CHECK(fds.size() == (ipv6 ? 8u : 7u));
	if (fds.size() < 7)
		return;
	for (size_t i = 0; i < fds.size(); i++)
		CHECK((fcntl(fds[i], F_GETFD) & FD_CLOEXEC) != 0);
			// the launch_daemon's own copies

	// the Unix stream socket: path, mode, owner, parent directory mode
	CHECK(socket_option(fds[0], SOL_SOCKET, SO_DOMAIN) == AF_UNIX);
	CHECK(socket_option(fds[0], SOL_SOCKET, SO_TYPE) == SOCK_STREAM);
	CHECK(socket_option(fds[0], SOL_SOCKET, SO_ACCEPTCONN) == 1);
	CHECK(socket_option(fds[0], SOL_SOCKET, SO_PASSCRED) == 1);
	CHECK((fcntl(fds[0], F_GETFL) & O_NONBLOCK) == 0);
	struct stat st;
	CHECK(stat((dir + "/run/a/stream.sock").c_str(), &st) == 0
		&& S_ISSOCK(st.st_mode) && (st.st_mode & 07777) == 0640
		&& st.st_uid == getuid() && st.st_gid == getgid());
	CHECK(stat((dir + "/run").c_str(), &st) == 0
		&& (st.st_mode & 07777) == 0750);
	CHECK(stat((dir + "/run/a").c_str(), &st) == 0
		&& (st.st_mode & 07777) == 0750);
	int client = connect_unix(dir + "/run/a/stream.sock");
	CHECK(client >= 0);
	if (client >= 0)
		close(client);

	CHECK(socket_option(fds[1], SOL_SOCKET, SO_TYPE) == SOCK_DGRAM);
	CHECK(stat((dir + "/dgram.sock").c_str(), &st) == 0
		&& S_ISSOCK(st.st_mode) && (st.st_mode & 07777) == 0640);
	CHECK(socket_option(fds[2], SOL_SOCKET, SO_TYPE) == SOCK_SEQPACKET);
	CHECK(socket_option(fds[2], SOL_SOCKET, SO_ACCEPTCONN) == 1);
	CHECK(socket_option(fds[3], SOL_SOCKET, SO_TYPE) == SOCK_STREAM);
	client = connect_unix("launch-unit-test-stream-" + tag, true);
	CHECK(client >= 0);
	if (client >= 0)
		close(client);

	// TCP on 127.0.0.1, with the options
	CHECK(socket_option(fds[4], SOL_SOCKET, SO_DOMAIN) == AF_INET);
	CHECK(socket_option(fds[4], SOL_SOCKET, SO_REUSEPORT) == 1);
	CHECK(socket_option(fds[4], SOL_SOCKET, SO_KEEPALIVE) == 1);
	CHECK(socket_option(fds[4], IPPROTO_TCP, TCP_NODELAY) == 1);
	CHECK(socket_option(fds[4], SOL_SOCKET, SO_RCVBUF) >= 64 * 1024);
	client = connect_inet(tcpPort);
	CHECK(client >= 0);
	if (client >= 0)
		close(client);

	// the port alone: IPv6 any with IPv4 mapped (BindIPv6Only=both)
	if (socket_option(fds[5], SOL_SOCKET, SO_DOMAIN) == AF_INET6)
		CHECK(socket_option(fds[5], IPPROTO_IPV6, IPV6_V6ONLY) == 0);
	else
		CHECK(socket_option(fds[5], SOL_SOCKET, SO_DOMAIN) == AF_INET);
	client = connect_inet(anyPort);
	CHECK(client >= 0);
	if (client >= 0)
		close(client);

	// the FIFO, blocking for the service
	CHECK(fstat(fds[6], &st) == 0 && S_ISFIFO(st.st_mode));
	CHECK(stat((dir + "/run/b/fifo").c_str(), &st) == 0
		&& S_ISFIFO(st.st_mode) && (st.st_mode & 07777) == 0640);
	CHECK((fcntl(fds[6], F_GETFL) & O_NONBLOCK) == 0);
	CHECK((fcntl(fds[6], F_GETFL) & O_ACCMODE) == O_RDWR);

	if (ipv6) {
		CHECK(socket_option(fds[7], SOL_SOCKET, SO_DOMAIN) == AF_INET6);
		CHECK(socket_option(fds[7], SOL_SOCKET, SO_TYPE) == SOCK_DGRAM);
	} else
		printf("launch_unit_test: no IPv6 loopback, [::1] not tested\n");

	// Symlinks= to the first Unix socket path
	char target[PATH_MAX];
	ssize_t length = readlink((dir + "/link1").c_str(), target,
		sizeof(target) - 1);
	CHECK(length > 0 && std::string(target, length)
		== dir + "/run/a/stream.sock");
	length = readlink((dir + "/links/link2").c_str(), target,
		sizeof(target) - 1);
	CHECK(length > 0 && std::string(target, length)
		== dir + "/run/a/stream.sock");

	// a second unit on a port in use: the bind fails it, nothing stays
	Unit clash;
	timer_unit(clash, "clash.socket", "[Socket]\nListenStream=" + dir
		+ "/clash.sock\nListenStream=127.0.0.1:" + number(tcpPort) + "\n"
		"RemoveOnStop=yes\n");
	SocketUnit clashing;
	CHECK(clashing.Configure(clash, &error));
	error.clear();
	CHECK(!clashing.Open(&error));
	CHECK(error.find("127.0.0.1:" + number(tcpPort) + ": bind:")
		!= std::string::npos);
	CHECK(!clashing.IsOpen() && clashing.Descriptors().empty());
	CHECK(lstat((dir + "/clash.sock").c_str(), &st) != 0);

	// RemoveOnStop=: the files and the links go, the directories stay
	socket.Close();
	CHECK(!socket.IsOpen() && socket.Descriptors().empty());
	CHECK(lstat((dir + "/run/a/stream.sock").c_str(), &st) != 0);
	CHECK(lstat((dir + "/dgram.sock").c_str(), &st) != 0);
	CHECK(lstat((dir + "/run/b/fifo").c_str(), &st) != 0);
	CHECK(lstat((dir + "/link1").c_str(), &st) != 0);
	CHECK(lstat((dir + "/links/link2").c_str(), &st) != 0);
	CHECK(stat((dir + "/run/a").c_str(), &st) == 0);
	CHECK(connect_inet(tcpPort) < 0);

	// without RemoveOnStop= the socket file stays, and the next start
	// binds again over it
	Unit keep;
	timer_unit(keep, "keep.socket", "[Socket]\nListenStream=" + dir
		+ "/keep.sock\nListenFIFO=" + dir + "/keep.fifo\n");
	SocketUnit kept;
	CHECK(kept.Configure(keep, &error));
	CHECK(kept.Open(&error));
	CHECK(stat((dir + "/keep.sock").c_str(), &st) == 0
		&& (st.st_mode & 07777) == 0666);
	kept.Close();
	CHECK(lstat((dir + "/keep.sock").c_str(), &st) == 0);
	CHECK(lstat((dir + "/keep.fifo").c_str(), &st) == 0);
	CHECK(kept.Open(&error));
	client = connect_unix(dir + "/keep.sock");
	CHECK(client >= 0);
	if (client >= 0)
		close(client);
	kept.Close();

	// a path that is not a FIFO, a parent that is a file
	write_file("/sockets/plain", "x");
	Unit wrong;
	timer_unit(wrong, "wrong.socket", "[Socket]\nListenFIFO=" + dir
		+ "/plain\n");
	SocketUnit wrongFifo;
	CHECK(wrongFifo.Configure(wrong, &error));
	CHECK(!wrongFifo.Open(&error)
		&& error.find("not a FIFO") != std::string::npos);
	timer_unit(wrong, "wrong.socket", "[Socket]\nListenStream=" + dir
		+ "/plain/sock\n");
	SocketUnit wrongParent;
	CHECK(wrongParent.Configure(wrong, &error));
	CHECK(!wrongParent.Open(&error));

	// BindIPv6Only=ipv6-only on a port alone
	if (ipv6) {
		int port = free_port(AF_INET6);
		timer_unit(wrong, "v6.socket", "[Socket]\nListenStream="
			+ number(port) + "\nBindIPv6Only=ipv6-only\n");
		SocketUnit only;
		CHECK(only.Configure(wrong, &error));
		CHECK(only.Open(&error));
		if (only.IsOpen()) {
			CHECK(socket_option(only.Descriptors()[0], IPPROTO_IPV6,
				IPV6_V6ONLY) == 1);
			CHECK(connect_inet(port) < 0);
		}
		only.Close();

		// BindIPv6Only=yes is ipv6-only
		port = free_port(AF_INET6);
		timer_unit(wrong, "v6yes.socket", "[Socket]\nListenStream="
			+ number(port) + "\nBindIPv6Only=yes\n");
		SocketUnit onlyYes;
		CHECK(onlyYes.Configure(wrong, &error));
		CHECK(onlyYes.Open(&error));
		if (onlyYes.IsOpen()) {
			CHECK(socket_option(onlyYes.Descriptors()[0], IPPROTO_IPV6,
				IPV6_V6ONLY) == 1);
			CHECK(connect_inet(port) < 0);
		}
		onlyYes.Close();

		// an interface (% is written %% in unit files: specifiers)
		timer_unit(wrong, "scope.socket",
			"[Socket]\nListenStream=[::1%%lo]:" + number(free_port(AF_INET6))
			+ "\n");
		SocketUnit scoped;
		CHECK(scoped.Configure(wrong, &error));
		CHECK(scoped.Open(&error));
		scoped.Close();
		timer_unit(wrong, "scope.socket",
			"[Socket]\nListenStream=[fe80::1%%nosuchif0]:80\n");
		CHECK(scoped.Configure(wrong, &error));
		CHECK(!scoped.Open(&error)
			&& error.find("unknown interface") != std::string::npos);
	}

	// BindToDevice= needs CAP_NET_RAW: applied, or the unit fails
	timer_unit(wrong, "dev.socket", "[Socket]\nListenStream=127.0.0.1:"
		+ number(free_port(AF_INET)) + "\nBindToDevice=lo\n");
	SocketUnit device;
	CHECK(device.Configure(wrong, &error));
	error.clear();
	if (device.Open(&error)) {
		char name[IF_NAMESIZE + 1] = "";
		socklen_t nameLength = sizeof(name);
		getsockopt(device.Descriptors()[0], SOL_SOCKET, SO_BINDTODEVICE, name,
			&nameLength);
		CHECK(strcmp(name, "lo") == 0);
		device.Close();
	} else {
		CHECK(error.find("BindToDevice=lo") != std::string::npos);
		printf("launch_unit_test: BindToDevice= refused here (%s)\n",
			error.c_str());
	}

	// another owner needs root; without it the chown fails the unit
	struct passwd* nobody = getpwnam("nobody");
	if (nobody != NULL) {
		timer_unit(wrong, "owner.socket", "[Socket]\nListenStream=" + dir
			+ "/owned.sock\nSocketUser=nobody\nRemoveOnStop=yes\n");
		SocketUnit owned;
		CHECK(owned.Configure(wrong, &error));
		bool opened = owned.Open(&error);
		if (getuid() == 0) {
			CHECK(opened && stat((dir + "/owned.sock").c_str(), &st) == 0
				&& st.st_uid == nobody->pw_uid);
		} else {
			CHECK(!opened && error.find("chown") != std::string::npos);
			printf("launch_unit_test: SocketUser=nobody checked as refused"
				" (not root)\n");
		}
		owned.Close();
	}
}


static void
test_socket_descriptors()
{
	const std::string dir = sRoot + "/passing";
	mkdir(dir.c_str(), 0755);
	// b.socket first: its descriptors have the lower numbers
	Unit bUnit;
	timer_unit(bUnit, "b.socket", "[Socket]\nService=svc.service\n"
		"ListenDatagram=" + dir + "/b1.sock\n"
		"ListenFIFO=" + dir + "/b2.fifo\n");
	Unit aUnit;
	timer_unit(aUnit, "a.socket", "[Socket]\nService=svc.service\n"
		"ListenStream=" + dir + "/a.sock\nFileDescriptorName=first\n");
	Unit cUnit;
	timer_unit(cUnit, "c.socket", "[Socket]\nService=svc.service\n"
		"ListenStream=" + dir + "/c.sock\n");
	SocketUnit a, b, c;
	std::string error;
	CHECK(b.Configure(bUnit, &error) && b.Open(&error));
	CHECK(a.Configure(aUnit, &error) && a.Open(&error));
	CHECK(c.Configure(cUnit, &error));
		// not open: left out
	if (!a.IsOpen() || !b.IsOpen())
		return;
	CHECK(a.Descriptors()[0] > b.Descriptors()[1]);

	std::vector<const SocketUnit*> sockets;
	sockets.push_back(&c);
	sockets.push_back(&b);
	sockets.push_back(&a);
	std::vector<int> fds;
	std::vector<std::string> names;
	collect_descriptors(sockets, fds, names);
	CHECK(fds.size() == 3 && names.size() == 3);
	if (fds.size() != 3)
		return;
	CHECK(fds[0] == a.Descriptors()[0]);
	CHECK(fds[1] == b.Descriptors()[0] && fds[2] == b.Descriptors()[1]);
	CHECK(names[0] == "first" && names[1] == "b.socket"
		&& names[2] == "b.socket");

	// the environment and descriptors the main process sees
	std::string out = dir + "/child-out";
	std::string script =
		"echo \"FDS=$LISTEN_FDS\"; "
		"[ \"$LISTEN_PID\" = \"$$\" ] && echo PID=own || echo PID=$LISTEN_PID; "
		"echo \"NAMES=$LISTEN_FDNAMES\"; echo \"KEPT=$KEPT\"; "
		"for fd in 3 4 5 6; do "
		"if [ -S /proc/$$/fd/$fd ]; then echo \"$fd=socket\"; "
		"elif [ -p /proc/$$/fd/$fd ]; then echo \"$fd=fifo\"; "
		"elif [ -e /proc/$$/fd/$fd ]; then echo \"$fd=other\"; "
		"else echo \"$fd=none\"; fi; done; "
		"readlink /proc/$$/fd/5";
	std::vector<std::string> arguments;
	arguments.push_back("/bin/sh");
	arguments.push_back("-c");
	arguments.push_back(script);
	std::map<std::string, std::string> extra;
	int pidfd;
	pid_t pid = spawn_activated(arguments, fds, names, extra, &pidfd, out,
		&error);
	CHECK(pid > 0);
	if (pid <= 0)
		fprintf(stderr, "  spawn: %s\n", error.c_str());
	CHECK(wait_exit(pid, pidfd) == 0);
	std::string seen = read_file(out);
	CHECK(seen == "FDS=3\nPID=own\nNAMES=first:b.socket:b.socket\nKEPT=1\n"
		"3=socket\n4=socket\n5=fifo\n6=none\n" + dir + "/b2.fifo\n");
	if (seen != "FDS=3\nPID=own\nNAMES=first:b.socket:b.socket\nKEPT=1\n"
			"3=socket\n4=socket\n5=fifo\n6=none\n" + dir + "/b2.fifo\n")
		fprintf(stderr, "  child saw:\n%s", seen.c_str());

	// descriptor 3 is a.socket's stream socket: the child's fstat() and
	// the parent's agree
	std::string inode = dir + "/inode-out";
	arguments[2] = "stat -L -c %%i /proc/$$/fd/3; "
		"stat -L -c %%i /proc/$$/fd/4";
		// %% for the specifier expansion of command lines
	pid = spawn_activated(arguments, fds, names, extra, &pidfd, inode);
	CHECK(wait_exit(pid, pidfd) == 0);
	struct stat st3, st4;
	fstat(a.Descriptors()[0], &st3);
	fstat(b.Descriptors()[0], &st4);
	char expected[64];
	snprintf(expected, sizeof(expected), "%lu\n%lu\n",
		(unsigned long)st3.st_ino, (unsigned long)st4.st_ino);
	CHECK(read_file(inode) == expected);

	// without descriptors nothing is passed and the variables are unset
	std::vector<int> none;
	std::vector<std::string> noNames;
	arguments[2] = "echo \"[$LISTEN_FDS][$LISTEN_PID][$LISTEN_FDNAMES]\"; "
		"[ -e /proc/$$/fd/3 ] && echo open || echo closed";
	std::string unset = dir + "/unset-out";
		// file: does not truncate
	pid = spawn_activated(arguments, none, noNames, extra, &pidfd, unset);
	CHECK(wait_exit(pid, pidfd) == 0);
	CHECK(read_file(unset) == "[][][]\nclosed\n");

	// an exec failure is still reported with descriptors passed
	arguments.clear();
	arguments.push_back("/nonexistent/service");
	error.clear();
	CHECK(spawn_activated(arguments, fds, names, extra, &pidfd, "", &error)
		< 0);
	CHECK(error.find("No such file") != std::string::npos);

	// the launch_daemon's copies are unchanged
	CHECK((fcntl(fds[0], F_GETFD) & FD_CLOEXEC) != 0);
	a.Close();
	b.Close();
}


/*!	Accept=no: a connection makes the socket readable; the service started
	then gets the listening socket and accepts it. While it runs the
	socket is not watched; afterwards, a socket still readable triggers
	again.
*/
static void
test_socket_accept_no()
{
	const std::string dir = sRoot + "/activate";
	mkdir(dir.c_str(), 0755);
	Unit unit;
	timer_unit(unit, "greet.socket", "[Socket]\nListenStream=" + dir
		+ "/greet.sock\nTriggerLimitBurst=3\nTriggerLimitIntervalSec=10s\n");
	SocketUnit socket;
	std::string error;
	CHECK(socket.Configure(unit, &error) && socket.Open(&error));
	if (!socket.IsOpen())
		return;
	int listener = socket.Descriptors()[0];
	CHECK(!readable(listener, 50));

	int client = connect_unix(dir + "/greet.sock");
	CHECK(client >= 0);
	CHECK(readable(listener, 2000));
	CHECK(socket.Trigger(monotonic_microseconds()));

	std::vector<int> fds;
	std::vector<std::string> names;
	std::vector<const SocketUnit*> sockets(1, &socket);
	collect_descriptors(sockets, fds, names);
	std::vector<std::string> arguments;
	arguments.push_back(sSelf);
	arguments.push_back("--socket-helper");
	arguments.push_back("listen");
	std::map<std::string, std::string> extra;
	int pidfd;
	pid_t pid = spawn_activated(arguments, fds, names, extra, &pidfd, "",
		&error);
	CHECK(pid > 0);
	CHECK(read_line(client) == "accepted");
	CHECK(wait_exit(pid, pidfd) == 0);
	close(client);
	// the service accepted it: nothing left, no new trigger
	CHECK(!readable(listener, 50));

	// a service that exits without accepting leaves it readable
	client = connect_unix(dir + "/greet.sock");
	CHECK(readable(listener, 2000));
	CHECK(socket.Trigger(monotonic_microseconds()));
	arguments.clear();
	arguments.push_back("/bin/true");
	pid = spawn_activated(arguments, fds, names, extra, &pidfd);
	CHECK(wait_exit(pid, pidfd) == 0);
	CHECK(readable(listener, 50));
	CHECK(socket.Trigger(monotonic_microseconds()));
		// the third trigger
	CHECK(!socket.Trigger(monotonic_microseconds()));
		// the fourth within 10 s: the unit fails
	close(client);
	socket.Close();
}


/*!	Accept=yes: one instance per connection, the connection as its
	descriptor 3, REMOTE_ADDR and REMOTE_PORT; MaxConnections=.
*/
static void
test_socket_accept_yes()
{
	int port = free_port(AF_INET);
	Unit unit;
	timer_unit(unit, "echo.socket", "[Socket]\nListenStream=127.0.0.1:"
		+ number(port) + "\nAccept=yes\nMaxConnections=2\n"
		"FileDescriptorName=conn\n");
	SocketUnit socket;
	std::string error;
	CHECK(socket.Configure(unit, &error) && socket.Open(&error));
	if (!socket.IsOpen())
		return;
	CHECK(socket.Service() == "echo@.service");
	int listener = socket.Descriptors()[0];
	CHECK((fcntl(listener, F_GETFL) & O_NONBLOCK) != 0);
		// the launch_daemon's own, never passed

	SocketConnection connection;
	CHECK(socket.AcceptConnection(listener, 0, connection)
		== SocketUnit::ACCEPT_NONE);

	int localPorts[3];
	int clients[3];
	for (int i = 0; i < 3; i++)
		clients[i] = connect_inet(port, &localPorts[i]);
	CHECK(clients[0] >= 0 && clients[1] >= 0 && clients[2] >= 0);
	CHECK(readable(listener, 2000));

	SocketConnection first, second, third;
	CHECK(socket.AcceptConnection(listener, 1, first)
		== SocketUnit::ACCEPT_INSTANCE);
	CHECK(socket.AcceptConnection(listener, 2, second)
		== SocketUnit::ACCEPT_INSTANCE);
	CHECK(socket.AcceptConnection(listener, 3, third)
		== SocketUnit::ACCEPT_REFUSED);
	CHECK(socket.Connections() == 2);
	CHECK(first.instance == "echo@0.service");
	CHECK(second.instance == "echo@1.service");
	CHECK(first.remoteAddress == "127.0.0.1");
	CHECK(first.remotePort == number(localPorts[0]));
	CHECK(second.remotePort == number(localPorts[1]));
	CHECK((fcntl(first.fd, F_GETFD) & FD_CLOEXEC) != 0);
	CHECK((fcntl(first.fd, F_GETFL) & O_NONBLOCK) == 0);
	CHECK(read_line(clients[2]) == "<eof>");
		// over MaxConnections=: accepted and closed

	// the instances: the connection is descriptor 3, LISTEN_FDS=1
	SocketConnection* accepted[2] = { &first, &second };
	for (int i = 0; i < 2; i++) {
		std::vector<int> fds(1, accepted[i]->fd);
		std::vector<std::string> names(1, socket.DescriptorName());
		std::map<std::string, std::string> extra;
		extra["REMOTE_ADDR"] = accepted[i]->remoteAddress;
		extra["REMOTE_PORT"] = accepted[i]->remotePort;
		std::vector<std::string> arguments;
		arguments.push_back(sSelf);
		arguments.push_back("--socket-helper");
		arguments.push_back("connection");
		int pidfd;
		pid_t pid = spawn_activated(arguments, fds, names, extra, &pidfd);
		CHECK(pid > 0);
		close(accepted[i]->fd);
			// as the launch_daemon does once the main process runs
		CHECK(wait_exit(pid, pidfd) == 0);
		CHECK(read_line(clients[i]) == "instance 127.0.0.1 "
			+ number(localPorts[i]) + " conn");
		CHECK(read_line(clients[i]) == "<eof>");
			// the instance's exit closed the connection
		close(clients[i]);
	}
	close(clients[2]);

	// an instance gone frees its place; the instance numbers go on
	socket.ConnectionClosed();
	CHECK(socket.Connections() == 1);
	int client = connect_inet(port);
	CHECK(readable(listener, 2000));
	SocketConnection fourth;
	CHECK(socket.AcceptConnection(listener, 4, fourth)
		== SocketUnit::ACCEPT_INSTANCE);
	CHECK(fourth.instance == "echo@2.service");
	CHECK(socket.Connections() == 2);
	close(fourth.fd);
	close(client);
	socket.Close();

	// a Unix Accept=yes socket: no REMOTE_ADDR; and the trigger limit
	const std::string dir = sRoot + "/accept";
	mkdir(dir.c_str(), 0755);
	timer_unit(unit, "local.socket", "[Socket]\nListenStream=" + dir
		+ "/local.sock\nAccept=yes\nTriggerLimitBurst=1\n"
		"TriggerLimitIntervalSec=10s\n");
	SocketUnit local;
	CHECK(local.Configure(unit, &error) && local.Open(&error));
	if (!local.IsOpen())
		return;
	int a = connect_unix(dir + "/local.sock");
	int b = connect_unix(dir + "/local.sock");
	CHECK(readable(local.Descriptors()[0], 2000));
	SocketConnection unixConnection;
	CHECK(local.AcceptConnection(local.Descriptors()[0], 1000, unixConnection)
		== SocketUnit::ACCEPT_INSTANCE);
	CHECK(unixConnection.instance == "local@0.service");
	CHECK(unixConnection.remoteAddress.empty()
		&& unixConnection.remotePort.empty());
	close(unixConnection.fd);
	SocketConnection limited;
	CHECK(local.AcceptConnection(local.Descriptors()[0], 2000, limited)
		== SocketUnit::ACCEPT_LIMIT);
	CHECK(limited.fd < 0);
	CHECK(read_line(b) == "<eof>");
	close(a);
	close(b);
	local.Close();
}


static void
test_socket_trigger_limit()
{
	Unit unit;
	std::string error;
	timer_unit(unit, "l.socket", "[Socket]\nListenStream=@l\n"
		"TriggerLimitIntervalSec=2s\nTriggerLimitBurst=3\n");
	SocketUnit limited;
	CHECK(limited.Configure(unit, &error));
	CHECK(limited.Trigger(1000000));
	CHECK(limited.Trigger(1100000));
	CHECK(limited.Trigger(1200000));
	CHECK(!limited.Trigger(1300000));

	SocketUnit spaced;
	CHECK(spaced.Configure(unit, &error));
	bool all = true;
	for (int i = 0; i < 10; i++)
		all = spaced.Trigger((int64_t)i * 1500000) && all;
	CHECK(all);

	// default: 200 within 2 s
	timer_unit(unit, "d.socket", "[Socket]\nListenStream=@d\n");
	SocketUnit defaults;
	CHECK(defaults.Configure(unit, &error));
	all = true;
	for (int i = 0; i < 200; i++)
		all = defaults.Trigger(i * 1000) && all;
	CHECK(all);
	CHECK(!defaults.Trigger(200 * 1000));

	// TriggerLimitBurst=0 or TriggerLimitIntervalSec=0: no limit
	timer_unit(unit, "n.socket", "[Socket]\nListenStream=@n\n"
		"TriggerLimitBurst=0\n");
	SocketUnit unlimited;
	CHECK(unlimited.Configure(unit, &error));
	all = true;
	for (int i = 0; i < 1000; i++)
		all = unlimited.Trigger(i) && all;
	CHECK(all);
}


static void
test_socket_loader()
{
	const std::string lib = "/sockets-tree/usr/lib/systemd/system/";
	const std::string etc = "/sockets-tree/etc/systemd/system/";
	write_file(lib + "sysinit.target", "[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "sockets.target", "[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "basic.target", "[Unit]\nDefaultDependencies=no\n"
		"Wants=sockets.target sysinit.target\nAfter=sockets.target\n");
	write_file(lib + "multi-user.target",
		"[Unit]\nWants=basic.target pulled.socket direct.service\n");
	write_file(lib + "web.socket", "[Socket]\nListenStream=80\n");
	write_file(lib + "web.service", "[Service]\nExecStart=/bin/true\n");
	make_link(lib + "web.socket", etc + "sockets.target.wants/web.socket");
	write_file(lib + "pulled.socket", "[Socket]\nListenStream=@p\n"
		"Service=direct.service\n");
	write_file(lib + "direct.service", "[Service]\nExecStart=/bin/true\n");
	write_file(lib + "echo.socket",
		"[Socket]\nListenStream=7\nAccept=yes\n");
	make_link(lib + "echo.socket", etc + "sockets.target.wants/echo.socket");
	write_file(lib + "echo@.service", "[Service]\nExecStart=/bin/cat\n");
	write_file(lib + "plain.socket",
		"[Unit]\nDefaultDependencies=no\n[Socket]\nListenStream=@x\n");
	write_file(lib + "named.socket",
		"[Socket]\nListenStream=@n\nService=%p-daemon.service\n");
	write_file(lib + "tty@.socket", "[Socket]\nListenStream=@t%i\n");

	UnitLoader loader(sRoot + "/sockets-tree");
	Unit* web = loader.Load("web.socket");
	CHECK(web != NULL && web->IsSocket() && web->Startable());
	CHECK(web->triggers == "web.service");
	CHECK(has(web->before, "sockets.target"));
	CHECK(has(web->after, "sysinit.target"));
	CHECK(has(web->conflicts, "shutdown.target"));
	CHECK(!has(web->requirements, "sysinit.target"));
	Unit* echo = loader.Load("echo.socket");
	CHECK(echo != NULL && echo->triggers == "echo@.service");
	Unit* named = loader.Load("named.socket");
	CHECK(named != NULL && named->triggers == "named-daemon.service");
	Unit* tty = loader.Load("tty@3.socket");
	CHECK(tty != NULL && tty->found && tty->triggers == "tty@3.service");
	Unit* plain = loader.Load("plain.socket");
	CHECK(plain != NULL && !has(plain->before, "sockets.target")
		&& !has(plain->after, "sysinit.target"));

	std::vector<Unit*> transaction = loader.Transaction("multi-user.target");
	std::set<std::string> names;
	for (size_t i = 0; i < transaction.size(); i++)
		names.insert(transaction[i]->name);
	CHECK(has(names, "web.socket") && has(names, "echo.socket")
		&& has(names, "pulled.socket"));
	CHECK(!has(names, "web.service"));
		// started by its socket, not at boot
	Unit* sockets = loader.Find("sockets.target");
	CHECK(sockets != NULL && has(sockets->wants, "web.socket"));
	CHECK(sockets != NULL && has(sockets->wants, "pulled.socket"));
	std::map<std::string, std::set<std::string> > order
		= loader.Ordering(transaction);
	CHECK(has(order["sockets.target"], "web.socket"));
	CHECK(has(order["sockets.target"], "pulled.socket"));
	CHECK(has(order["basic.target"], "sockets.target"));
	CHECK(has(order["web.socket"], "sysinit.target"));
	// a service of the transaction starts after the socket unit naming it
	CHECK(has(order["direct.service"], "pulled.socket"));

	// SocketUnit takes the loader's service, an instance's template
	SocketUnit socket;
	std::string error;
	CHECK(socket.Configure(*named, &error));
	CHECK(socket.Service() == "named-daemon.service");
	Unit* instance = loader.Load("echo@0.service");
	CHECK(instance != NULL && instance->found && instance->instance == "0");
	loader.Forget("echo@0.service");
	CHECK(loader.Find("echo@0.service") == NULL);
	instance = loader.Load("echo@0.service");
	CHECK(instance != NULL && instance->found);
}


// #pragma mark - paths


static void
put_file(const std::string& path, const std::string& text)
{
	std::ofstream stream(path.c_str());
	stream << text;
}


static bool
is_directory(const std::string& path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}


static mode_t
file_mode(const std::string& path)
{
	struct stat st;
	if (stat(path.c_str(), &st) != 0)
		return (mode_t)-1;
	return st.st_mode & 07777;
}


static void
path_unit(Unit& unit, const std::string& name, const std::string& text)
{
	timer_unit(unit, name, text);
	unit.specifiers.prefix = unit.prefix;
	unit.specifiers.instance = unit.instance;
}


/*!	Hands the watcher's events to \a units until none come for 50 ms, as
	the monitor thread does; returns the units whose condition fired.
*/
static std::set<PathUnit*>
pump(PathWatcher& watcher, const std::vector<PathUnit*>& units,
	bool* overflow = NULL)
{
	std::set<PathUnit*> fired;
	bool overflowed = false;
	while (true) {
		struct pollfd pfd = { watcher.FD(), POLLIN, 0 };
		if (poll(&pfd, 1, 50) <= 0)
			break;
		bool once = false;
		dispatch_path_events(watcher, units, fired, &once);
		overflowed = overflowed || once;
	}
	if (overflow != NULL)
		*overflow = overflowed;
	return fired;
}


static bool
pump_fires(PathWatcher& watcher, PathUnit& unit)
{
	std::vector<PathUnit*> units(1, &unit);
	return pump(watcher, units).size() == 1;
}


static void
test_path_configure()
{
	Unit unit;
	std::string error;
	PathUnit path;

	path_unit(unit, "spool.path", "[Path]\n"
		"PathExists=/run/a\n"
		"PathChanged=/etc//x/\n"
		"PathExistsGlob=/var/spool/%p/*.job\n"
		"PathModified=/var/log/m\n"
		"DirectoryNotEmpty=/var/spool/in\n"
		"PathExists=/run/b\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.Service() == "spool.service");
	const std::vector<PathCondition>& conditions = path.Conditions();
	CHECK(conditions.size() == 6);
	if (conditions.size() == 6) {
		CHECK(conditions[0].kind == PathCondition::EXISTS
			&& conditions[0].path == "/run/a");
		CHECK(conditions[1].kind == PathCondition::CHANGED
			&& conditions[1].path == "/etc/x");
		CHECK(conditions[2].kind == PathCondition::EXISTS_GLOB
			&& conditions[2].path == "/var/spool/spool/*.job"
			&& conditions[2].target == "/var/spool/spool");
		CHECK(conditions[3].kind == PathCondition::MODIFIED
			&& conditions[3].target == "/var/log/m");
		CHECK(conditions[4].kind == PathCondition::DIRECTORY_NOT_EMPTY);
		CHECK(conditions[5].path == "/run/b");
		CHECK(conditions[2].Text() == "PathExistsGlob=/var/spool/spool/*.job");
		CHECK(conditions[4].Text() == "DirectoryNotEmpty=/var/spool/in");
	}
	CHECK(!path.MakeDirectory());
	CHECK(path.DirectoryMode() == 0755);

	// an empty value resets the conditions of its key
	path_unit(unit, "r.path", "[Path]\nPathExists=/a\nPathChanged=/c\n"
		"PathExists=\nPathExists=/b\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.Conditions().size() == 2);
	if (path.Conditions().size() == 2) {
		CHECK(path.Conditions()[0].path == "/c");
		CHECK(path.Conditions()[1].path == "/b");
	}

	// glob directories
	path_unit(unit, "g.path", "[Path]\nPathExistsGlob=/a/b*/c\n"
		"PathExistsGlob=/a/b/c\nPathExistsGlob=/x?\n"
		"PathExistsGlob=/q/[ab]/z\n");
	CHECK(path.Configure(unit, &error));
	if (path.Conditions().size() == 4) {
		CHECK(path.Conditions()[0].target == "/a");
		CHECK(path.Conditions()[1].target == "/a/b");
		CHECK(path.Conditions()[2].target == "/");
		CHECK(path.Conditions()[3].target == "/q");
	} else
		CHECK(false);

	path_unit(unit, "m.path", "[Path]\nDirectoryNotEmpty=/d\n"
		"MakeDirectory=yes\nDirectoryMode=0700\n"
		"TriggerLimitIntervalSec=5s\nTriggerLimitBurst=7\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.MakeDirectory() && path.DirectoryMode() == 0700);

	// an instance starts its own instance of the service
	path_unit(unit, "watch@tty2.path", "[Path]\nPathExists=/dev/%i\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.Service() == "watch@tty2.service");
	CHECK(path.Conditions().size() == 1
		&& path.Conditions()[0].path == "/dev/tty2");
	path_unit(unit, "other.path", "[Path]\nPathExists=/x\n");
	unit.triggers = "special.service";
		// Unit=, as the loader sets it
	CHECK(path.Configure(unit, &error));
	CHECK(path.Service() == "special.service");

	struct Invalid {
		const char*	text;
		const char*	error;
	} invalid[] = {
		{ "[Path]\n", "no path to watch (PathExists=, PathExistsGlob=, "
			"PathChanged=, PathModified= or DirectoryNotEmpty=)" },
		{ "[Path]\nUnit=x.service\n", NULL },
		{ "[Path]\nPathExists=relative\n",
			"PathExists= needs an absolute path, not 'relative'" },
		{ "[Path]\nPathModified=~/x\n",
			"PathModified= needs an absolute path, not '~/x'" },
		{ "[Path]\nPathExists=/a\nPathExists=\n", NULL },
		{ "[Path]\nPathExists=/a\nDirectoryMode=0999\n",
			"invalid DirectoryMode= value '0999'" },
		{ "[Path]\nPathExists=/a\nDirectoryMode=12345\n",
			"invalid DirectoryMode= value '12345'" },
		{ "[Path]\nPathExists=/a\nMakeDirectory=perhaps\n",
			"invalid MakeDirectory= value 'perhaps'" },
		{ "[Path]\nPathExists=/a\nTriggerLimitBurst=many\n",
			"invalid TriggerLimitBurst= value 'many'" },
		{ "[Path]\nPathExists=/a\nTriggerLimitBurst=-1\n",
			"invalid TriggerLimitBurst= value '-1'" },
		{ "[Path]\nPathExists=/a\nTriggerLimitIntervalSec=soon\n",
			"invalid TriggerLimitIntervalSec= value 'soon'" },
	};
	for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		path_unit(unit, "bad.path", invalid[i].text);
		error.clear();
		bool configured = path.Configure(unit, &error);
		CHECK(!configured);
		if (invalid[i].error != NULL) {
			CHECK(error == invalid[i].error);
			if (error != invalid[i].error)
				fprintf(stderr, "  got '%s'\n", error.c_str());
		} else
			CHECK(error.find("no path to watch") == 0);
	}
}


/*!	Every condition in a test directory: it fires on what it watches for
	and not on anything else.
*/
static void
test_path_conditions()
{
	std::string base = sRoot + "/paths-conditions";
	mkdir(base.c_str(), 0755);
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;

	// PathExists=
	{
		PathUnit path;
		path_unit(unit, "exists.path", "[Path]\nPathExists=" + base
			+ "/flag\n");
		CHECK(path.Configure(unit, &error));
		CHECK(path.Activate(watcher, &error));
		CHECK(path.Active());
		CHECK(!path.StateHolds());
		put_file(base + "/other", "x");
		mkdir((base + "/flag-dir").c_str(), 0755);
		unlink((base + "/other").c_str());
		CHECK(!pump_fires(watcher, path));
		put_file(base + "/flag", "");
		CHECK(pump_fires(watcher, path));
		CHECK(path.Fired() == "PathExists=" + base + "/flag");
		CHECK(path.StateHolds());
		// writing to it, or removing it, does not fire
		put_file(base + "/flag", "more");
		CHECK(!pump_fires(watcher, path));
		unlink((base + "/flag").c_str());
		CHECK(!pump_fires(watcher, path));
		CHECK(!path.StateHolds());
		// a rename onto the name does
		put_file(base + "/flag.new", "");
		CHECK(!pump_fires(watcher, path));
		rename((base + "/flag.new").c_str(), (base + "/flag").c_str());
		CHECK(pump_fires(watcher, path));
		unlink((base + "/flag").c_str());
		pump_fires(watcher, path);
		path.Deactivate(watcher);
		CHECK(!path.Active());
		CHECK(watcher.Watches() == 0);
		put_file(base + "/flag", "");
		CHECK(!pump_fires(watcher, path));
		unlink((base + "/flag").c_str());
	}

	// PathExistsGlob=
	{
		PathUnit path;
		std::string spool = base + "/glob";
		mkdir(spool.c_str(), 0755);
		path_unit(unit, "glob.path", "[Path]\nPathExistsGlob=" + spool
			+ "/job-[0-9]*.conf\n");
		CHECK(path.Configure(unit, &error));
		CHECK(path.Activate(watcher, &error));
		CHECK(!path.StateHolds());
		put_file(spool + "/job-x.conf", "");
		put_file(spool + "/job-1.txt", "");
		put_file(spool + "/other", "");
		mkdir((spool + "/job-2.d").c_str(), 0755);
		CHECK(!pump_fires(watcher, path));
		CHECK(!path.StateHolds());
		put_file(spool + "/job-7a.conf", "");
		CHECK(pump_fires(watcher, path));
		CHECK(path.StateHolds());
		CHECK(path.Fired() == "PathExistsGlob=" + spool + "/job-[0-9]*.conf");
		// a rename into the directory
		unlink((spool + "/job-7a.conf").c_str());
		CHECK(!pump_fires(watcher, path));
		put_file(base + "/job-3.conf", "");
		rename((base + "/job-3.conf").c_str(),
			(spool + "/job-3.conf").c_str());
		CHECK(pump_fires(watcher, path));
		path.Deactivate(watcher);
	}

	// PathChanged=
	{
		PathUnit path;
		std::string file = base + "/changed";
		put_file(file, "start");
		path_unit(unit, "changed.path", "[Path]\nPathChanged=" + file
			+ "\n");
		CHECK(path.Configure(unit, &error));
		CHECK(path.Activate(watcher, &error));
		CHECK(!path.StateHolds());
			// not a state condition: nothing fires at start
		CHECK(!pump_fires(watcher, path));
		// reading does not fire
		CHECK(read_file(file) == "start");
		CHECK(!pump_fires(watcher, path));
		// writes fire only once the file is closed
		int fd = open(file.c_str(), O_WRONLY | O_APPEND);
		CHECK(fd >= 0);
		CHECK(write(fd, "1", 1) == 1);
		CHECK(!pump_fires(watcher, path));
		CHECK(write(fd, "2", 1) == 1);
		CHECK(!pump_fires(watcher, path));
		close(fd);
		CHECK(pump_fires(watcher, path));
		CHECK(path.Fired() == "PathChanged=" + file);
		// attributes
		chmod(file.c_str(), 0600);
		CHECK(pump_fires(watcher, path));
		// a file next to it
		put_file(base + "/changed-not", "x");
		CHECK(!pump_fires(watcher, path));
		// moved away, created, deleted, moved back
		rename(file.c_str(), (base + "/changed.old").c_str());
		CHECK(pump_fires(watcher, path));
		put_file(file, "");
		CHECK(pump_fires(watcher, path));
		unlink(file.c_str());
		CHECK(pump_fires(watcher, path));
		rename((base + "/changed.old").c_str(), file.c_str());
		CHECK(pump_fires(watcher, path));
		CHECK(path.Conditions()[0].selfWd >= 0);
		path.Deactivate(watcher);
	}

	// PathModified=
	{
		PathUnit path;
		std::string file = base + "/modified";
		put_file(file, "start");
		path_unit(unit, "modified.path", "[Path]\nPathModified=" + file
			+ "\n");
		CHECK(path.Configure(unit, &error));
		CHECK(path.Activate(watcher, &error));
		CHECK(read_file(file) == "start");
		CHECK(!pump_fires(watcher, path));
		int fd = open(file.c_str(), O_WRONLY | O_APPEND);
		CHECK(fd >= 0);
		CHECK(write(fd, "1", 1) == 1);
		CHECK(pump_fires(watcher, path));
			// every write
		CHECK(write(fd, "2", 1) == 1);
		CHECK(pump_fires(watcher, path));
		close(fd);
		CHECK(pump_fires(watcher, path));
		chmod(file.c_str(), 0600);
		CHECK(pump_fires(watcher, path));
		put_file(base + "/modified-not", "x");
		CHECK(!pump_fires(watcher, path));
		unlink(file.c_str());
		CHECK(pump_fires(watcher, path));
		path.Deactivate(watcher);
	}

	// DirectoryNotEmpty=
	{
		PathUnit path;
		std::string spool = base + "/spool";
		mkdir(spool.c_str(), 0755);
		path_unit(unit, "spool.path", "[Path]\nDirectoryNotEmpty=" + spool
			+ "\n");
		CHECK(path.Configure(unit, &error));
		CHECK(path.Activate(watcher, &error));
		CHECK(!path.StateHolds());
		put_file(base + "/spool-not", "x");
		chmod(spool.c_str(), 0750);
		CHECK(!pump_fires(watcher, path));
		put_file(spool + "/entry", "");
		CHECK(pump_fires(watcher, path));
		CHECK(path.StateHolds());
		CHECK(path.Fired() == "DirectoryNotEmpty=" + spool);
		unlink((spool + "/entry").c_str());
		CHECK(!pump_fires(watcher, path));
		CHECK(!path.StateHolds());
		mkdir((spool + "/sub").c_str(), 0755);
		CHECK(pump_fires(watcher, path));
		rmdir((spool + "/sub").c_str());
		pump_fires(watcher, path);
		path.Deactivate(watcher);

		// a file at the path is not a directory
		PathUnit file;
		put_file(base + "/plain", "x");
		path_unit(unit, "plain.path", "[Path]\nDirectoryNotEmpty=" + base
			+ "/plain\n");
		CHECK(file.Configure(unit, &error));
		CHECK(file.Activate(watcher, &error));
		CHECK(!file.StateHolds());
		file.Deactivate(watcher);
	}

	// several conditions: any one fires
	{
		PathUnit path;
		path_unit(unit, "any.path", "[Path]\nPathExists=" + base
			+ "/any-a\nPathExists=" + base + "/any-b\n");
		CHECK(path.Configure(unit, &error));
		CHECK(path.Activate(watcher, &error));
		put_file(base + "/any-b", "");
		CHECK(pump_fires(watcher, path));
		CHECK(path.Fired() == "PathExists=" + base + "/any-b");
		put_file(base + "/any-a", "");
		CHECK(pump_fires(watcher, path));
		CHECK(path.Fired() == "PathExists=" + base + "/any-a");
		path.Deactivate(watcher);
	}
	CHECK(watcher.Watches() == 0);
}


/*!	A path several directories below the nearest existing one: the watch
	moves down as they are created and back up as they are removed.
*/
static void
test_path_deep()
{
	std::string base = sRoot + "/paths-deep";
	mkdir(base.c_str(), 0755);
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;
	PathUnit path;
	path_unit(unit, "deep.path", "[Path]\nPathExists=" + base
		+ "/a/b/c/flag\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.Activate(watcher, &error));
	const PathCondition& condition = path.Conditions()[0];
	CHECK(condition.parentDirectory == base && condition.next == "a"
		&& !condition.nextIsTarget);

	mkdir((base + "/a").c_str(), 0755);
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base + "/a" && condition.next == "b");
	put_file(base + "/a/unrelated", "");
	CHECK(!pump_fires(watcher, path));
	mkdir((base + "/a/b").c_str(), 0755);
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base + "/a/b");
	mkdir((base + "/a/b/c").c_str(), 0755);
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base + "/a/b/c"
		&& condition.next == "flag" && condition.nextIsTarget);
	put_file(base + "/a/b/c/flag", "");
	CHECK(pump_fires(watcher, path));
	CHECK(condition.exists);

	// back up as they go
	unlink((base + "/a/b/c/flag").c_str());
	CHECK(!pump_fires(watcher, path));
	rmdir((base + "/a/b/c").c_str());
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base + "/a/b" && condition.next == "c");
	rmdir((base + "/a/b").c_str());
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base + "/a");
	CHECK(system(("rm -rf '" + base + "/a'").c_str()) == 0);
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base && condition.next == "a");
	CHECK(watcher.Watches() == 1);

	// all at once, faster than the events are read
	CHECK(system(("mkdir -p '" + base + "/a/b/c' && touch '" + base
		+ "/a/b/c/flag'").c_str()) == 0);
	CHECK(pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base + "/a/b/c" && condition.exists);

	// a file in the way is watched until it goes
	CHECK(system(("rm -rf '" + base + "/a'").c_str()) == 0);
	pump_fires(watcher, path);
	put_file(base + "/a", "not a directory");
	CHECK(!pump_fires(watcher, path));
	CHECK(condition.parentDirectory == base && condition.next == "a");
	unlink((base + "/a").c_str());
	CHECK(system(("mkdir -p '" + base + "/a/b/c' && touch '" + base
		+ "/a/b/c/flag'").c_str()) == 0);
	CHECK(pump_fires(watcher, path));

	// PathChanged= several levels down fires when it is created
	PathUnit changed;
	path_unit(unit, "deep-changed.path", "[Path]\nPathChanged=" + base
		+ "/x/y/z\n");
	CHECK(changed.Configure(unit, &error));
	CHECK(changed.Activate(watcher, &error));
	CHECK(system(("mkdir -p '" + base + "/x/y'").c_str()) == 0);
	CHECK(!pump_fires(watcher, changed));
	CHECK(changed.Conditions()[0].parentDirectory == base + "/x/y");
	put_file(base + "/x/y/z", "");
	CHECK(pump_fires(watcher, changed));
	// removing a directory above it is a change of the path
	CHECK(system(("rm -rf '" + base + "/x/y'").c_str()) == 0);
	CHECK(pump_fires(watcher, changed));
	CHECK(changed.Conditions()[0].parentDirectory == base + "/x");

	changed.Deactivate(watcher);
	path.Deactivate(watcher);
	CHECK(watcher.Watches() == 0);
}


/*!	A watched directory removed and created again. */
static void
test_path_recreate()
{
	std::string base = sRoot + "/paths-recreate";
	std::string spool = base + "/spool";
	mkdir(base.c_str(), 0755);
	mkdir(spool.c_str(), 0755);
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;

	PathUnit path;
	path_unit(unit, "recreate.path", "[Path]\nDirectoryNotEmpty=" + spool
		+ "\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.Activate(watcher, &error));
	const PathCondition& condition = path.Conditions()[0];
	CHECK(condition.selfWd >= 0 && condition.parentDirectory == base);

	PathUnit changed;
	path_unit(unit, "recreate-changed.path", "[Path]\nPathChanged=" + spool
		+ "\n");
	CHECK(changed.Configure(unit, &error));
	CHECK(changed.Activate(watcher, &error));
	std::vector<PathUnit*> both;
	both.push_back(&path);
	both.push_back(&changed);

	rmdir(spool.c_str());
	std::set<PathUnit*> fired = pump(watcher, both);
	CHECK(fired.size() == 1 && fired.count(&changed) == 1);
	CHECK(condition.selfWd < 0 && !condition.exists);

	mkdir(spool.c_str(), 0755);
	fired = pump(watcher, both);
	CHECK(fired.size() == 1 && fired.count(&changed) == 1);
		// empty: DirectoryNotEmpty= does not fire
	CHECK(condition.selfWd >= 0 && condition.exists);

	put_file(spool + "/job", "");
	fired = pump(watcher, both);
	CHECK(fired.count(&path) == 1);
	CHECK(fired.count(&changed) == 1);
		// PathChanged= on a directory: an entry created in it

	// removed with its content, then created with content at once
	CHECK(system(("rm -rf '" + spool + "'").c_str()) == 0);
	fired = pump(watcher, both);
	CHECK(fired.count(&path) == 0 && fired.count(&changed) == 1);
	CHECK(system(("mkdir '" + spool + "' && touch '" + spool
		+ "/again'").c_str()) == 0);
	fired = pump(watcher, both);
	CHECK(fired.count(&path) == 1);

	// moved away and back
	rename(spool.c_str(), (base + "/moved").c_str());
	fired = pump(watcher, both);
	CHECK(fired.count(&path) == 0 && fired.count(&changed) == 1);
	CHECK(!condition.exists);
	put_file(base + "/moved/later", "");
	CHECK(pump(watcher, both).empty());
		// the old directory is not watched any more
	rename((base + "/moved").c_str(), spool.c_str());
	fired = pump(watcher, both);
	CHECK(fired.count(&path) == 1);

	path.Deactivate(watcher);
	changed.Deactivate(watcher);
	CHECK(watcher.Watches() == 0);
}


static void
test_path_make_directory()
{
	std::string base = sRoot + "/paths-make";
	mkdir(base.c_str(), 0755);
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;

	PathUnit path;
	path_unit(unit, "make.path", "[Path]\nDirectoryNotEmpty=" + base
		+ "/m/n/spool\nPathExists=" + base + "/m/x/flag\n"
		"PathExistsGlob=" + base + "/m/g/*.job\n"
		"MakeDirectory=yes\nDirectoryMode=0750\n");
	CHECK(path.Configure(unit, &error));
	mode_t mask = umask(022);
	CHECK(path.Activate(watcher, &error));
	umask(mask);
	CHECK(is_directory(base + "/m/n/spool"));
	CHECK(file_mode(base + "/m") == 0750);
	CHECK(file_mode(base + "/m/n") == 0750);
	CHECK(file_mode(base + "/m/n/spool") == 0750);
	CHECK(file_mode(base + "/m/x") == 0750);
	CHECK(file_mode(base + "/m/g") == 0750);
	CHECK(file_mode(base) == 0755);
		// existing directories are left alone
	CHECK(access((base + "/m/x/flag").c_str(), F_OK) != 0);
		// only the directories are created
	CHECK(!path.StateHolds());
	CHECK(path.Conditions()[0].selfWd >= 0);
	put_file(base + "/m/n/spool/a", "");
	CHECK(pump_fires(watcher, path));
	path.Deactivate(watcher);

	// the default mode
	PathUnit defaults;
	path_unit(unit, "make-default.path", "[Path]\nDirectoryNotEmpty=" + base
		+ "/d/spool\nMakeDirectory=yes\n");
	CHECK(defaults.Configure(unit, &error));
	mask = umask(077);
	CHECK(defaults.Activate(watcher, &error));
	umask(mask);
	CHECK(file_mode(base + "/d") == 0755);
	CHECK(file_mode(base + "/d/spool") == 0755);
	defaults.Deactivate(watcher);

	// without MakeDirectory= nothing is created
	PathUnit none;
	path_unit(unit, "make-none.path", "[Path]\nDirectoryNotEmpty=" + base
		+ "/none/spool\n");
	CHECK(none.Configure(unit, &error));
	CHECK(none.Activate(watcher, &error));
	CHECK(access((base + "/none").c_str(), F_OK) != 0);
	none.Deactivate(watcher);

	// a file in the way fails the start
	PathUnit blocked;
	put_file(base + "/file", "x");
	path_unit(unit, "make-blocked.path", "[Path]\nDirectoryNotEmpty=" + base
		+ "/file/spool\nMakeDirectory=yes\n");
	CHECK(blocked.Configure(unit, &error));
	error.clear();
	CHECK(!blocked.Activate(watcher, &error));
	CHECK(error == base + "/file/spool: " + strerror(ENOTDIR));
	CHECK(!blocked.Active());
	CHECK(watcher.Watches() == 0);
}


/*!	Runs \a command as a oneshot service would, through spawn_process().
*/
static int
run_service(const std::string& command)
{
	Unit service;
	service.name = "path-test.service";
	service.type = "service";
	service.found = true;
	service.file.ParseText("[Service]\nType=oneshot\nExecStart=" + command
		+ "\n");
	std::string error;
	UserInfo user;
	if (!resolve_user(service, user, &error))
		return -1;
	std::map<std::string, std::string> extra;
	std::map<std::string, std::string> environment = unit_environment(
		service, user, extra, sRoot);
	ExecCommand exec;
	ExecRequest request;
	if (!parse_exec_line(service.file.Value("Service", "ExecStart"), exec,
			&error)
		|| !prepare_exec(service, exec, user, environment,
			sRoot + "/path-test.service.log", "", request, &error))
		return -1;
	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, &error);
	if (pid <= 0)
		return -1;
	int exitCode = -1, exitSignal = 0;
	wait_child(pidfd, pid, 5000000, exitCode, exitSignal);
	if (pidfd >= 0)
		close(pidfd);
	return exitSignal == 0 ? exitCode : -1;
}


/*!	As the launch_daemon does: the state conditions are checked when the
	path unit starts and again after its service stopped, and trigger
	again while they hold.
*/
static void
test_path_retrigger()
{
	std::string base = sRoot + "/paths-retrigger";
	mkdir(base.c_str(), 0755);
	std::string flag = base + "/flag";
	std::string log = base + "/log";
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;
	PathUnit path;
	path_unit(unit, "retrigger.path", "[Path]\nPathExists=" + flag
		+ "\nTriggerLimitBurst=0\n");
	CHECK(path.Configure(unit, &error));

	// the flag exists before the path unit starts: it fires at start
	put_file(flag, "");
	CHECK(path.Activate(watcher, &error));
	CHECK(!pump_fires(watcher, path));
	CHECK(path.StateHolds());

	// a service that leaves it: triggered again after each run
	int runs = 0;
	while (runs < 5 && path.StateHolds()) {
		CHECK(path.Trigger(TimerClock::Now().boottime));
		CHECK(run_service("/bin/sh -c 'echo run >> " + log + "'") == 0);
		pump_fires(watcher, path);
			// events while it ran are not triggers
		runs++;
	}
	CHECK(runs == 5);
	CHECK(read_file(log) == "run\nrun\nrun\nrun\nrun\n");

	// a service that removes it: not again until it is back
	CHECK(run_service("/bin/sh -c 'rm " + flag + "'") == 0);
	CHECK(!pump_fires(watcher, path));
	CHECK(!path.StateHolds());
	put_file(flag, "");
	CHECK(pump_fires(watcher, path));
	CHECK(path.StateHolds());
	path.Deactivate(watcher);

	// DirectoryNotEmpty=: a service that handles one entry per run
	PathUnit spool;
	std::string directory = base + "/spool";
	mkdir(directory.c_str(), 0755);
	put_file(directory + "/1", "");
	put_file(directory + "/2", "");
	put_file(directory + "/3", "");
	path_unit(unit, "spool.path", "[Path]\nDirectoryNotEmpty=" + directory
		+ "\n");
	CHECK(spool.Configure(unit, &error));
	CHECK(spool.Activate(watcher, &error));
	runs = 0;
	while (runs < 10 && spool.StateHolds()) {
		CHECK(spool.Trigger(TimerClock::Now().boottime));
		CHECK(run_service("/bin/sh -c 'rm \"$(ls -d " + directory
			+ "/* | head -n 1)\"'") == 0);
		pump_fires(watcher, spool);
		runs++;
	}
	CHECK(runs == 3);
	spool.Deactivate(watcher);
}


static void
test_path_trigger_limit()
{
	Unit unit;
	std::string error;
	path_unit(unit, "l.path", "[Path]\nPathExists=/l\n"
		"TriggerLimitIntervalSec=2s\nTriggerLimitBurst=3\n");
	PathUnit limited;
	CHECK(limited.Configure(unit, &error));
	CHECK(limited.Trigger(1000000));
	CHECK(limited.Trigger(1100000));
	CHECK(limited.Trigger(1200000));
	CHECK(!limited.Trigger(1300000));

	PathUnit spaced;
	CHECK(spaced.Configure(unit, &error));
	bool all = true;
	for (int i = 0; i < 10; i++)
		all = spaced.Trigger((int64_t)i * 1500000) && all;
	CHECK(all);

	// default: 200 within 2 s
	path_unit(unit, "d.path", "[Path]\nPathExists=/d\n");
	PathUnit defaults;
	CHECK(defaults.Configure(unit, &error));
	all = true;
	for (int i = 0; i < 200; i++)
		all = defaults.Trigger(i * 1000) && all;
	CHECK(all);
	CHECK(!defaults.Trigger(200 * 1000));

	// TriggerLimitBurst=0: no limit
	path_unit(unit, "n.path", "[Path]\nPathExists=/n\nTriggerLimitBurst=0\n");
	PathUnit unlimited;
	CHECK(unlimited.Configure(unit, &error));
	all = true;
	for (int i = 0; i < 1000; i++)
		all = unlimited.Trigger(i) && all;
	CHECK(all);

	// a condition that keeps holding, with a service that leaves it: the
	// re-triggers after each stop hit the limit
	std::string flag = sRoot + "/paths-limit-flag";
	put_file(flag, "");
	path_unit(unit, "loop.path", "[Path]\nPathExists=" + flag
		+ "\nTriggerLimitBurst=5\nTriggerLimitIntervalSec=10s\n");
	PathUnit loop;
	PathWatcher watcher;
	CHECK(watcher.Init(&error));
	CHECK(loop.Configure(unit, &error));
	CHECK(loop.Activate(watcher, &error));
	int triggers = 0;
	bool hit = false;
	while (triggers < 20 && loop.StateHolds()) {
		if (!loop.Trigger(TimerClock::Now().boottime)) {
			hit = true;
			loop.Deactivate(watcher);
			break;
		}
		triggers++;
		CHECK(run_service("/bin/true") == 0);
	}
	CHECK(hit && triggers == 5);
	CHECK(!loop.Active() && watcher.Watches() == 0);
	unlink(flag.c_str());
}


/*!	Events lost to a full inotify queue: every path unit is checked
	again.
*/
static void
test_path_overflow()
{
	long queued = 0;
	std::ifstream limit("/proc/sys/fs/inotify/max_queued_events");
	limit >> queued;
	if (queued <= 0 || queued > 200000) {
		printf("launch_unit_test: inotify overflow skipped "
			"(max_queued_events %ld)\n", queued);
		return;
	}

	std::string base = sRoot + "/paths-overflow";
	mkdir(base.c_str(), 0755);
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;
	put_file(base + "/changed", "");
	put_file(base + "/quiet", "");
	PathUnit path;
	path_unit(unit, "overflow.path", "[Path]\nPathExists=" + base
		+ "/flag\n");
	CHECK(path.Configure(unit, &error));
	CHECK(path.Activate(watcher, &error));
	PathUnit changed;
	path_unit(unit, "overflow-changed.path", "[Path]\nPathChanged=" + base
		+ "/changed\n");
	CHECK(changed.Configure(unit, &error));
	CHECK(changed.Activate(watcher, &error));
	PathUnit quiet;
	path_unit(unit, "overflow-quiet.path", "[Path]\nPathChanged=" + base
		+ "/quiet\n");
	CHECK(quiet.Configure(unit, &error));
	CHECK(quiet.Activate(watcher, &error));
	CHECK(pump(watcher, std::vector<PathUnit*>(1, &path)).empty());
	std::vector<PathUnit*> units;
	units.push_back(&path);
	units.push_back(&changed);
	units.push_back(&quiet);

	// more events than the queue holds, nothing read meanwhile
	for (long i = 0; i < queued + 100; i++) {
		char name[32];
		snprintf(name, sizeof(name), "/f%ld", i);
		int fd = open((base + name).c_str(), O_CREAT | O_WRONLY | O_CLOEXEC,
			0644);
		if (fd >= 0)
			close(fd);
	}
	put_file(base + "/flag", "");
	struct stat before;
	CHECK(stat((base + "/changed").c_str(), &before) == 0);
	put_file(base + "/changed.new", "");
	rename((base + "/changed.new").c_str(), (base + "/changed").c_str());
		// another file now

	bool overflow = false;
	std::set<PathUnit*> fired = pump(watcher, units, &overflow);
	CHECK(overflow);
	CHECK(fired.count(&path) == 1);
	CHECK(fired.count(&changed) == 1);
	CHECK(changed.Conditions()[0].inode != before.st_ino);
	CHECK(fired.count(&quiet) == 0);

	// still watched afterwards
	unlink((base + "/flag").c_str());
	CHECK(pump(watcher, units).empty());
	put_file(base + "/flag", "");
	fired = pump(watcher, units);
	CHECK(fired.size() == 1 && fired.count(&path) == 1);
	for (size_t i = 0; i < units.size(); i++)
		units[i]->Deactivate(watcher);
	CHECK(watcher.Watches() == 0);
	CHECK(system(("rm -rf '" + base + "'").c_str()) == 0);
}


/*!	Units watching the same directory share its watch. */
static void
test_path_shared_watch()
{
	std::string base = sRoot + "/paths-shared";
	mkdir(base.c_str(), 0755);
	PathWatcher watcher;
	std::string error;
	CHECK(watcher.Init(&error));
	Unit unit;
	PathUnit a;
	path_unit(unit, "a.path", "[Path]\nPathExists=" + base + "/a\n");
	CHECK(a.Configure(unit, &error));
	CHECK(a.Activate(watcher, &error));
	PathUnit b;
	put_file(base + "/b", "");
	path_unit(unit, "b.path", "[Path]\nPathModified=" + base + "/b\n"
		"DirectoryNotEmpty=" + base + "\n");
	CHECK(b.Configure(unit, &error));
	CHECK(b.Activate(watcher, &error));
	CHECK(a.Conditions()[0].parentWd == b.Conditions()[1].selfWd);
	CHECK(watcher.Watches() == 3);
		// the base directory, its parent, and b
	std::vector<PathUnit*> units;
	units.push_back(&a);
	units.push_back(&b);

	// b's wider mask on the shared watch does not fire a
	put_file(base + "/b", "written");
	std::set<PathUnit*> fired = pump(watcher, units);
	CHECK(fired.size() == 1 && fired.count(&b) == 1);
	CHECK(b.Fired() == "PathModified=" + base + "/b");

	put_file(base + "/a", "");
	fired = pump(watcher, units);
	CHECK(fired.count(&a) == 1);
	CHECK(fired.count(&b) == 1);
	CHECK(b.Fired() == "DirectoryNotEmpty=" + base);

	// a stops: b keeps the shared watch
	a.Deactivate(watcher);
	CHECK(watcher.Watches() == 3);
	unlink((base + "/a").c_str());
	put_file(base + "/c", "");
	fired = pump(watcher, units);
	CHECK(fired.size() == 1 && fired.count(&b) == 1);
	b.Deactivate(watcher);
	CHECK(watcher.Watches() == 0);
}


static void
test_path_loader()
{
	const std::string lib = "/paths-tree/usr/lib/systemd/system/";
	const std::string etc = "/paths-tree/etc/systemd/system/";
	write_file(lib + "sysinit.target", "[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "paths.target", "[Unit]\nDefaultDependencies=no\n");
	write_file(lib + "basic.target", "[Unit]\nDefaultDependencies=no\n"
		"Wants=paths.target sysinit.target\nAfter=paths.target\n");
	write_file(lib + "multi-user.target",
		"[Unit]\nWants=basic.target pulled.path\n");
	write_file(lib + "spool.path", "[Path]\nDirectoryNotEmpty=/var/spool/x\n");
	write_file(lib + "spool.service",
		"[Service]\nType=oneshot\nExecStart=/bin/true\n");
	make_link(lib + "spool.path", etc + "paths.target.wants/spool.path");
	write_file(lib + "pulled.path", "[Path]\nPathExists=/run/p\n");
	write_file(lib + "named.path",
		"[Path]\nPathChanged=/etc/n\nUnit=%p-reload.service\n");
	write_file(lib + "watch@.path", "[Path]\nPathExists=/dev/%i\n");
	write_file(lib + "plain.path",
		"[Unit]\nDefaultDependencies=no\n[Path]\nPathExists=/x\n");

	UnitLoader loader(sRoot + "/paths-tree");
	Unit* spool = loader.Load("spool.path");
	CHECK(spool != NULL && spool->IsPath() && spool->Startable());
	CHECK(spool->triggers == "spool.service");
	CHECK(has(spool->before, "paths.target"));
	CHECK(has(spool->after, "sysinit.target"));
	CHECK(has(spool->conflicts, "shutdown.target"));
	CHECK(has(spool->before, "shutdown.target"));
	CHECK(!has(spool->requirements, "sysinit.target"));
	Unit* named = loader.Load("named.path");
	CHECK(named != NULL && named->triggers == "named-reload.service");
	Unit* watch = loader.Load("watch@tty3.path");
	CHECK(watch != NULL && watch->found
		&& watch->triggers == "watch@tty3.service");
	Unit* plain = loader.Load("plain.path");
	CHECK(plain != NULL && !has(plain->before, "paths.target")
		&& !has(plain->after, "sysinit.target"));

	std::vector<Unit*> transaction = loader.Transaction("multi-user.target");
	std::set<std::string> names;
	for (size_t i = 0; i < transaction.size(); i++)
		names.insert(transaction[i]->name);
	CHECK(has(names, "spool.path") && has(names, "pulled.path")
		&& has(names, "paths.target"));
	CHECK(!has(names, "spool.service"));
		// started by its path unit, not at boot
	Unit* paths = loader.Find("paths.target");
	CHECK(paths != NULL && has(paths->wants, "spool.path"));
	CHECK(paths != NULL && has(paths->wants, "pulled.path"));
		// wanted by paths.target as a default dependency
	std::map<std::string, std::set<std::string> > order
		= loader.Ordering(transaction);
	CHECK(has(order["paths.target"], "spool.path"));
	CHECK(has(order["paths.target"], "pulled.path"));
	CHECK(has(order["basic.target"], "paths.target"));
	CHECK(has(order["spool.path"], "sysinit.target"));

	// PathUnit takes the loader's service
	PathUnit path;
	std::string error;
	CHECK(path.Configure(*named, &error));
	CHECK(path.Service() == "named-reload.service");
	CHECK(path.Configure(*watch, &error));
	CHECK(path.Service() == "watch@tty3.service");
	CHECK(path.Conditions().size() == 1
		&& path.Conditions()[0].path == "/dev/tty3");
}


// #pragma mark - unitctl and reload


static void
test_control_protocol()
{
	// requests
	ControlRequest request;
	request.command = CONTROL_START;
	request.unit = "foo@bar\\x2dbaz.service";
	request.noBlock = true;
	std::string line = encode_request(request);
	CHECK(line == "unitctl1\tstart\tfoo@bar\\x2dbaz.service\tno-block\n");
	ControlRequest decoded;
	std::string error;
	CHECK(decode_request(line, decoded, &error));
	CHECK(decoded.command == CONTROL_START && decoded.noBlock
		&& decoded.unit == request.unit);
	static const ControlCommand kAll[] = { CONTROL_LIST, CONTROL_STATUS,
		CONTROL_START, CONTROL_STOP, CONTROL_RESTART, CONTROL_RELOAD,
		CONTROL_DAEMON_RELOAD };
	for (size_t i = 0; i < sizeof(kAll) / sizeof(kAll[0]); i++) {
		ControlRequest one;
		one.command = kAll[i];
		if (control_command_takes_unit(kAll[i]))
			one.unit = "a.service";
		ControlRequest back;
		CHECK(decode_request(encode_request(one), back, &error));
		CHECK(back.command == kAll[i] && back.unit == one.unit
			&& !back.noBlock);
		CHECK(control_command(control_command_name(kAll[i])) == kAll[i]);
	}
	CHECK(!control_command_changes_units(CONTROL_LIST));
	CHECK(!control_command_changes_units(CONTROL_STATUS));
	CHECK(control_command_changes_units(CONTROL_RELOAD));
	CHECK(control_command_changes_units(CONTROL_DAEMON_RELOAD));

	static const struct { const char* line; const char* error; } kBad[] = {
		{ "unitctl1\tlist\t\t", "request without an end of line" },
		{ "", "request without an end of line" },
		{ "unitctl2\tlist\t\t\n", "not a unitctl request" },
		{ "unitctl1\tlist\t\n", "not a unitctl request" },
		{ "unitctl1\tlist\t\t\t\n", "not a unitctl request" },
		{ "unitctl1\tfrobnicate\t\t\n", "unknown command" },
		{ "unitctl1\tstart\t\t\n", "invalid unit name" },
		{ "unitctl1\tstart\t../x.service\t\n", "invalid unit name" },
		{ "unitctl1\tstart\tnoperiod\t\n", "invalid unit name" },
		{ "unitctl1\tstart\ta.\t\n", "invalid unit name" },
		{ "unitctl1\tlist\ta.service\t\n", "list takes no unit" },
		{ "unitctl1\tstop\ta.service\tfast\n", "unknown flags" },
		{ "unitctl1\tstop\ta.ser\rvice\t\n",
			"control character in the request" },
		{ NULL, NULL }
	};
	for (int i = 0; kBad[i].line != NULL; i++) {
		error.clear();
		CHECK(!decode_request(kBad[i].line, decoded, &error));
		CHECK(error == kBad[i].error);
		if (error != kBad[i].error)
			fprintf(stderr, "  request %d: %s\n", i, error.c_str());
	}
	std::string nul("unitctl1\tstop\ta.ser\0vice\t\n", 26);
	CHECK(!decode_request(nul, decoded, &error));
	std::string longLine = "unitctl1\tstart\t" + std::string(1100, 'a')
		+ ".service\t\n";
	CHECK(!decode_request(longLine, decoded, &error)
		&& error == "request too long");

	CHECK(valid_unit_name("a.service"));
	CHECK(valid_unit_name("getty@tty2.service"));
	CHECK(!valid_unit_name(".service"));
	CHECK(!valid_unit_name("a b.service"));
	CHECK(!valid_unit_name(std::string(252, 'a') + ".service"));
	CHECK(valid_unit_name(std::string(247, 'a') + ".service"));

	// fields
	std::string raw = "tab\there\nnew \\ back \x01 bell\x7f";
	std::string escaped = escape_field(raw);
	CHECK(escaped.find('\t') == std::string::npos
		&& escaped.find('\n') == std::string::npos);
	CHECK(escaped == "tab\\there\\nnew \\\\ back \\x01 bell\\x7f");
	std::string back;
	CHECK(unescape_field(escaped, back) && back == raw);
	CHECK(!unescape_field("a\\", back));
	CHECK(!unescape_field("a\\q", back));
	CHECK(!unescape_field("a\\x4", back));
	CHECK(!unescape_field("a\\xzz", back));
	CHECK(!unescape_field("a\tb", back));

	// replies
	ControlReply reply = ControlReply::Ok("done\twith a tab");
	UnitStatus first;
	first.name = "a.service";
	first.state = "active";
	first.mainPid = 1234;
	first.since = 1765300000000000LL;
	first.fragmentPath = "/usr/lib/systemd/system/a.service";
	first.reason = "line one\nline two";
	first.notApplied.push_back("ProtectSystem=");
	first.notApplied.push_back("PrivateTmp=");
	UnitStatus second;
	second.name = "b.timer";
	second.state = "active";
	second.nextElapse = 1765400000000000LL;
	second.triggers = "b.service";
	reply.units.push_back(first);
	reply.units.push_back(second);
	std::string text = encode_reply(reply);
	ControlReply decodedReply;
	CHECK(decode_reply(text, decodedReply, &error));
	CHECK(decodedReply.success && decodedReply.message == reply.message);
	CHECK(decodedReply.units.size() == 2);
	if (decodedReply.units.size() == 2) {
		const UnitStatus& a = decodedReply.units[0];
		const UnitStatus& b = decodedReply.units[1];
		CHECK(a.name == "a.service" && a.state == "active"
			&& a.mainPid == 1234 && a.since == first.since
			&& a.nextElapse == -1 && a.reason == first.reason
			&& a.fragmentPath == first.fragmentPath && a.triggers.empty());
		CHECK(a.notApplied.size() == 2 && a.notApplied[1] == "PrivateTmp=");
		CHECK(b.mainPid == -1 && b.since == -1
			&& b.nextElapse == second.nextElapse && b.triggers == "b.service"
			&& b.notApplied.empty());
	}
	CHECK(decode_reply("error\tno such unit\n", decodedReply, &error)
		&& !decodedReply.success && decodedReply.message == "no such unit");

	static const struct { const char* text; const char* error; } kBadReplies[]
		= {
		{ "", "reply without a result" },
		{ "ok\tfine", "truncated reply" },
		{ "note\tx\nok\t\n", "note without a unit" },
		{ "ok\t\nok\t\n", "data after the result" },
		{ "unit\ta.service\tactive\tx\t-1\t-1\t\t\t\nok\t\n",
			"invalid unit record" },
		{ "unit\ta.service\tactive\t0\t-1\t-1\t\t\t\nok\t\n",
			"invalid unit record" },
		{ "unit\ta.service\tactive\t1\t-2\t-1\t\t\t\nok\t\n",
			"invalid unit record" },
		{ "unit\ta.service\tactive\t1\t-1\t-1\t\t\nok\t\n",
			"unknown record in the reply" },
		{ "hello\nok\t\n", "unknown record in the reply" },
		{ "ok\tbad \\q escape\n", "invalid escape in the reply" },
		{ "ok\n", "unknown record in the reply" },
		{ NULL, NULL }
	};
	for (int i = 0; kBadReplies[i].text != NULL; i++) {
		error.clear();
		CHECK(!decode_reply(kBadReplies[i].text, decodedReply, &error));
		CHECK(error == kBadReplies[i].error);
		if (error != kBadReplies[i].error)
			fprintf(stderr, "  reply %d: %s\n", i, error.c_str());
	}
	CHECK(!decode_reply("ok\t" + std::string(kMaxReplyLine, 'x') + "\n",
		decodedReply, &error) && error == "reply line too long");

	// long fields are cut, every line stays within its limit
	UnitStatus huge;
	huge.name = std::string(400, 'n') + ".service";
	huge.state = "active";
	huge.reason = std::string(5000, '\t');
	huge.fragmentPath = std::string(5000, '\x01');
	for (int i = 0; i < 100; i++)
		huge.notApplied.push_back(std::string(2000, '\\'));
	ControlReply big = ControlReply::Ok(std::string(3000, '\n'));
	big.units.push_back(huge);
	text = encode_reply(big);
	size_t longest = 0;
	size_t notes = 0;
	for (size_t start = 0; start < text.size();) {
		size_t end = text.find('\n', start);
		longest = std::max(longest, end - start);
		if (text.compare(start, 5, "note\t") == 0)
			notes++;
		start = end + 1;
	}
	CHECK(longest <= kMaxReplyLine);
	CHECK(notes == kMaxNotes);
	CHECK(decode_reply(text, decodedReply, &error));
	CHECK(decodedReply.units.size() == 1
		&& decodedReply.units[0].reason.size() == kMaxReasonLength
		&& decodedReply.units[0].name.size() == kMaxUnitNameLength
		&& decodedReply.message.size() == kMaxReasonLength);
	// a UTF-8 sequence is not cut in two
	UnitStatus accented;
	accented.name = "a.service";
	accented.state = "failed";
	accented.reason = std::string(kMaxReasonLength - 1, 'x') + "\xc3\xa9";
	ControlReply utf = ControlReply::Ok("");
	utf.units.push_back(accented);
	CHECK(decode_reply(encode_reply(utf), decodedReply, &error)
		&& decodedReply.units[0].reason.size() == kMaxReasonLength - 1);

	// the command line
	struct Arguments {
		static bool Parse(const char* a, const char* b, const char* c,
			ControlRequest& request, bool& help, std::string& error)
		{
			std::vector<std::string> list;
			if (a != NULL)
				list.push_back(a);
			if (b != NULL)
				list.push_back(b);
			if (c != NULL)
				list.push_back(c);
			return parse_unitctl_arguments(list, request, help, &error);
		}
	};
	bool help;
	CHECK(Arguments::Parse("list", NULL, NULL, request, help, error)
		&& !help && request.command == CONTROL_LIST && request.unit.empty());
	CHECK(Arguments::Parse("status", "sshd", NULL, request, help, error)
		&& request.command == CONTROL_STATUS
		&& request.unit == "sshd.service");
	CHECK(Arguments::Parse("--no-block", "start", "nightly.timer", request,
		help, error) && request.noBlock && request.unit == "nightly.timer");
	CHECK(Arguments::Parse("restart", "getty@tty2", "--no-block", request,
		help, error) && request.noBlock
		&& request.unit == "getty@tty2.service");
	CHECK(Arguments::Parse("daemon-reload", NULL, NULL, request, help, error)
		&& request.command == CONTROL_DAEMON_RELOAD);
	CHECK(Arguments::Parse("--help", "nonsense", NULL, request, help, error)
		&& help);
	CHECK(Arguments::Parse("-h", NULL, NULL, request, help, error) && help);
	CHECK(Arguments::Parse("stop", "--", "-odd.service", request, help,
		error) && request.unit == "-odd.service");

	static const struct {
		const char* a; const char* b; const char* c; const char* error;
	} kUsage[] = {
		{ NULL, NULL, NULL, "no command given" },
		{ "frob", NULL, NULL, "unknown command frob" },
		{ "start", NULL, NULL, "start needs a unit name" },
		{ "start", "a", "b", "too many arguments" },
		{ "list", "a", NULL, "list takes no unit name" },
		{ "--fast", "list", NULL, "unknown option --fast" },
		{ "--no-block", "status", "a", "--no-block does not apply to status" },
		{ "--no-block", "list", NULL, "--no-block does not apply to list" },
		{ "stop", "a/b.service", NULL, "invalid unit name a/b.service" },
		{ NULL, NULL, NULL, NULL }
	};
	for (int i = 0; kUsage[i].error != NULL; i++) {
		error.clear();
		CHECK(!Arguments::Parse(kUsage[i].a, kUsage[i].b, kUsage[i].c,
			request, help, error));
		CHECK(error == kUsage[i].error);
		if (error != kUsage[i].error)
			fprintf(stderr, "  usage %d: %s\n", i, error.c_str());
	}
	CHECK(unit_name_argument("foo") == "foo.service");
	CHECK(unit_name_argument("foo.socket") == "foo.socket");
	CHECK(unit_name_argument("org.example.Daemon")
		== "org.example.Daemon.service");

	// exit statuses
	ControlRequest status;
	status.command = CONTROL_STATUS;
	status.unit = "a.service";
	ControlReply one = ControlReply::Ok("");
	one.units.push_back(first);
	CHECK(unitctl_exit_status(status, true, one) == 0);
	one.units[0].state = "reloading";
	CHECK(unitctl_exit_status(status, true, one) == 0);
	static const char* const kInactive[] = { "inactive", "failed",
		"exited", "starting", "stopped", "skipped", "provided", NULL };
	for (int i = 0; kInactive[i] != NULL; i++) {
		one.units[0].state = kInactive[i];
		CHECK(unitctl_exit_status(status, true, one) == 3);
	}
	CHECK(unitctl_exit_status(status, false, one) == 1);
	CHECK(unitctl_exit_status(status, true, ControlReply::Ok("")) == 1);
	CHECK(unitctl_exit_status(status, true, ControlReply::Error("x")) == 1);
	ControlRequest start;
	start.command = CONTROL_START;
	CHECK(unitctl_exit_status(start, true, ControlReply::Ok("")) == 0);
	CHECK(unitctl_exit_status(start, true, ControlReply::Error("x")) == 1);
	CHECK(unitctl_exit_status(start, false, ControlReply::Ok("")) == 1);

	// output
	CHECK(format_duration(0) == "0s");
	CHECK(format_duration(-5) == "0s");
	CHECK(format_duration(350000) == "350ms");
	CHECK(format_duration(59000000) == "59s");
	CHECK(format_duration(3723000000LL) == "1h 2min 3s");
	CHECK(format_duration(2 * 86400000000LL + 60000000) == "2d 1min");
	CHECK(format_timestamp(0) == "1970-01-01 00:00:00 UTC");
	CHECK(format_timestamp(1765300000000000LL) == "2025-12-09 17:06:40 UTC");
	CHECK(format_timestamp(1765300000999999LL) == "2025-12-09 17:06:40 UTC");

	std::vector<UnitStatus> list;
	list.push_back(first);
	list.push_back(second);
	CHECK(format_unit_list(list)
		== "UNIT       STATE   PID\n"
		   "a.service  active  1234\n"
		   "b.timer    active  -\n"
		   "\n2 units\n");
	int64_t now = first.since + 303000000;
	CHECK(format_unit_status(first, now)
		== "a.service\n"
		   "      State: active since 2025-12-09 17:06:40 UTC (5min 3s ago)\n"
		   "   Main PID: 1234\n"
		   "     Reason: line one\nline two\n"
		   "  Unit file: /usr/lib/systemd/system/a.service\n"
		   "Not applied: ProtectSystem=\n"
		   "             PrivateTmp=\n");
	std::string timerText = format_unit_status(second, 1765390000000000LL);
	CHECK(timerText.find("Next elapse: 2025-12-10 20:53:20 UTC (in 2h 46min "
		"40s)\n") != std::string::npos);
	CHECK(timerText.find("   Triggers: b.service\n") != std::string::npos);
	CHECK(timerText.find("since") == std::string::npos);
	CHECK(format_unit_status(second, 1765500000000000LL).find("(due)")
		!= std::string::npos);
}


/*!	unitctl security status, security list and sc-service, and the
	Security: line of status (docs/koan/LAUNCH-DAEMON-GVISOR.md,
	"unitctl security"): the wire records, the command line and the
	output. */
static void
test_security_protocol()
{
	std::string error;
	// the commands on the wire
	static const struct {
		ControlCommand	command;
		const char*		name;
		bool			unit;
	} kCommands[] = {
		{ CONTROL_SECURITY_STATUS, "security-status", false },
		{ CONTROL_SECURITY_LIST, "security-list", false },
		{ CONTROL_SC_SERVICE, "sc-service", true },
	};
	for (size_t i = 0; i < sizeof(kCommands) / sizeof(kCommands[0]); i++) {
		ControlRequest one;
		one.command = kCommands[i].command;
		if (kCommands[i].unit)
			one.unit = "a.service";
		CHECK(encode_request(one) == std::string("unitctl1\t")
			+ kCommands[i].name + "\t" + one.unit + "\t\n");
		ControlRequest back;
		CHECK(decode_request(encode_request(one), back, &error));
		CHECK(back.command == one.command && back.unit == one.unit);
		CHECK(control_command(kCommands[i].name) == kCommands[i].command);
		CHECK(control_command_takes_unit(kCommands[i].command)
			== kCommands[i].unit);
		CHECK(!control_command_changes_units(kCommands[i].command));
		CHECK(!control_command_can_wait(kCommands[i].command));
	}
	ControlRequest bad;
	CHECK(!decode_request("unitctl1\tsc-service\t\t\n", bad, &error)
		&& error == "invalid unit name");
	CHECK(!decode_request("unitctl1\tsecurity-list\ta.service\t\n", bad,
		&error) && error == "security-list takes no unit");

	// the command line
	struct {
		const char*		arguments[4];
		bool			valid;
		ControlCommand	command;
		const char*		unit;
		const char*		error;
	} kLines[] = {
		{ { "security", "status", NULL }, true, CONTROL_SECURITY_STATUS, "",
			NULL },
		{ { "security", "list", NULL }, true, CONTROL_SECURITY_LIST, "",
			NULL },
		{ { "sc-service", "ntp", NULL }, true, CONTROL_SC_SERVICE,
			"ntp.service", NULL },
		{ { "sc-service", "a.timer", NULL }, true, CONTROL_SC_SERVICE,
			"a.timer", NULL },
		{ { "security", NULL }, false, CONTROL_INVALID, "",
			"security needs status or list" },
		{ { "security", "show", NULL }, false, CONTROL_INVALID, "",
			"unknown command security show" },
		{ { "security", "status", "a", NULL }, false, CONTROL_INVALID, "",
			"security status takes no unit name" },
		{ { "--no-block", "security", "list", NULL }, false, CONTROL_INVALID,
			"", "--no-block does not apply to security" },
		{ { "sc-service", NULL }, false, CONTROL_INVALID, "",
			"sc-service needs a unit name" },
		{ { "sc-service", "a", "b", NULL }, false, CONTROL_INVALID, "",
			"too many arguments" },
		{ { "--no-block", "sc-service", "a", NULL }, false, CONTROL_INVALID,
			"", "--no-block does not apply to sc-service" },
		{ { "security-status", NULL }, false, CONTROL_INVALID, "",
			"unknown command security-status" },
		{ { "security-list", NULL }, false, CONTROL_INVALID, "",
			"unknown command security-list" },
	};
	for (size_t i = 0; i < sizeof(kLines) / sizeof(kLines[0]); i++) {
		std::vector<std::string> arguments;
		for (int a = 0; a < 4 && kLines[i].arguments[a] != NULL; a++)
			arguments.push_back(kLines[i].arguments[a]);
		ControlRequest request;
		bool help;
		error.clear();
		bool valid = parse_unitctl_arguments(arguments, request, help,
			&error);
		CHECK(valid == kLines[i].valid);
		if (valid) {
			CHECK(request.command == kLines[i].command
				&& request.unit == kLines[i].unit && !request.noBlock);
		} else {
			CHECK(error == kLines[i].error);
			if (error != kLines[i].error)
				fprintf(stderr, "  got \"%s\"\n", error.c_str());
		}
	}
	CHECK(unitctl_usage().find("  security status ") != std::string::npos
		&& unitctl_usage().find("  security list ") != std::string::npos
		&& unitctl_usage().find("  sc-service <unit> ") != std::string::npos);

	// labels
	CHECK(sandbox_mode_label("gvisor-kvm")
		== "Virtualized (gVisor, KVM): Hardware Secured");
	CHECK(sandbox_mode_label("gvisor-systrap")
		== "Sandboxed (gVisor, systrap): Software Secured");
	CHECK(sandbox_mode_label("none") == "Refused: no sandbox available");
	CHECK(sandbox_mode_label("other") == "?");

	// the records
	ControlReply reply = ControlReply::Ok("");
	UnitStatus unit;
	unit.name = "a.service";
	unit.state = "active";
	unit.mainPid = 1234;
	unit.securityMode = "gvisor-kvm";
	unit.securityRunning = true;
	reply.units.push_back(unit);
	reply.machine.known = true;
	reply.machine.runsc = true;
	reply.machine.runscVersion = "release-20261130.0";
	reply.machine.kvm = false;
	reply.machine.kvmProblem = "/dev/kvm: Permission\tdenied";
	reply.machine.mode = "gvisor-systrap";
	reply.machine.running.push_back(std::make_pair(std::string("gvisor-kvm"),
		1));
	reply.machine.running.push_back(std::make_pair(
		std::string("gvisor-systrap"), 0));
	SandboxStatus sandbox;
	sandbox.name = "a.service";
	sandbox.member = true;
	sandbox.state = "active";
	sandbox.mode = "gvisor-systrap";
	sandbox.pid = 1234;
	sandbox.vpid = 1;
	sandbox.since = 1765300000000000LL;
	sandbox.fallback = "KVM start failed: running container: x";
	reply.sandboxes.push_back(sandbox);
	SandboxStatus outside;
	outside.name = "b.service";
	reply.sandboxes.push_back(outside);
	std::string text = encode_reply(reply);
	CHECK(text == "unit\ta.service\tactive\t1234\t-1\t-1\t\t\t\n"
		"security\tgvisor-kvm\t1\n"
		"machine\t1\trelease-20261130.0\t0\t/dev/kvm: Permission\\tdenied\t"
			"gvisor-systrap\n"
		"running\tgvisor-kvm\t1\n"
		"running\tgvisor-systrap\t0\n"
		"sandbox\ta.service\t1\tactive\tgvisor-systrap\t1234\t1\t"
			"1765300000000000\tKVM start failed: running container: x\n"
		"sandbox\tb.service\t0\t\t\t-1\t-1\t-1\t\n"
		"ok\t\n");
	ControlReply back;
	CHECK(decode_reply(text, back, &error));
	CHECK(back.units.size() == 1 && back.units[0].securityMode == "gvisor-kvm"
		&& back.units[0].securityRunning);
	CHECK(back.machine.known && back.machine.runsc && !back.machine.kvm
		&& back.machine.runscVersion == "release-20261130.0"
		&& back.machine.kvmProblem == "/dev/kvm: Permission\tdenied"
		&& back.machine.mode == "gvisor-systrap"
		&& back.machine.running == reply.machine.running);
	CHECK(back.sandboxes.size() == 2);
	if (back.sandboxes.size() == 2) {
		const SandboxStatus& first = back.sandboxes[0];
		CHECK(first.name == "a.service" && first.member
			&& first.state == "active" && first.mode == "gvisor-systrap"
			&& first.pid == 1234 && first.vpid == 1
			&& first.since == 1765300000000000LL
			&& first.fallback == sandbox.fallback);
		CHECK(back.sandboxes[1].name == "b.service"
			&& !back.sandboxes[1].member && back.sandboxes[1].pid == -1
			&& back.sandboxes[1].since == -1);
	}
	// a reply without the new records is unchanged
	CHECK(encode_reply(ControlReply::Ok("x")) == "ok\tx\n");
	ControlReply plain;
	CHECK(decode_reply("ok\tx\n", plain, &error) && !plain.machine.known
		&& plain.sandboxes.empty());

	static const char* const kBadReplies[] = {
		"security\tgvisor-kvm\t1\nok\t\n",
		"unit\ta.service\tactive\t1\t-1\t-1\t\t\t\nsecurity\tgvisor-kvm\t2\n"
			"ok\t\n",
		"unit\ta.service\tactive\t1\t-1\t-1\t\t\t\nsecurity\t\t1\nok\t\n",
		"machine\t2\t\t0\t\tgvisor-kvm\nok\t\n",
		"machine\t1\t\t0\t\t\nok\t\n",
		"machine\t1\t\t0\t\tgvisor-kvm\nmachine\t1\t\t0\t\tgvisor-kvm\n"
			"ok\t\n",
		"machine\t1\t\t0\tgvisor-kvm\nok\t\n",
		"running\tgvisor-kvm\t1\nok\t\n",
		"machine\t1\t\t0\t\tgvisor-kvm\nrunning\tgvisor-kvm\t-1\nok\t\n",
		"sandbox\t\t1\tactive\tgvisor-kvm\t1\t1\t-1\t\nok\t\n",
		"sandbox\ta.service\t1\tactive\tgvisor-kvm\t0\t1\t-1\t\nok\t\n",
		"sandbox\ta.service\t1\tactive\tgvisor-kvm\t1\t0\t-1\t\nok\t\n",
		"sandbox\ta.service\t3\tactive\tgvisor-kvm\t1\t1\t-1\t\nok\t\n",
		"sandbox\ta.service\t1\tactive\tgvisor-kvm\t1\t1\t-1\nok\t\n",
		NULL
	};
	for (int i = 0; kBadReplies[i] != NULL; i++) {
		ControlReply rejected;
		CHECK(!decode_reply(kBadReplies[i], rejected, &error));
	}

	// exit statuses
	ControlRequest securityStatus;
	securityStatus.command = CONTROL_SECURITY_STATUS;
	CHECK(unitctl_exit_status(securityStatus, true, reply) == 0);
	CHECK(unitctl_exit_status(securityStatus, true, ControlReply::Ok(""))
		== 1);
	CHECK(unitctl_exit_status(securityStatus, true, ControlReply::Error("x"))
		== 1);
	ControlRequest securityList;
	securityList.command = CONTROL_SECURITY_LIST;
	CHECK(unitctl_exit_status(securityList, true, ControlReply::Ok("")) == 0);
	CHECK(unitctl_exit_status(securityList, false, ControlReply::Ok(""))
		== 1);
	ControlRequest service;
	service.command = CONTROL_SC_SERVICE;
	service.unit = "b.service";
	ControlReply one = ControlReply::Ok("");
	one.sandboxes.push_back(outside);
	CHECK(unitctl_exit_status(service, true, one) == 0);
		// not in [Sandboxed]: 0
	one.sandboxes[0] = sandbox;
	one.sandboxes[0].since = -1;
	one.sandboxes[0].state = "failed";
	CHECK(unitctl_exit_status(service, true, one) == 0);
	CHECK(unitctl_exit_status(service, true, ControlReply::Ok("")) == 1);
	CHECK(unitctl_exit_status(service, true,
		ControlReply::Error("unit b.service not found")) == 1);

	// output
	SecurityStatus machine = reply.machine;
	machine.kvmProblem = "/dev/kvm: Permission denied";
	CHECK(format_security_status(machine)
		== "      runsc: installed (release-20261130.0)\n"
		   "        KVM: not usable (/dev/kvm: Permission denied)\n"
		   " New starts: gvisor-systrap (Sandboxed (gVisor, systrap): "
			"Software Secured)\n"
		   "    Running: 1 gvisor-kvm, 0 gvisor-systrap\n");
	SecurityStatus bare;
	bare.known = true;
	bare.kvmProblem = "/dev/kvm: No such file or directory";
	bare.mode = "none";
	CHECK(format_security_status(bare)
		== "      runsc: not installed\n"
		   "        KVM: not usable (/dev/kvm: No such file or directory)\n"
		   " New starts: none (Refused: no sandbox available)\n"
		   "    Running: 0\n");
	machine.kvm = true;
	machine.mode = "gvisor-kvm";
	CHECK(format_security_status(machine).find("        KVM: usable\n"
		" New starts: gvisor-kvm (Virtualized (gVisor, KVM): Hardware "
		"Secured)\n") != std::string::npos);

	std::vector<SandboxStatus> running;
	SandboxStatus kvmUnit;
	kvmUnit.name = "a.service";
	kvmUnit.member = true;
	kvmUnit.mode = "gvisor-kvm";
	kvmUnit.pid = 1234;
	kvmUnit.vpid = 1;
	kvmUnit.since = 1765300000000000LL;
	running.push_back(kvmUnit);
	SandboxStatus systrapUnit = kvmUnit;
	systrapUnit.name = "worker@1.service";
	systrapUnit.mode = "gvisor-systrap";
	systrapUnit.pid = 77;
	running.push_back(systrapUnit);
	CHECK(format_security_list(running)
		== "UNIT              MODE            LABEL                         "
			"                 PID      VPID\n"
		   "a.service         gvisor-kvm      Virtualized (gVisor, KVM): "
			"Hardware Secured    1234     1\n"
		   "worker@1.service  gvisor-systrap  Sandboxed (gVisor, systrap): "
			"Software Secured  77       1\n"
		   "\n2 sandboxed units running\n");
	CHECK(format_security_list(std::vector<SandboxStatus>())
		== "UNIT  MODE  LABEL  PID      VPID\n\n0 sandboxed units running\n");

	int64_t now = sandbox.since + 65000000;
	CHECK(format_sandbox_service(sandbox, now)
		== "a.service\n"
		   "  Sandboxed: yes\n"
		   "      State: active\n"
		   "       Mode: gvisor-systrap\n"
		   "      Label: Sandboxed (gVisor, systrap): Software Secured\n"
		   "        PID: 1234\n"
		   "       vPID: 1\n"
		   "      Since: 2025-12-09 17:06:40 UTC (1min 5s ago)\n"
		   "   Fallback: yes, KVM start failed: running container: x\n");
	kvmUnit.state = "active";
	CHECK(format_sandbox_service(kvmUnit, now).find("   Fallback: no\n")
		!= std::string::npos);
	SandboxStatus stopped;
	stopped.name = "c.service";
	stopped.member = true;
	stopped.state = "inactive";
	stopped.mode = "gvisor-kvm";
	CHECK(format_sandbox_service(stopped, now)
		== "c.service\n"
		   "  Sandboxed: yes\n"
		   "      State: inactive\n"
		   " Next start: gvisor-kvm (Virtualized (gVisor, KVM): Hardware "
			"Secured)\n");
	CHECK(format_sandbox_service(outside, now)
		== "b.service is not in [Sandboxed]\n");

	// the Security: line of status
	UnitStatus status;
	status.name = "a.service";
	status.state = "active";
	status.mainPid = 1234;
	status.securityMode = "gvisor-kvm";
	status.securityRunning = true;
	CHECK(format_unit_status(status, now)
		== "a.service\n"
		   "      State: active\n"
		   "   Main PID: 1234\n"
		   "   Security: gvisor-kvm (Virtualized (gVisor, KVM): Hardware "
			"Secured)\n");
	status.state = "inactive";
	status.mainPid = -1;
	status.securityMode = "gvisor-systrap";
	status.securityRunning = false;
	CHECK(format_unit_status(status, now).find("   Security: gvisor-systrap "
		"(Sandboxed (gVisor, systrap): Software Secured), next start\n")
		!= std::string::npos);
	status.securityMode.clear();
	CHECK(format_unit_status(status, now).find("Security:")
		== std::string::npos);
}


/*!	A stand-in for the launch_daemon behind the control socket. */
struct FakeControl {
	std::mutex			lock;
	std::vector<ControlRequest> requests;
	std::vector<ControlPeer> peers;
	bool				big;

	FakeControl() : big(false) {}

	ControlReply Handle(const ControlRequest& request, const ControlPeer& peer)
	{
		bool large;
		{
			std::lock_guard<std::mutex> locker(lock);
			requests.push_back(request);
			peers.push_back(peer);
			large = big;
		}
		UnitStatus unit;
		unit.name = request.unit;
		switch (request.command) {
			case CONTROL_LIST:
			{
				ControlReply reply = ControlReply::Ok("");
				int count = large ? 50000 : 2;
				for (int i = 0; i < count; i++) {
					UnitStatus listed;
					char name[64];
					snprintf(name, sizeof(name), "unit-%05d.service", i);
					listed.name = name;
					listed.state = i == 0 ? "active" : "inactive";
					listed.mainPid = i == 0 ? 77 : -1;
					reply.units.push_back(listed);
				}
				return reply;
			}
			case CONTROL_STATUS:
			{
				if (request.unit == "missing.service")
					return ControlReply::Error("unit missing.service not found");
				unit.state = request.unit == "a.service" ? "active" : "failed";
				unit.reason = unit.state == "failed" ? "exited 2" : "";
				unit.mainPid = unit.state == "active" ? 4321 : -1;
				ControlReply reply = ControlReply::Ok("");
				reply.units.push_back(unit);
				return reply;
			}
			case CONTROL_START:
				if (request.noBlock)
					return ControlReply::Ok("start of " + request.unit
						+ " queued");
				usleep(300000);
				return ControlReply::Ok(request.unit + " started");
			case CONTROL_STOP:
				if (request.unit == "bad.service")
					return ControlReply::Error("bad.service failed: exited 1");
				return ControlReply::Ok(request.unit + " stopped");
			case CONTROL_SECURITY_STATUS:
			{
				ControlReply reply = ControlReply::Ok("");
				reply.machine.known = true;
				reply.machine.runsc = true;
				reply.machine.runscVersion = "release-20261130.0";
				reply.machine.kvm = true;
				reply.machine.mode = "gvisor-kvm";
				reply.machine.running.push_back(std::make_pair(
					std::string("gvisor-kvm"), 1));
				reply.machine.running.push_back(std::make_pair(
					std::string("gvisor-systrap"), 1));
				return reply;
			}
			case CONTROL_SECURITY_LIST:
			{
				ControlReply reply = ControlReply::Ok("");
				SandboxStatus one;
				one.name = "s1.service";
				one.member = true;
				one.state = "active";
				one.mode = "gvisor-kvm";
				one.pid = 501;
				one.vpid = 1;
				one.since = 1765300000000000LL;
				reply.sandboxes.push_back(one);
				one.name = "s2.service";
				one.mode = "gvisor-systrap";
				one.pid = 502;
				one.fallback = "KVM not usable: /dev/kvm: Permission denied";
				reply.sandboxes.push_back(one);
				return reply;
			}
			case CONTROL_SC_SERVICE:
			{
				if (request.unit == "missing.service")
					return ControlReply::Error("unit missing.service not found");
				ControlReply reply = ControlReply::Ok("");
				SandboxStatus one;
				one.name = request.unit;
				one.member = request.unit != "plain.service";
				one.state = request.unit == "s1.service" ? "active"
					: "inactive";
				if (one.member)
					one.mode = "gvisor-kvm";
				if (request.unit == "s1.service") {
					one.pid = 501;
					one.vpid = 1;
					one.since = 1765300000000000LL;
				}
				reply.sandboxes.push_back(one);
				return reply;
			}
			default:
				return ControlReply::Ok(std::string("did ")
					+ control_command_name(request.command));
		}
	}

	size_t Count(ControlCommand command)
	{
		std::lock_guard<std::mutex> locker(lock);
		size_t count = 0;
		for (size_t i = 0; i < requests.size(); i++) {
			if (requests[i].command == command)
				count++;
		}
		return count;
	}
};


static int
run_unitctl(const std::string& socket, const char* a, const char* b,
	const char* c, std::string& output, std::string& errors,
	int64_t* elapsed = NULL)
{
	std::vector<std::string> arguments;
	if (a != NULL)
		arguments.push_back(a);
	if (b != NULL)
		arguments.push_back(b);
	if (c != NULL)
		arguments.push_back(c);
	output.clear();
	errors.clear();
	int64_t start = monotonic_microseconds();
	int status = unitctl_main(arguments, socket, output, errors);
	if (elapsed != NULL)
		*elapsed = monotonic_microseconds() - start;
	return status;
}


static int
connect_control(const std::string& path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s", path.c_str());
	if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


/*!	Sends \a data on a raw connection and reads everything until the
	server closes it (at most \a timeout microseconds). */
static std::string
raw_exchange(const std::string& path, const std::string& data,
	int64_t timeout = 3000000)
{
	int fd = connect_control(path);
	if (fd < 0)
		return "<no connection>";
	if (!data.empty() && send(fd, data.c_str(), data.size(), MSG_NOSIGNAL)
			!= (ssize_t)data.size()) {
		close(fd);
		return "<send failed>";
	}
	std::string text;
	int64_t deadline = monotonic_microseconds() + timeout;
	while (monotonic_microseconds() < deadline) {
		struct pollfd pfd = { fd, POLLIN, 0 };
		if (poll(&pfd, 1, 50) <= 0)
			continue;
		char buffer[4096];
		ssize_t bytes = recv(fd, buffer, sizeof(buffer), 0);
		if (bytes <= 0)
			break;
		text.append(buffer, bytes);
	}
	close(fd);
	return text;
}


static void
test_control_client()
{
	FakeControl fake;
	ControlServer::Handler handler = [&fake](const ControlRequest& request,
			const ControlPeer& peer) {
		return fake.Handle(request, peer);
	};
	std::string output, errors, error;
	int64_t elapsed;

	// default: only root changes units
	std::string rootOnly = sRoot + "/control-root";
	{
		ControlServer server;
		CHECK(server.Listen(rootOnly, 0600, &error));
		struct stat info;
		CHECK(stat(rootOnly.c_str(), &info) == 0 && S_ISSOCK(info.st_mode)
			&& (info.st_mode & 07777) == 0600 && info.st_uid == getuid());
		CHECK(server.Start(handler, &error));
		if (getuid() != 0) {
			CHECK(run_unitctl(rootOnly, "start", "a.service", NULL, output,
				errors) == 1);
			CHECK(errors == "unitctl: permission denied: start is reserved "
				"to root\n");
			CHECK(run_unitctl(rootOnly, "daemon-reload", NULL, NULL, output,
				errors) == 1);
			CHECK(fake.Count(CONTROL_START) == 0
				&& fake.Count(CONTROL_DAEMON_RELOAD) == 0);
			CHECK(run_unitctl(rootOnly, "list", NULL, NULL, output, errors)
				== 0);
			CHECK(run_unitctl(rootOnly, "status", "a", NULL, output, errors)
				== 0);
			CHECK(fake.Count(CONTROL_LIST) == 1
				&& fake.Count(CONTROL_STATUS) == 1);
		} else
			printf("launch_unit_test: unitctl refusal of non-root not checked "
				"(running as root)\n");
		server.Stop();
		CHECK(access(rootOnly.c_str(), F_OK) != 0);
	}

	// the test's user stands for root from here on
	std::string path = sRoot + "/control";
	ControlServer server;
	server.SetPrivilegedUser(getuid());
	server.SetTimeouts(300000, 300000);
	CHECK(server.Listen(path, 0600, &error));
	CHECK(server.Start(handler, &error));

	CHECK(run_unitctl(path, "list", NULL, NULL, output, errors) == 0);
	CHECK(output == "UNIT                STATE     PID\n"
		"unit-00000.service  active    77\n"
		"unit-00001.service  inactive  -\n"
		"\n2 units\n" && errors.empty());
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		CHECK(!fake.peers.empty() && fake.peers.back().uid == getuid()
			&& fake.peers.back().pid == getpid()
			&& fake.peers.back().gid == getgid());
	}
	CHECK(run_unitctl(path, "status", "a.service", NULL, output, errors) == 0);
	CHECK(output.find("a.service\n      State: active\n   Main PID: 4321\n")
		== 0);
	CHECK(run_unitctl(path, "status", "b", NULL, output, errors) == 3);
	CHECK(output.find("State: failed") != std::string::npos
		&& output.find("Reason: exited 2") != std::string::npos
		&& errors.empty());
	CHECK(run_unitctl(path, "status", "missing", NULL, output, errors) == 1);
	CHECK(errors == "unitctl: unit missing.service not found\n"
		&& output.empty());

	// waiting, and --no-block
	CHECK(run_unitctl(path, "start", "a.service", NULL, output, errors,
		&elapsed) == 0);
	CHECK(output == "a.service started\n" && elapsed >= 290000);
	CHECK(run_unitctl(path, "--no-block", "start", "a.service", output,
		errors, &elapsed) == 0);
	CHECK(output == "start of a.service queued\n" && elapsed < 250000);
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		CHECK(fake.requests.back().command == CONTROL_START
			&& fake.requests.back().noBlock);
	}
	CHECK(run_unitctl(path, "stop", "bad", NULL, output, errors) == 1);
	CHECK(errors == "unitctl: bad.service failed: exited 1\n");
	CHECK(run_unitctl(path, "reload", "a", NULL, output, errors) == 0
		&& output == "did reload\n");
	CHECK(run_unitctl(path, "restart", "a", NULL, output, errors) == 0);
	CHECK(run_unitctl(path, "daemon-reload", NULL, NULL, output, errors) == 0
		&& output == "did daemon-reload\n");

	// usage errors never reach the server
	size_t before;
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		before = fake.requests.size();
	}
	CHECK(run_unitctl(path, "start", NULL, NULL, output, errors) == 2);
	CHECK(errors.find("unitctl: start needs a unit name\nusage:") == 0);
	CHECK(run_unitctl(path, "bogus", NULL, NULL, output, errors) == 2);
	CHECK(run_unitctl(path, "--no-block", "list", NULL, output, errors) == 2);
	CHECK(run_unitctl(path, NULL, NULL, NULL, output, errors) == 2);
	CHECK(run_unitctl(path, "--help", NULL, NULL, output, errors) == 0
		&& output.find("usage: unitctl") == 0);
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		CHECK(fake.requests.size() == before);
	}
	CHECK(run_unitctl(sRoot + "/no-such-socket", "list", NULL, NULL, output,
		errors) == 1);
	CHECK(errors.find("unitctl: cannot reach the launch_daemon at ") == 0);

	// malformed input gets an error and the server goes on
	ControlReply reply;
	CHECK(decode_reply(raw_exchange(path, "hello\n"), reply, &error)
		&& !reply.success
		&& reply.message == "malformed request: not a unitctl request");
	CHECK(decode_reply(raw_exchange(path, std::string(2000, 'a')), reply,
		&error) && !reply.success && reply.message == "request too long");
	CHECK(decode_reply(raw_exchange(path, "unitctl1\tstart\t\t\n"), reply,
		&error) && !reply.success
		&& reply.message == "malformed request: invalid unit name");
	CHECK(decode_reply(raw_exchange(path, std::string("unitctl1\tli\0st\t\t\n",
		17)), reply, &error) && !reply.success);
	CHECK(raw_exchange(path, "unitctl1\tlist\t\t").empty());
		// no end of line: closed without a reply after the timeout
	CHECK(decode_reply(raw_exchange(path,
		"unitctl1\tlist\t\t\ntrailing garbage"), reply, &error)
		&& reply.success && reply.units.size() == 2);
	CHECK(run_unitctl(path, "list", NULL, NULL, output, errors) == 0);

	// a slow client: one that sends nothing holds up only itself
	int idle = connect_control(path);
	CHECK(idle >= 0);
	CHECK(run_unitctl(path, "list", NULL, NULL, output, errors, &elapsed)
		== 0);
	CHECK(elapsed < 200000);
	int64_t start = monotonic_microseconds();
	char byte;
	struct pollfd pfd = { idle, POLLIN, 0 };
	CHECK(poll(&pfd, 1, 3000) == 1 && recv(idle, &byte, 1, 0) == 0);
	elapsed = monotonic_microseconds() - start;
	CHECK(elapsed >= 150000 && elapsed < 2000000);
	close(idle);

	// one that does not read its reply: the write gives up, others go on
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		fake.big = true;
	}
	int reader = connect_control(path);
	std::string listRequest = "unitctl1\tlist\t\t\n";
	CHECK(reader >= 0 && send(reader, listRequest.c_str(), listRequest.size(),
		MSG_NOSIGNAL) == (ssize_t)listRequest.size());
	usleep(100000);
	CHECK(server.Connections() == 1);
	CHECK(run_unitctl(path, "status", "a", NULL, output, errors, &elapsed)
		== 0);
	CHECK(elapsed < 200000);
	int waited = 0;
	while (server.Connections() > 0 && waited++ < 300)
		usleep(10000);
	CHECK(server.Connections() == 0);
	size_t received = 0;
	while (true) {
		char buffer[65536];
		ssize_t bytes = recv(reader, buffer, sizeof(buffer), 0);
		if (bytes <= 0)
			break;
		received += bytes;
	}
	CHECK(received > 0 && received < 50000 * 20);
		// cut off before the whole reply
	close(reader);
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		fake.big = false;
	}
	// a reader that does take it gets all of it
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		fake.big = true;
	}
	CHECK(run_unitctl(path, "list", NULL, NULL, output, errors) == 0
		&& output.find("unit-49999.service") != std::string::npos
		&& output.find("\n50000 units\n") != std::string::npos);
	{
		std::lock_guard<std::mutex> locker(fake.lock);
		fake.big = false;
	}

	// Stop() ends an idle connection at once
	idle = connect_control(path);
	usleep(50000);
	start = monotonic_microseconds();
	server.Stop();
	CHECK(monotonic_microseconds() - start < 200000);
	CHECK(server.Connections() == 0);
	CHECK(access(path.c_str(), F_OK) != 0);
	close(idle);

	// beyond MaxConnections a client is refused
	std::string limited = sRoot + "/control-limited";
	ControlServer small;
	small.SetMaxConnections(1);
	CHECK(small.Listen(limited, 0600, &error) && small.Start(handler, &error));
	idle = connect_control(limited);
	usleep(50000);
	CHECK(run_unitctl(limited, "list", NULL, NULL, output, errors) == 1
		&& errors == "unitctl: too many connections, try again\n");
	close(idle);
	waited = 0;
	while (small.Connections() > 0 && waited++ < 300)
		usleep(10000);
	CHECK(run_unitctl(limited, "list", NULL, NULL, output, errors) == 0);
	small.Stop();

	// the security commands: read only, so allowed to every user even
	// where only root changes units
	std::string readOnly = sRoot + "/control-security";
	ControlServer securityServer;
	CHECK(securityServer.Listen(readOnly, 0600, &error)
		&& securityServer.Start(handler, &error));
	CHECK(run_unitctl(readOnly, "security", "status", NULL, output, errors)
		== 0);
	CHECK(output == "      runsc: installed (release-20261130.0)\n"
		"        KVM: usable\n"
		" New starts: gvisor-kvm (Virtualized (gVisor, KVM): Hardware "
			"Secured)\n"
		"    Running: 1 gvisor-kvm, 1 gvisor-systrap\n" && errors.empty());
	CHECK(run_unitctl(readOnly, "security", "list", NULL, output, errors)
		== 0);
	CHECK(output.find("s1.service  gvisor-kvm      Virtualized (gVisor, "
		"KVM): Hardware Secured    501      1\n") != std::string::npos
		&& output.find("s2.service  gvisor-systrap  Sandboxed (gVisor, "
		"systrap): Software Secured  502      1\n") != std::string::npos
		&& output.find("\n2 sandboxed units running\n") != std::string::npos
		&& errors.empty());
	CHECK(run_unitctl(readOnly, "sc-service", "s1", NULL, output, errors)
		== 0);
	CHECK(output.find("s1.service\n  Sandboxed: yes\n      State: active\n"
		"       Mode: gvisor-kvm\n") == 0
		&& output.find("        PID: 501\n       vPID: 1\n")
			!= std::string::npos
		&& output.find("   Fallback: no\n") != std::string::npos);
	CHECK(run_unitctl(readOnly, "sc-service", "idle", NULL, output, errors)
		== 0);
	CHECK(output == "idle.service\n  Sandboxed: yes\n      State: inactive\n"
		" Next start: gvisor-kvm (Virtualized (gVisor, KVM): Hardware "
			"Secured)\n");
	CHECK(run_unitctl(readOnly, "sc-service", "plain", NULL, output, errors)
		== 0);
	CHECK(output == "plain.service is not in [Sandboxed]\n"
		&& errors.empty());
	CHECK(run_unitctl(readOnly, "sc-service", "missing", NULL, output,
		errors) == 1);
	CHECK(errors == "unitctl: unit missing.service not found\n"
		&& output.empty());
	CHECK(run_unitctl(readOnly, "security", NULL, NULL, output, errors)
		== 2);
	CHECK(errors.find("unitctl: security needs status or list\n") == 0);
	CHECK(fake.Count(CONTROL_SECURITY_STATUS) == 1
		&& fake.Count(CONTROL_SECURITY_LIST) == 1
		&& fake.Count(CONTROL_SC_SERVICE) == 4);
	// a raw request
	std::string raw = raw_exchange(readOnly,
		"unitctl1\tsecurity-status\t\t\n");
	CHECK(raw == "machine\t1\trelease-20261130.0\t1\t\tgvisor-kvm\n"
		"running\tgvisor-kvm\t1\nrunning\tgvisor-systrap\t1\nok\t\n");
	securityServer.Stop();
}


static void
reload_unit(Unit& unit, const std::string& text)
{
	unit.name = "reload.service";
	unit.type = "service";
	unit.found = true;
	unit.file.ParseText(text);
}


static bool
run_reload(Unit& unit, int64_t timeout, int64_t deadline, std::string& failure)
{
	UserInfo user;
	std::string error;
	if (!resolve_user(unit, user, &error)) {
		failure = error;
		return false;
	}
	std::map<std::string, std::string> extra;
	extra["MAINPID"] = "4242";
	std::map<std::string, std::string> environment = unit_environment(unit,
		user, extra, sRoot);
	return run_exec_lines(unit, "ExecReload",
		unit.file.Values("Service", "ExecReload"), user, environment,
		sRoot + "/reload.log", "", timeout, deadline, &failure);
}


static void
test_exec_reload()
{
	std::string out = sRoot + "/reload-out";
	std::string failure;

	Unit ordered;
	reload_unit(ordered, "[Service]\n"
		"ExecReload=/bin/sh -c 'echo one $MAINPID >> " + out + "'\n"
		"ExecReload=-/bin/false\n"
		"ExecReload=/bin/sh -c 'echo two ${MAINPID} >> " + out + "'\n");
	CHECK(run_reload(ordered, kInfinity, kInfinity, failure));
	CHECK(read_file(out) == "one 4242\ntwo 4242\n");

	unlink(out.c_str());
	Unit failing;
	reload_unit(failing, "[Service]\n"
		"ExecReload=/bin/sh -c 'exit 3'\n"
		"ExecReload=/bin/sh -c 'echo three >> " + out + "'\n");
	CHECK(!run_reload(failing, kInfinity, kInfinity, failure));
	CHECK(failure == "ExecReload exited 3");
	CHECK(access(out.c_str(), F_OK) != 0);

	Unit killed;
	reload_unit(killed, "[Service]\nExecReload=:/bin/sh -c 'kill -TERM $$'\n");
	CHECK(!run_reload(killed, kInfinity, kInfinity, failure));
	CHECK(failure == "ExecReload killed by signal 15");
	if (failure != "ExecReload killed by signal 15")
		fprintf(stderr, "  killed: %s\n", failure.c_str());

	Unit missing;
	reload_unit(missing, "[Service]\nExecReload=/nonexistent/reload-tool\n");
	CHECK(!run_reload(missing, kInfinity, kInfinity, failure));
	CHECK(failure.compare(0, 12, "ExecReload: ") == 0);

	// the deadline bounds all commands together, the timeout each one
	Unit slow;
	reload_unit(slow, "[Service]\n"
		"ExecReload=/bin/sh -c 'sleep 0.15'\n"
		"ExecReload=/bin/sh -c 'sleep 0.15'\n"
		"ExecReload=/bin/sh -c 'sleep 5'\n");
	int64_t start = monotonic_microseconds();
	CHECK(!run_reload(slow, kInfinity, start + 400000, failure));
	int64_t elapsed = monotonic_microseconds() - start;
	CHECK(failure == "ExecReload timed out");
	CHECK(elapsed >= 380000 && elapsed < 2000000);
	start = monotonic_microseconds();
	CHECK(!run_reload(slow, 200000, kInfinity, failure));
	elapsed = monotonic_microseconds() - start;
	CHECK(failure == "ExecReload timed out" && elapsed < 2000000);
	Unit ignored;
	reload_unit(ignored, "[Service]\n"
		"ExecReload=-/bin/sh -c 'sleep 5'\n"
		"ExecReload=/bin/sh -c 'echo after >> " + out + "'\n");
	CHECK(run_reload(ignored, 100000, kInfinity, failure));
	CHECK(read_file(out) == "after\n");

	Unit none;
	reload_unit(none, "[Service]\nExecReload=/bin/true\nExecReload=\n");
	CHECK(none.file.Values("Service", "ExecReload").empty());
	CHECK(run_reload(none, kInfinity, kInfinity, failure));

	// ReloadSignal=
	CHECK(parse_signal("SIGHUP") == SIGHUP);
	CHECK(parse_signal("HUP") == SIGHUP);
	CHECK(parse_signal(" SIGUSR2 ") == SIGUSR2);
	CHECK(parse_signal("10") == 10);
	CHECK(parse_signal("SIGRTMIN") == SIGRTMIN);
	CHECK(parse_signal("SIGRTMIN+2") == SIGRTMIN + 2);
	CHECK(parse_signal("RTMAX-1") == SIGRTMAX - 1);
	CHECK(parse_signal("") == -1);
	CHECK(parse_signal("0") == -1);
	CHECK(parse_signal("999") == -1);
	CHECK(parse_signal("SIGFOO") == -1);
	CHECK(parse_signal("hup") == -1);
	CHECK(parse_signal("SIGRTMIN+99") == -1);
	CHECK(parse_signal("SIGRTMIN-1") == -1);
	CHECK(parse_signal("SIGRTMIN+") == -1);

	// the keys status reports as not applied
	Unit sandboxing;
	reload_unit(sandboxing, "[Service]\nExecStart=/bin/true\n"
		"ProtectSystem=strict\nPrivateTmp=no\nNoNewPrivileges=yes\n"
		"PrivateDevices=yes\nCapabilityBoundingSet=CAP_NET_ADMIN\n"
		"CapabilityBoundingSet=\nMemoryMax=1G\nRestrictRealtime=true\n");
	std::vector<std::string> keys = unapplied_keys(sandboxing);
	CHECK(keys.size() == 4);
	if (keys.size() == 4) {
		CHECK(keys[0] == "ProtectSystem=" && keys[1] == "PrivateDevices="
			&& keys[2] == "MemoryMax=" && keys[3] == "RestrictRealtime=");
	}
	Unit target;
	target.name = "x.target";
	target.type = "target";
	target.file.ParseText("[Service]\nProtectSystem=strict\n");
	CHECK(unapplied_keys(target).empty());
}


// #pragma mark - D-Bus client


/*!	Builds a message as a bus would send it, in either byte order, for the
	tests: METHOD_RETURN, ERROR or SIGNAL. \a body is marshalled already. */
static std::string
bus_message(bool big, uint8_t type, uint32_t serial, uint32_t replySerial,
	const std::string& errorName, const std::string& signature,
	const std::string& body, const std::string& member = "")
{
	struct Put {
		static void U32(std::string& data, uint32_t value, bool big)
		{
			for (int i = 0; i < 4; i++) {
				int shift = big ? 24 - 8 * i : 8 * i;
				data += (char)((value >> shift) & 0xff);
			}
		}
		static void Pad(std::string& data, size_t alignment)
		{
			while (data.size() % alignment != 0)
				data += '\0';
		}
		static void Field(std::string& data, uint8_t code, char kind,
			const std::string& text, uint32_t number, bool big)
		{
			Pad(data, 8);
			data += (char)code;
			data += (char)1;
			data += kind;
			data += '\0';
			if (kind == 'u') {
				U32(data, number, big);
			} else if (kind == 'g') {
				data += (char)text.size();
				data += text;
				data += '\0';
			} else {
				U32(data, (uint32_t)text.size(), big);
				data += text;
				data += '\0';
			}
		}
	};
	std::string data;
	data += big ? 'B' : 'l';
	data += (char)type;
	data += '\0';
	data += (char)1;
	Put::U32(data, (uint32_t)body.size(), big);
	Put::U32(data, serial, big);
	Put::U32(data, 0, big);
	if (type == DBUS_SIGNAL) {
		Put::Field(data, 1, 'o', "/org/freedesktop/DBus", 0, big);
		Put::Field(data, 2, 's', "org.freedesktop.DBus", 0, big);
		Put::Field(data, 3, 's', member, 0, big);
	}
	if (replySerial != 0)
		Put::Field(data, 5, 'u', "", replySerial, big);
	if (!errorName.empty())
		Put::Field(data, 4, 's', errorName, 0, big);
	Put::Field(data, 7, 's', "org.freedesktop.DBus", 0, big);
	if (!signature.empty())
		Put::Field(data, 8, 'g', signature, 0, big);
	uint32_t length = (uint32_t)(data.size() - 16);
	std::string encoded;
	Put::U32(encoded, length, big);
	data.replace(12, 4, encoded);
	Put::Pad(data, 8);
	return data + body;
}


static std::string
bus_boolean(bool big, uint32_t value)
{
	std::string data;
	for (int i = 0; i < 4; i++) {
		int shift = big ? 24 - 8 * i : 8 * i;
		data += (char)((value >> shift) & 0xff);
	}
	return data;
}


static std::string
bus_string(bool big, const std::string& text)
{
	return bus_boolean(big, (uint32_t)text.size()) + text + std::string(1,
		'\0');
}


static void
test_dbus_marshalling()
{
	CHECK(dbus_marshal_string("ab") == std::string("\x02\0\0\0ab\0", 7));
	CHECK(dbus_auth_line(1000) == "AUTH EXTERNAL 31303030\r\n");
	CHECK(dbus_auth_line(0) == "AUTH EXTERNAL 30\r\n");

	std::string call = dbus_method_call(2, "org.freedesktop.DBus",
		"/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner", "s",
		dbus_marshal_string("org.example.Foo"));
	CHECK(call.size() >= 16 && call[0] == 'l' && call[1] == 1
		&& call[2] == 0 && call[3] == 1);
	CHECK(call.compare(4, 4, std::string("\x14\0\0\0", 4)) == 0);
		// body: 4 + 15 + 1 bytes
	CHECK(call.compare(8, 4, std::string("\x02\0\0\0", 4)) == 0);
	CHECK(call.compare(16, 8, std::string("\x01\x01o\0\x15\0\0\0", 8)) == 0);
		// PATH, signature "o", a string of 21 bytes
	CHECK((call.size() - 20) % 8 == 0);
		// the body starts 8-aligned
	uint32_t fields = (uint8_t)call[12] | (uint8_t)call[13] << 8
		| (uint8_t)call[14] << 16 | (uint32_t)(uint8_t)call[15] << 24;
	CHECK((16 + fields + 7) / 8 * 8 == call.size() - 20);

	DBusMessage message;
	size_t length;
	std::string error;
	CHECK(dbus_parse_message(call, message, length, &error) == DBUS_PARSE_OK);
	CHECK(length == call.size() && message.type == DBUS_METHOD_CALL
		&& message.serial == 2 && message.path == "/org/freedesktop/DBus"
		&& message.interface == "org.freedesktop.DBus"
		&& message.member == "NameHasOwner"
		&& message.destination == "org.freedesktop.DBus"
		&& message.signature == "s");
	std::string argument;
	CHECK(dbus_body_string(message, argument)
		&& argument == "org.example.Foo");
	std::string hello = dbus_method_call(1, "org.freedesktop.DBus",
		"/org/freedesktop/DBus", "org.freedesktop.DBus", "Hello", "", "");
	CHECK(hello.size() % 8 == 0 && hello.compare(4, 4,
		std::string(4, '\0')) == 0);
	CHECK(dbus_parse_message(hello, message, length, &error) == DBUS_PARSE_OK
		&& message.member == "Hello" && message.signature.empty()
		&& message.body.empty());

	// replies in both byte orders
	for (int big = 0; big < 2; big++) {
		std::string data = bus_message(big, DBUS_METHOD_RETURN, 9, 2, "",
			"b", bus_boolean(big, 1));
		CHECK(dbus_parse_message(data, message, length, &error)
			== DBUS_PARSE_OK);
		bool value = false;
		CHECK(length == data.size() && message.replySerial == 2
			&& message.bigEndian == (big != 0) && message.serial == 9
			&& dbus_body_boolean(message, value) && value);
		// every prefix is incomplete
		bool incomplete = true;
		for (size_t i = 0; i < data.size(); i++) {
			if (dbus_parse_message(data.substr(0, i), message, length, &error)
					!= DBUS_PARSE_INCOMPLETE)
				incomplete = false;
		}
		CHECK(incomplete);
		// two messages in a row: the first one's length
		std::string two = data + bus_message(big, DBUS_SIGNAL, 10, 0, "",
			"s", bus_string(big, ":1.4"), "NameAcquired");
		CHECK(dbus_parse_message(two, message, length, &error)
			== DBUS_PARSE_OK && length == data.size());
		CHECK(dbus_parse_message(two.substr(length), message, length, &error)
			== DBUS_PARSE_OK && message.type == DBUS_SIGNAL
			&& message.member == "NameAcquired"
			&& dbus_body_string(message, argument) && argument == ":1.4");
		std::string failed = bus_message(big, DBUS_ERROR, 11, 3,
			"org.freedesktop.DBus.Error.InvalidArgs", "s",
			bus_string(big, "bad name"));
		CHECK(dbus_parse_message(failed, message, length, &error)
			== DBUS_PARSE_OK && message.type == DBUS_ERROR
			&& message.errorName == "org.freedesktop.DBus.Error.InvalidArgs");
	}

	bool value;
	DBusMessage odd;
	odd.signature = "b";
	odd.body = bus_boolean(false, 2);
	CHECK(!dbus_body_boolean(odd, value));
	odd.body = std::string(3, '\0');
	CHECK(!dbus_body_boolean(odd, value));
	odd.signature = "s";
	odd.body = bus_boolean(false, 0);
	CHECK(!dbus_body_boolean(odd, value));
	odd.body = bus_boolean(false, 5) + "ab";
	CHECK(!dbus_body_string(odd, argument));
	odd.body = bus_boolean(false, 2) + "ab";
	CHECK(!dbus_body_string(odd, argument));
	odd.body = bus_boolean(false, 0xffffffffu) + "ab";
	CHECK(!dbus_body_string(odd, argument));

	// malformed messages
	std::string good = bus_message(false, DBUS_METHOD_RETURN, 9, 2, "", "b",
		bus_boolean(false, 1));
	struct Bad {
		static std::string Set(const std::string& data, size_t offset,
			const std::string& bytes)
		{
			std::string copy = data;
			copy.replace(offset, bytes.size(), bytes);
			return copy;
		}
	};
	static const struct { size_t offset; const char* bytes; size_t size;
		const char* error; } kBad[] = {
		{ 0, "x", 1, "unknown byte order" },
		{ 3, "\x02", 1, "unknown protocol version" },
		{ 1, "\0", 1, "message type 0" },
		{ 8, "\0\0\0\0", 4, "serial 0" },
		{ 12, "\0\0\0\x05", 4, "header fields too long" },
		{ 4, "\0\0\x20\0", 4, "message too long" },
		{ 17, "\0", 1, "malformed header field" },
			// REPLY_SERIAL's signature of length 0, then not a nul
		{ 18, "s", 1, "header field of the wrong type" },
		{ 18, "a", 1, "header field of an unsupported type" },
		{ 20, "\0\0\0\0", 4, "reply serial 0" },
		{ 0, NULL, 0, NULL }
	};
	for (int i = 0; kBad[i].bytes != NULL; i++) {
		error.clear();
		CHECK(dbus_parse_message(Bad::Set(good, kBad[i].offset,
			std::string(kBad[i].bytes, kBad[i].size)), message, length,
			&error) == DBUS_PARSE_INVALID);
		CHECK(error == kBad[i].error);
		if (error != kBad[i].error)
			fprintf(stderr, "  message %d: %s\n", i, error.c_str());
	}
	// header padding that is not nul
	std::string padded = good;
	size_t bodyStart = padded.size() - 4;
	if (padded[bodyStart - 1] == '\0') {
		padded[bodyStart - 1] = 'x';
		CHECK(dbus_parse_message(padded, message, length, &error)
			== DBUS_PARSE_INVALID);
	}
	CHECK(dbus_parse_message(bus_message(false, DBUS_METHOD_RETURN, 9, 0, "",
		"b", bus_boolean(false, 1)), message, length, &error)
		== DBUS_PARSE_INVALID
		&& error == "method return without reply serial");
	CHECK(dbus_parse_message(bus_message(false, DBUS_METHOD_RETURN, 9, 2, "",
		"", bus_boolean(false, 1)), message, length, &error)
		== DBUS_PARSE_INVALID && error == "body without a signature");
	CHECK(dbus_parse_message(bus_message(false, DBUS_SIGNAL, 9, 0, "", "",
		"", ""), message, length, &error) == DBUS_PARSE_INVALID);
	// a string field without its nul, and with a nul inside
	std::string error1 = bus_message(false, DBUS_ERROR, 9, 2, "a.b", "", "");
	size_t name = error1.find("a.b");
	CHECK(dbus_parse_message(Bad::Set(error1, name + 3, "x"), message,
		length, &error) == DBUS_PARSE_INVALID);
	CHECK(dbus_parse_message(Bad::Set(error1, name + 1, std::string(1, '\0')),
		message, length, &error) == DBUS_PARSE_INVALID);
	CHECK(dbus_parse_message(error1, message, length, &error)
		== DBUS_PARSE_OK && message.errorName == "a.b");
	// UNIX_FDS that were not negotiated, an invalid object path
	std::string fds = good;
	size_t serialField = fds.find(std::string("\x05\x01u\0", 4));
	fds[serialField] = 9;
	CHECK(dbus_parse_message(fds, message, length, &error)
		== DBUS_PARSE_INVALID);
	std::string signal = bus_message(false, DBUS_SIGNAL, 9, 0, "", "", "",
		"NameLost");
	size_t slash = signal.find("/org/");
	CHECK(dbus_parse_message(Bad::Set(signal, slash + 5, "/"), message,
		length, &error) == DBUS_PARSE_INVALID
		&& error == "invalid object path");

	// names, paths and addresses
	CHECK(dbus_valid_bus_name("org.freedesktop.DBus"));
	CHECK(dbus_valid_bus_name(":1.42"));
	CHECK(dbus_valid_bus_name("org.example.my-daemon_2"));
	CHECK(!dbus_valid_bus_name("org"));
	CHECK(!dbus_valid_bus_name(".org.example"));
	CHECK(!dbus_valid_bus_name("org..example"));
	CHECK(!dbus_valid_bus_name("org.example."));
	CHECK(!dbus_valid_bus_name("org.2example"));
	CHECK(!dbus_valid_bus_name("org.ex ample"));
	CHECK(!dbus_valid_bus_name("org." + std::string(252, 'a')));
	CHECK(dbus_valid_bus_name("org." + std::string(251, 'a')));
	CHECK(dbus_valid_object_path("/"));
	CHECK(dbus_valid_object_path("/org/freedesktop/DBus"));
	CHECK(!dbus_valid_object_path(""));
	CHECK(!dbus_valid_object_path("org"));
	CHECK(!dbus_valid_object_path("/org/"));
	CHECK(!dbus_valid_object_path("/org//x"));
	CHECK(!dbus_valid_object_path("/org/x-y"));
	CHECK(dbus_system_bus_path(NULL) == "/run/dbus/system_bus_socket");
	CHECK(dbus_system_bus_path("") == "/run/dbus/system_bus_socket");
	CHECK(dbus_system_bus_path("unix:path=/var/run/dbus/system_bus_socket")
		== "/var/run/dbus/system_bus_socket");
	CHECK(dbus_system_bus_path("tcp:host=localhost,port=1;"
		"unix:abstract=x;unix:guid=00ff,path=/run/a%2db%2Fc")
		== "/run/a-b/c");
	CHECK(dbus_system_bus_path("unix:path=relative")
		== "/run/dbus/system_bus_socket");
	CHECK(dbus_system_bus_path("unix:path=/a%00b")
		== "/run/dbus/system_bus_socket");
	CHECK(dbus_system_bus_path("unix:path=/a%4") == "/run/dbus/system_bus_socket");
}


// a fake bus on the other end of a socketpair
static bool
fake_read(int fd, std::string& buffer, size_t wanted, int timeout = 3000)
{
	while (buffer.size() < wanted) {
		struct pollfd pfd = { fd, POLLIN, 0 };
		if (poll(&pfd, 1, timeout) <= 0)
			return false;
		char data[4096];
		ssize_t bytes = recv(fd, data, sizeof(data), 0);
		if (bytes <= 0)
			return false;
		buffer.append(data, bytes);
	}
	return true;
}


static bool
fake_line(int fd, std::string& buffer, std::string& line)
{
	size_t end;
	while ((end = buffer.find("\r\n")) == std::string::npos) {
		if (!fake_read(fd, buffer, buffer.size() + 1))
			return false;
	}
	line = buffer.substr(0, end);
	buffer.erase(0, end + 2);
	return true;
}


static bool
fake_call(int fd, std::string& buffer, DBusMessage& message)
{
	while (true) {
		size_t length;
		std::string error;
		DBusParseResult result = dbus_parse_message(buffer, message, length,
			&error);
		if (result == DBUS_PARSE_INVALID)
			return false;
		if (result == DBUS_PARSE_OK) {
			buffer.erase(0, length);
			return true;
		}
		if (!fake_read(fd, buffer, buffer.size() + 1))
			return false;
	}
}


static void
fake_send(int fd, const std::string& data)
{
	if (send(fd, data.c_str(), data.size(), MSG_NOSIGNAL) < 0) {
		// the client went away
	}
}


enum FakeBus {
	FAKE_NORMAL,
	FAKE_REJECTED,
	FAKE_SILENT,
	FAKE_GARBAGE,
	FAKE_CLOSE,
	FAKE_HUGE
};


static void
fake_bus(int fd, FakeBus behaviour, std::vector<std::string>* log)
{
	std::string buffer;
	std::string line;
	if (!fake_read(fd, buffer, 1) || buffer[0] != '\0') {
		close(fd);
		return;
	}
	buffer.erase(0, 1);
	if (!fake_line(fd, buffer, line)) {
		close(fd);
		return;
	}
	log->push_back(line);
	if (behaviour == FAKE_REJECTED) {
		fake_send(fd, "REJECTED EXTERNAL\r\n");
		fake_read(fd, buffer, buffer.size() + 1, 500);
		close(fd);
		return;
	}
	fake_send(fd, "OK 0123456789abcdef0123456789abcdef\r\n");
	if (!fake_line(fd, buffer, line)) {
		close(fd);
		return;
	}
	log->push_back(line);

	DBusMessage call;
	if (!fake_call(fd, buffer, call)) {
		close(fd);
		return;
	}
	log->push_back(call.member);
	switch (behaviour) {
		case FAKE_SILENT:
			fake_read(fd, buffer, buffer.size() + 1, 2000);
			close(fd);
			return;
		case FAKE_GARBAGE:
			fake_send(fd, "this is not a D-Bus message at all");
			fake_read(fd, buffer, buffer.size() + 1, 1000);
			close(fd);
			return;
		case FAKE_CLOSE:
			close(fd);
			return;
		case FAKE_HUGE:
		{
			std::string header = bus_message(false, DBUS_METHOD_RETURN, 1,
				call.serial, "", "s", "");
			header.replace(4, 4, bus_boolean(false, 4 << 20));
			fake_send(fd, header);
			fake_read(fd, buffer, buffer.size() + 1, 1000);
			close(fd);
			return;
		}
		default:
			break;
	}

	// Hello: a signal first, then the reply (in big-endian order)
	fake_send(fd, bus_message(true, DBUS_SIGNAL, 1, 0, "", "s",
		bus_string(true, ":1.7"), "NameAcquired")
		+ bus_message(true, DBUS_METHOD_RETURN, 2, call.serial, "", "s",
			bus_string(true, ":1.7")));
	int answer = 0;
	uint32_t serial = 3;
	while (fake_call(fd, buffer, call)) {
		std::string name;
		dbus_body_string(call, name);
		log->push_back(call.member + " " + name + " " + call.destination
			+ " " + call.path + " " + call.interface);
		if (answer == 1) {
			fake_send(fd, bus_message(false, DBUS_ERROR, serial++,
				call.serial, "org.freedesktop.DBus.Error.Failed", "s",
				bus_string(false, "no")));
		} else {
			// a reply to another serial first: it is not the answer
			uint32_t other = serial++;
			uint32_t mine = serial++;
			fake_send(fd, bus_message(false, DBUS_METHOD_RETURN, other,
				call.serial + 100, "", "b", bus_boolean(false, 0))
				+ bus_message(false, DBUS_METHOD_RETURN, mine,
					call.serial, "", "b",
					bus_boolean(false, answer == 0 ? 1 : 0)));
		}
		answer++;
	}
	close(fd);
}


static void
test_dbus_client()
{
	std::string error;
	DBusConnection connection;

	// against the fake bus
	{
		int pair[2];
		CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
		std::vector<std::string> log;
		std::thread server(fake_bus, pair[1], FAKE_NORMAL, &log);
		CHECK(connection.Attach(pair[0], 2000000, &error));
		CHECK(connection.IsOpen() && connection.UniqueName() == ":1.7");
		CHECK(connection.NameHasOwner("org.example.Daemon", 1000000, &error)
			== 1);
		CHECK(connection.NameHasOwner("org.example.Other", 1000000, &error)
			== -1 && error == "org.freedesktop.DBus.Error.Failed: no");
		CHECK(connection.IsOpen());
		CHECK(connection.NameHasOwner("org.example.Third", 1000000, &error)
			== 0);
		CHECK(connection.NameHasOwner("not a name", 1000000, &error) == -1
			&& error == "invalid bus name" && connection.IsOpen());
		connection.Close();
		server.join();
		CHECK(log.size() == 6);
		if (log.size() == 6) {
			CHECK(log[0] == dbus_auth_line(geteuid()).substr(0,
				dbus_auth_line(geteuid()).size() - 2));
			CHECK(log[1] == "BEGIN");
			CHECK(log[2] == "Hello");
			CHECK(log[3] == "NameHasOwner org.example.Daemon "
				"org.freedesktop.DBus /org/freedesktop/DBus "
				"org.freedesktop.DBus");
			CHECK(log[5].compare(0, 30, "NameHasOwner org.example.Third") == 0);
		}
	}

	static const struct { FakeBus behaviour; const char* error; } kFailures[]
		= {
		{ FAKE_REJECTED, "authentication refused: REJECTED EXTERNAL" },
		{ FAKE_SILENT, "timed out waiting for the bus" },
		{ FAKE_GARBAGE, "malformed message from the bus: unknown byte order" },
		{ FAKE_CLOSE, "the bus closed the connection" },
		{ FAKE_HUGE, "malformed message from the bus: message too long" },
	};
	for (size_t i = 0; i < sizeof(kFailures) / sizeof(kFailures[0]); i++) {
		int pair[2];
		CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
		std::vector<std::string> log;
		std::thread server(fake_bus, pair[1], kFailures[i].behaviour, &log);
		int64_t start = monotonic_microseconds();
		error.clear();
		CHECK(!connection.Attach(pair[0], 400000, &error));
		int64_t elapsed = monotonic_microseconds() - start;
		CHECK(!connection.IsOpen() && error == kFailures[i].error);
		if (error != kFailures[i].error)
			fprintf(stderr, "  fake bus %zu: %s\n", i, error.c_str());
		CHECK(elapsed < 1000000);
		server.join();
	}
	CHECK(connection.NameHasOwner("org.example.Daemon", 100000, &error) == -1
		&& error == "not connected");

	// refused connections
	int64_t start = monotonic_microseconds();
	CHECK(!connection.Open(sRoot + "/no-bus", 500000, &error));
	CHECK(error.find("No such file") != std::string::npos);
	std::string unbound = sRoot + "/bus-not-listening";
	int lonely = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s",
		unbound.c_str());
	CHECK(bind(lonely, (struct sockaddr*)&address, sizeof(address)) == 0);
	CHECK(!connection.Open(unbound, 500000, &error));
	CHECK(error.find("refused") != std::string::npos);
	CHECK(monotonic_microseconds() - start < 500000);
	close(lonely);
	CHECK(!connection.Open("", 500000, &error));
}


/*!	A private bus of the host's dbus-daemon, when there is one. */
static void
test_dbus_daemon()
{
	const char* const kDaemons[] = { "/usr/bin/dbus-daemon",
		"/bin/dbus-daemon", NULL };
	const char* daemon = NULL;
	for (int i = 0; kDaemons[i] != NULL && daemon == NULL; i++) {
		if (access(kDaemons[i], X_OK) == 0)
			daemon = kDaemons[i];
	}
	if (daemon == NULL) {
		printf("launch_unit_test: D-Bus end-to-end skipped (no dbus-daemon)\n");
		return;
	}

	std::string socketPath = sRoot + "/bus";
	std::string config = sRoot + "/bus.conf";
	write_file("/bus.conf",
		"<busconfig>\n"
		"  <type>session</type>\n"
		"  <listen>unix:path=" + socketPath + "</listen>\n"
		"  <auth>EXTERNAL</auth>\n"
		"  <policy context=\"default\">\n"
		"    <allow send_destination=\"*\" eavesdrop=\"true\"/>\n"
		"    <allow eavesdrop=\"true\"/>\n"
		"    <allow own=\"*\"/>\n"
		"  </policy>\n"
		"</busconfig>\n");

	int output[2];
	CHECK(pipe2(output, O_CLOEXEC) == 0);
	pid_t pid = fork();
	if (pid == 0) {
		dup2(output[1], 1);
		int null = open("/dev/null", O_WRONLY);
		if (null >= 0)
			dup2(null, 2);
		std::string argument = "--config-file=" + config;
		execl(daemon, daemon, argument.c_str(), "--print-address", "--nofork",
			(char*)NULL);
		_exit(127);
	}
	close(output[1]);
	CHECK(pid > 0);

	std::string address;
	int64_t deadline = monotonic_microseconds() + 5000000;
	while (address.find('\n') == std::string::npos
		&& monotonic_microseconds() < deadline) {
		struct pollfd pfd = { output[0], POLLIN, 0 };
		if (poll(&pfd, 1, 100) <= 0)
			continue;
		char buffer[512];
		ssize_t bytes = read(output[0], buffer, sizeof(buffer));
		if (bytes <= 0)
			break;
		address.append(buffer, bytes);
	}
	close(output[0]);
	if (address.find('\n') != std::string::npos)
		address.erase(address.find('\n'));
	CHECK(address.compare(0, 10, "unix:path=") == 0);
	CHECK(dbus_system_bus_path(address.c_str()) == socketPath);

	DBusConnection connection;
	std::string error;
	CHECK(connection.Open(dbus_system_bus_path(address.c_str()), 2000000,
		&error));
	if (!connection.IsOpen())
		fprintf(stderr, "  dbus-daemon: %s (%s)\n", error.c_str(),
			address.c_str());
	CHECK(connection.UniqueName().compare(0, 1, ":") == 0);
	CHECK(connection.NameHasOwner("org.freedesktop.DBus", 2000000, &error)
		== 1);
	CHECK(connection.NameHasOwner("org.example.LaunchUnitTest.Unused",
		2000000, &error) == 0);
	CHECK(connection.NameHasOwner(connection.UniqueName(), 2000000, &error)
		== 1);
	CHECK(connection.NameHasOwner(":1.9999", 2000000, &error) == 0);

	// a second connection sees the first one's name
	DBusConnection other;
	CHECK(other.Open(socketPath, 2000000, &error));
	CHECK(other.NameHasOwner(connection.UniqueName(), 2000000, &error) == 1);
	other.Close();

	// the bus goes away: the check fails, a new connection fails too
	kill(pid, SIGTERM);
	int status;
	waitpid(pid, &status, 0);
	CHECK(connection.NameHasOwner("org.freedesktop.DBus", 500000, &error)
		== -1 && !connection.IsOpen());
	CHECK(!connection.Open(socketPath, 500000, &error));
}


int
main(int argc, char** argv)
{
	if (argc == 3 && strcmp(argv[1], "--socket-helper") == 0)
		return socket_helper(argv[2]);
	if (argc >= 3 && strcmp(argv[1], "--kvm-block") == 0)
		return kvm_block(argv + 2);
	char self[PATH_MAX];
	ssize_t length = readlink("/proc/self/exe", self, sizeof(self) - 1);
	if (length > 0)
		sSelf.assign(self, length);

	test_parser();
	test_exec_lines();
	test_specifiers();
	build_tree();
	test_loader();
	test_conditions();
	test_exec();
	test_parallel_order();
	test_sandboxed_list();
	test_gvisor_bundle();
	test_gvisor_end_to_end();
	test_sandbox_mode();
	test_kvm_fallback();
	test_gvisor_kvm_end_to_end();
	test_calendar_parse();
	test_calendar_next();
	test_time_zones();
	test_calendar_zones();
	test_timer_monotonic();
	test_timer_calendar();
	test_timer_persistent();
	test_timer_random_delay();
	test_timer_limit();
	test_timer_loader();
	test_timer_starts_service();
	test_socket_parse();
	test_socket_configure();
	test_socket_open();
	test_socket_descriptors();
	test_socket_accept_no();
	test_socket_accept_yes();
	test_socket_trigger_limit();
	test_socket_loader();
	test_path_configure();
	test_path_conditions();
	test_path_deep();
	test_path_recreate();
	test_path_make_directory();
	test_path_retrigger();
	test_path_trigger_limit();
	test_path_overflow();
	test_path_shared_watch();
	test_path_loader();
	test_control_protocol();
	test_security_protocol();
	test_control_client();
	test_exec_reload();
	test_dbus_marshalling();
	test_dbus_client();
	test_dbus_daemon();

	std::string command = "rm -rf '" + sRoot + "'";
	if (system(command.c_str()) != 0)
		fprintf(stderr, "could not remove %s\n", sRoot.c_str());

	printf("launch_unit_test: %d checks, %d failed\n", sChecks, sFailures);
	return sFailures == 0 ? 0 : 1;
}
