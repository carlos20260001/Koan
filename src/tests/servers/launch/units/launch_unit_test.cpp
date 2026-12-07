/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

//!	Host test of the launch_daemon's systemd unit support
//!	(docs/koan/LAUNCH-DAEMON-UNITS.md): parser, loader, transaction,
//!	ordering, conditions, and the ordering kept by a parallel run.


#include <condition_variable>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <signal.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "UnitConditions.h"
#include "UnitFile.h"
#include "ServiceExec.h"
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


int
main()
{
	test_parser();
	test_exec_lines();
	test_specifiers();
	build_tree();
	test_loader();
	test_conditions();
	test_exec();
	test_parallel_order();

	std::string command = "rm -rf '" + sRoot + "'";
	if (system(command.c_str()) != 0)
		fprintf(stderr, "could not remove %s\n", sRoot.c_str());

	printf("launch_unit_test: %d checks, %d failed\n", sChecks, sFailures);
	return sFailures == 0 ? 0 : 1;
}
