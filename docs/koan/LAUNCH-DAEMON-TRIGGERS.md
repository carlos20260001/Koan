# Timers, sockets, paths, reload and unitctl (specification)

Status: specification. Timers, sockets, paths, reload and unitctl are
implemented (host-tested, see "Timers: results", "Sockets: results",
"Paths: results" and "Reload and unitctl: results"); none of them has
run inside a booted launch_daemon yet. Extends Phase 1 of
[LAUNCH-DAEMON-UNITS.md](LAUNCH-DAEMON-UNITS.md); the sandboxed case is in
[LAUNCH-DAEMON-GVISOR.md](LAUNCH-DAEMON-GVISOR.md).

This document states what the launch_daemon must do with these unit
types and keys: the interface unit files expect. How it does it is up to
the implementation. Time spans use the syntax Phase 1 already parses
(`UnitFile`'s time-span parser).

## Common to the three trigger types

- A `.timer`, `.socket` or `.path` unit triggers one service. By default
  the service has the trigger unit's name with `.service` instead of its
  suffix; `Unit=` (timers, paths) or `Service=` (sockets) names another.
  A trigger whose service cannot be loaded fails.
- Trigger units in the start transaction are started like services
  (after their `After=` dependencies) and are `active` while armed.
  Stopping a trigger unit disarms it; it does not stop its service.
- Default dependencies (unless `DefaultDependencies=no`): timers are
  wanted by and ordered before `timers.target`, sockets by and before
  `sockets.target`, paths by and before `paths.target`; each is ordered
  after `sysinit.target`.
- Triggering starts the service as a unit start does (its dependencies,
  conditions and `Type=` semantics included). A trigger while the service
  is starting or active does nothing.
- `TriggerLimitIntervalSec=` (default 2 s) and `TriggerLimitBurst=`
  (default 200 for sockets, 200 for paths): more triggers than the burst
  within the interval put the trigger unit in `failed`, logged.
- The status file (`/run/launch_daemon/units`) lists trigger units with
  their state and, for timers, the next elapse time.

## Timers (`[Timer]`)

| Key | Meaning |
|-----|---------|
| `OnActiveSec=` | the span after the timer unit itself became active |
| `OnBootSec=` | the span after boot (`CLOCK_BOOTTIME` origin) |
| `OnStartupSec=` | the span after the launch_daemon started |
| `OnUnitActiveSec=` | the span after the service was last started |
| `OnUnitInactiveSec=` | the span after the service last stopped |
| `OnCalendar=` | calendar events (below); several lines add events |
| `Persistent=` | for `OnCalendar=`: remember the last trigger across reboots; at start, if an event was missed since then, trigger once at once |
| `RandomizedDelaySec=` | add a random delay in [0, span) to each elapse |
| `FixedRandomDelay=` | with `yes` the random delay is the same for the same timer on the same machine (derived from the unit name and `/etc/machine-id`) |
| `AccuracySec=` | accepted; the launch_daemon may elapse up to this late (default 1 min) to coalesce wake-ups, or exactly on time |
| `RemainAfterElapse=` | default `yes`: a timer with no further elapse stays `active` (elapsed); `no` makes it `inactive` |
| `WakeSystem=` | accepted, logged as not applied |
| `Unit=` | the service to start |

- Several keys may be given (and repeated); the timer elapses at the
  earliest of all the next times they give. An empty value of a key
  resets that key's list (drop-in semantics, as Phase 1 does for lists).
- Monotonic keys use the monotonic clock; `OnCalendar=` uses the wall
  clock and follows changes of it (a clock step re-computes the next
  elapse; `clock_settime` and time zone changes).
- `Persistent=` stores the time of the last trigger in
  `/var/lib/launch_daemon/timers/<timer unit>` (created as needed); the
  file's content and format are the implementation's.

### Calendar events

`[DayOfWeek] [Year-Month-Day] [Hour:Minute[:Second]] [TimeZone]`

- **Fields**: each date or time field is `*` (any), a number, a list
  `a,b,c`, a range `a..b`, or a start with a repetition `a/n` (`a`,
  `a+n`, `a+2n` ... within the field's range; `*/n` starts at the field's
  lowest value). Lists may mix the forms.
- **Day of week**: English names, three-letter (`Mon`) or full
  (`Monday`), case-insensitive, as a list and/or ranges `Mon..Fri`. The
  event matches only on those days. Omitted: any day.
- **Date**: `Year-Month-Day`, or `Month-Day` (any year). Omitted: `*-*-*`.
  `Month~Day` counts the day from the end of the month (`~1` is the last
  day, `~7` a week before). A two-digit year `YY` means `20YY`.
- **Time**: `Hour:Minute` or `Hour:Minute:Second`; seconds default to
  `00`; omitted time is `00:00:00`. Seconds may have a fraction
  (`00:00:00.5`). 
- **Time zone**: `UTC` or an IANA name (`Europe/Madrid`) at the end;
  without one the local time zone. An event that falls in a skipped local
  hour (DST) elapses at the first existing time after it; one in a
  repeated hour elapses once.
- **Shorthands** (the whole value): `minutely` = `*-*-* *:*:00`,
  `hourly` = `*-*-* *:00:00`, `daily` = `*-*-* 00:00:00`, `weekly` =
  `Mon *-*-* 00:00:00`, `monthly` = `*-*-01 00:00:00`, `quarterly` =
  `*-01,04,07,10-01 00:00:00`, `semiannually` = `*-01,07-01 00:00:00`,
  `yearly` and `annually` = `*-01-01 00:00:00`.
- An invalid expression fails the timer unit with the expression in the
  reason. An expression with no future event (`2001-01-01`) leaves the
  timer with no elapse from it.
- The next elapse is the earliest time strictly after the reference
  (now, or the last trigger) that matches every field.

### Timers: results

Implementation (`src/servers/launch/units/`):

- `Calendar.{h,cpp}`: parses expressions (`a..b/n` is accepted too) and
  computes the next elapse by walking the local calendar. Time zones are
  read from TZif files (tzfile(5)): the transitions, then the footer's TZ
  string rule (tzset(3)). No `TZ` variable or libc time zone state is
  touched, so it is thread-safe. The local zone is `/etc/localtime`, UTC
  without one. A repeated local time maps to its first occurrence, a
  skipped one to the moment of the skip.
- `TimerUnit.{h,cpp}`: the `[Timer]` keys and the next elapse. Monotonic
  deadlines are on `CLOCK_BOOTTIME`. A deadline at or before the last
  trigger counts as elapsed; `OnUnitActiveSec=` counts from the service's
  last start (or trigger), `OnUnitInactiveSec=` from its last stop.
  The `Persistent=` stamp holds the time of the last trigger in
  microseconds. The `FixedRandomDelay=` delay is FNV-1a (64 bit) with the
  splitmix64 finalizer over `<machine-id>\n<unit name>`, modulo the span.
  `TriggerLimitIntervalSec=` and `TriggerLimitBurst=` are read from
  `[Timer]`; the burst defaults to 200 for timers too. `AccuracySec=` is
  parsed; elapses are on time.
- `UnitLoader`: `.timer` units know their service (`Unit=` with
  specifiers, or the timer's name); default dependencies as above, and a
  timer in the transaction with `timers.target` is added to its wants.
- `UnitManager`: the monitor thread also polls a `CLOCK_BOOTTIME` timerfd
  (earliest monotonic elapse), a `CLOCK_REALTIME` timerfd with
  `TFD_TIMER_CANCEL_ON_SET` (earliest calendar elapse, always armed so a
  clock step reports `ECANCELED`) and an inotify watch on `/etc` for
  `localtime`. On each turn it updates the active timers under the
  manager's lock, triggers the due ones and re-arms both timerfds. A
  trigger starts the service in a thread of its own: the units it pulls
  in that belong to the boot transaction are waited for, the others are
  started in their order, then the service (skipped while it is starting,
  active or stopping). The services timers start, and what they pull in,
  get runtimes without a boot job when they are not in the transaction.
  `StartUnit()` does nothing for a unit that is already starting or
  active.

Tested (2026-12-09) with `launch_unit_test` on the host (x86_64, glibc):
581 checks, 0 failed (308 of them for timers), also under
AddressSanitizer and UndefinedBehaviorSanitizer:

- parsing: 33 valid expressions (every shorthand, lists, ranges,
  repetitions, `~`, fractions, two-digit years, zones), 24 invalid ones
  with their error text;
- next elapses in UTC: every shorthand, strictly-after, `~1`/`~7` month
  ends, February 29 (2100 skipped), weekday filters (`Fri *-*-13`,
  `Mon..Fri`, `Sat..Mon`), repetitions, ranges, fractional seconds, no
  future event;
- time zones: offsets of 10 zones (Europe/Madrid, America/New_York,
  Australia/Sydney, Europe/Dublin, Asia/Kolkata, Pacific/Chatham,
  America/Sao_Paulo, Africa/Casablanca, America/St_Johns, UTC) against
  glibc's `localtime_r()` every 3 days, 1 hour and 7 s from 1971 to 2099, no
  difference; local-to-UTC round trips; `UTC` against `Europe/Madrid`; the
  local zone from a test root's `/etc/localtime`;
- DST in Europe/Madrid on 2026-03-29 (02:30 elapses at the skip, 03:00
  CEST; every minute of the skipped hour elapses once) and 2026-10-25
  (02:30 elapses once, at 02:30 CEST; `hourly` skips the repeated 02:00),
  and the April change in Australia/Sydney;
- timer units: `OnActiveSec=`, `OnBootSec=` (also when already passed),
  `OnStartupSec=`, `OnUnitActiveSec=`, `OnUnitInactiveSec=`, empty resets,
  `Unit=`, template instances, `WakeSystem=` noted, invalid values, a
  wall clock step back, `Persistent=` in a test root (catch-up once after
  a missed event, none without one or without `Persistent=`), random
  delays in range and spread, fixed delays stable per name and machine
  id, trigger limits, default dependencies and `timers.target`;
- a timer of 200 ms on the real clocks elapsing and starting a oneshot
  service through `spawn_process()`.

Not verified: `UnitManager.cpp` compiles against the tree's headers
(syntax check) but the launch_daemon was not built into an image or
booted, so the monitor thread, the timerfds, the inotify watch, the
status file and starting services from an elapse inside the
launch_daemon were not run (no QEMU run).

## Sockets (`[Socket]`)

| Key | Meaning |
|-----|---------|
| `ListenStream=` | a stream socket: an absolute path (Unix), `@name` (abstract Unix), a port number (IPv6 any address with IPv4 mapped, or IPv4 any where there is no IPv6), `address:port` (IPv4), `[address]:port` (IPv6, `%interface` allowed) |
| `ListenDatagram=` | a datagram socket, same address forms |
| `ListenSequentialPacket=` | a sequential-packet Unix socket (path or `@name`) |
| `ListenFIFO=` | a named pipe at the path, created if missing |
| `Accept=` | `no` (default): the service gets the listening sockets. `yes`: each connection starts one instance of the template service `<prefix>@.service`, instance `<n>` counting from 0, with the connection as its only socket |
| `MaxConnections=` | with `Accept=yes`: at most this many instances at a time (default 64); more connections are accepted and closed |
| `Service=` | the service to start (`Accept=no` only) |
| `SocketUser=`, `SocketGroup=`, `SocketMode=` | owner and mode of Unix socket and FIFO files (mode default 0666) |
| `DirectoryMode=` | mode of parent directories created for them (default 0755) |
| `RemoveOnStop=` | remove the socket files and FIFOs when the unit stops (default no) |
| `Symlinks=` | symbolic links to the first Unix socket path, created at start, removed at stop |
| `Backlog=` | listen backlog (default `SOMAXCONN`) |
| `BindIPv6Only=` | `default`, `both`, `ipv6-only` for port-only addresses; a boolean is accepted too, as unit files in the wild use it (`BindIPv6Only=yes`): true (`yes`, `true`, `on`, `1`) means `ipv6-only`, false (`no`, `false`, `off`, `0`) means `both` |
| `ReusePort=`, `FreeBind=`, `Transparent=`, `Broadcast=`, `KeepAlive=`, `NoDelay=`, `PassCredentials=`, `PassSecurity=`, `ReceiveBuffer=`, `SendBuffer=`, `Mark=`, `IPTOS=`, `IPTTL=`, `Priority=` | the matching socket options |
| `FileDescriptorName=` | the name of this unit's descriptors (default the unit's name) |
| `BindToDevice=` | bind to that network interface |

- The sockets are created and bound when the socket unit starts (before
  any service that needs them) and stay open across service restarts.
  A bind failure fails the socket unit.
- `Accept=no`: when one of the sockets has activity (readable, or a
  pending connection) and the service is not starting or active, the
  service is started. While it runs, the launch_daemon does not watch
  those sockets; when it stops, watching resumes (and a socket that is
  still readable triggers again).
- Passing: the service's main process gets the sockets of every socket
  unit that names it (ordered by socket unit name, then by the order of
  the `Listen*=` lines) as descriptors 3, 4, ... with `FD_CLOEXEC`
  clear, and the environment `LISTEN_FDS=<count>`,
  `LISTEN_PID=<its own PID>`, `LISTEN_FDNAMES=<name:name:...>`. Only the
  main process (`ExecStart=`) gets them, not `ExecStartPre=` and the
  others. A service started directly (in the transaction, or by
  `unitctl`) gets them too, when its socket units are active.
- `Accept=yes`: the launch_daemon accepts each connection and starts an
  instance with `LISTEN_FDS=1`, the connection as descriptor 3, and
  `REMOTE_ADDR=` / `REMOTE_PORT=` for IP connections. The instance is
  removed when it stops.
- `[Sandboxed]` services get their descriptors through runsc's
  `--pass-fd` with `LISTEN_PID=1` (LAUNCH-DAEMON-GVISOR.md, G5); until
  G5 a sandboxed service with socket units fails with "socket activation
  is not supported for [Sandboxed] units yet".

### Sockets: results

Implementation (`src/servers/launch/units/`):

- `SocketUnit.{h,cpp}`: the `[Socket]` keys, the `Listen*=` addresses
  (kept in the order of the lines across the four keys), opening and
  closing, `Accept=yes` connections, the trigger limit, and the order of
  the passed descriptors. Values get specifier expansion, so a `%` in an
  address (`[fe80::1%%eth0]:80`) is written `%%`. Ports are 1-65535;
  only numeric IPv4 and IPv6 addresses are accepted. `Service=` with
  `Accept=yes`, and `Accept=yes` with datagram sockets or FIFOs, are
  configuration errors. A stale socket file at a path is removed before
  the bind; parent directories that are created get `DirectoryMode=`.
  `SocketMode=`, `SocketUser=` and `SocketGroup=` are applied to the file
  after the bind (before `listen()`); without `SocketGroup=` the group is
  left as created. `BindIPv6Only=default` leaves the kernel's setting
  (`net.ipv6.bindv6only`), `both` and `ipv6-only` set `IPV6_V6ONLY`; a
  boolean (the words `parse_bool()` accepts) is stored as `ipv6-only`
  when true and `both` when false; a port alone falls back to IPv4 any when the system has no IPv6.
  `BindToDevice=` and `BindIPv6Only=` that the kernel refuses fail the
  unit like a bind failure; the other socket options are logged when
  refused. IP stream sockets get `SO_REUSEADDR`. FIFOs are opened read
  and write. `FileDescriptorName=` is at most 255 printable characters
  without `:`. An `Accept=yes` instance gets `LISTEN_FDNAMES` set to the
  socket unit's `FileDescriptorName=`; an IPv4-mapped peer address is
  given as IPv4 in `REMOTE_ADDR`.
- `ServiceExec`: `pass_descriptors()` sets `LISTEN_FDS` and
  `LISTEN_FDNAMES` and replaces such variables from `Environment=`;
  `spawn_process()` moves the descriptors and its status pipe above
  `2 + count` in the child, sets up standard input and output, then
  `dup2()`s them to 3, 4, ... (which clears `FD_CLOEXEC`) and writes the
  child's PID (`getpid` system call) into a `LISTEN_PID=` buffer prepared
  before the clone, so nothing is allocated after it.
- `UnitLoader`: `.socket` units know their service (`Service=` with
  specifiers, the socket's name, or the template); default dependencies
  as above, `sockets.target` wants the transaction's socket units, and a
  service of the transaction is ordered after the `Accept=no` socket units
  that name it. `Forget()` drops the units of removed instances.
- `UnitManager`: socket units are set up with timers (`_SetUpTriggers()`):
  a socket whose service cannot be loaded, is masked or is provided fails
  when it starts. Starting opens the sockets under the manager's lock;
  stopping (or the trigger limit) closes them. The monitor thread polls
  the sockets of active `Accept=no` units whose service is not starting,
  active or stopping (a state change of that service wakes it), and those
  of active `Accept=yes` units; activity starts the service as a timer's
  elapse does. Every `ExecStart=` process of a service gets copies of the
  descriptors of its active socket units. `Accept=yes` connections are
  accepted without blocking; each instance gets a runtime of its own, its
  connection is closed in the launch_daemon once its start is done, and
  the runtime (and its loaded unit) is removed when it stops. A main
  process that exits while its unit is still starting is now handled once
  the unit is active (before, a short `Type=simple` process could leave
  its unit active without a process).

Tested (2026-12-09) with `launch_unit_test` on the host (x86_64, glibc):
912 checks, 0 failed (331 of them for sockets), also under
AddressSanitizer and UndefinedBehaviorSanitizer:

- addresses: 13 valid forms (paths, abstract names, ports, IPv4, IPv6
  with and without an interface, datagram, sequential packet, FIFO) and
  23 invalid ones with their error text, the 108-byte path limit;
- configuration: defaults, line order across the `Listen*=` keys and
  empty resets, `Service=` with a specifier, instance and `Accept=yes`
  services, 27 invalid values with their error text, user and group
  names and numbers;
- opening in a test directory: a Unix stream, datagram, abstract
  sequential-packet and abstract stream socket, TCP on 127.0.0.1, a port
  alone, a FIFO and UDP on `[::1]`, checking type, family, listening
  state, close-on-exec in the launch_daemon, mode 0640, owner and group,
  parent directory mode 0750, `Symlinks=`, `ReusePort=`, `KeepAlive=`,
  `NoDelay=`, `ReceiveBuffer=`, `PassCredentials=`, `BindIPv6Only=`
  (`both` and `ipv6-only`), `[::1%%lo]` and an unknown interface,
  `BindToDevice=lo`; a bind on a port in use fails the unit and leaves
  nothing open; a FIFO path that is a file, a parent that is a file;
  `RemoveOnStop=` and its absence (the next start binds again);
  `SocketUser=nobody` refused by the kernel without root (with root, the
  owner is checked);
- passing: two socket units, three descriptors, ordered by unit name
  against descriptor numbers; a `/bin/sh` child sees `LISTEN_FDS=3`,
  `LISTEN_PID` equal to `$$`, `LISTEN_FDNAMES`, an `Environment=LISTEN_FDS`
  replaced, sockets on 3 and 4 and the FIFO on 5 (`/proc/$$/fd`, inode
  numbers equal to the launch_daemon's), nothing on 6; no variables and
  no descriptors without sockets; an exec failure still reported;
- `Accept=no`: a connection makes the listening socket readable, the
  test program run again as the service accepts it on descriptor 3; a
  service that exits without accepting leaves it readable; the trigger
  limit;
- `Accept=yes`: instances `echo@0`, `echo@1`, `echo@2`, `MaxConnections=2`
  (the third connection closed), the connection as descriptor 3 of the
  instance with `LISTEN_FDS=1`, `REMOTE_ADDR`/`REMOTE_PORT` checked against
  the client, the connection closed when the instance exits, a Unix
  connection without `REMOTE_ADDR`, the trigger limit closing a
  connection;
- the loader: services, default dependencies, `sockets.target`, ordering
  of a service after its socket unit, `Forget()`.

Not verified: `UnitManager.cpp` compiles against the tree's headers
(syntax check, with a stub `sd-bus.h`) but the launch_daemon was not built
into an image or booted, so the monitor thread's socket watching,
triggering services, creating and removing `Accept=yes` instances, the
late-exit handling and the `[Sandboxed]` refusal were not run (no QEMU
run). The image's own socket units (those not provided) are now opened
at boot; which of them work under the launch_daemon was not checked.

## Paths (`[Path]`)

| Key | Triggers when |
|-----|---------------|
| `PathExists=` | the path exists |
| `PathExistsGlob=` | a file matching the glob exists |
| `PathChanged=` | the file is closed after being written, or created, deleted, moved or its attributes change |
| `PathModified=` | as `PathChanged=`, and also on every write |
| `DirectoryNotEmpty=` | the directory has at least one entry |
| `MakeDirectory=` | create the watched directories at start (default no), with `DirectoryMode=` (default 0755) |
| `Unit=` | the service to start |

- Several conditions may be given; any one triggers.
- When the path unit starts, `PathExists=`, `PathExistsGlob=` and
  `DirectoryNotEmpty=` are checked at once and trigger if they hold.
- A path that does not exist yet is watched through its nearest existing
  parent, so creating it (or a directory on the way to it) is noticed.
- After the service stops, the state conditions are checked again and
  trigger again if they still hold.

### Paths: results

Implementation (`src/servers/launch/units/`):

- `PathUnit.{h,cpp}`: the `[Path]` keys, watching with inotify(7), the
  trigger limit. `PathWatcher` is one inotify instance for every path
  unit; watches of the same inode share its descriptor (`IN_MASK_ADD`,
  counted users, removed with the last). Each condition watches the
  nearest existing directory on the way to its path (the parent once the
  path exists) for that entry being created, deleted or moved, and the
  directory itself going; that watch moves down or up as directories are
  created or removed. After adding a watch the location is looked up
  again, so a path created meanwhile (`mkdir -p`) is not missed. The path
  itself is watched too: for `PathChanged=` close-after-write, attributes
  and, for a directory, entries created, deleted or moved; `PathModified=`
  adds every write (`IN_MODIFY`); `DirectoryNotEmpty=` and
  `PathExistsGlob=` entries that appear. `PathChanged=` and
  `PathModified=` also fire when their path is created, deleted, moved,
  or appears or goes with a directory above it. `PathExistsGlob=` watches
  the directories before the first component with wildcards and is
  evaluated with glob(3); wildcards in a directory component are only
  noticed through that directory. An `IN_Q_OVERFLOW` re-arms every active
  path unit: state conditions that hold fire, and `PathChanged=` and
  `PathModified=` fire when their path appeared, went or is another file
  (device and inode) than before. Values get specifier expansion and
  must be absolute; an empty value resets that key's conditions; a unit
  without conditions is a configuration error. `MakeDirectory=` creates,
  with `DirectoryMode=` (umask not applied), the directory of each
  `DirectoryNotEmpty=`, the watched directory of each `PathExistsGlob=`,
  and the parent directory of the other paths; a failure fails the unit.
  `TriggerLimitIntervalSec=` and `TriggerLimitBurst=` are read from
  `[Path]` (burst 0 or interval 0: no limit).
- `UnitLoader`: `.path` units know their service (`Unit=` with
  specifiers, or the path unit's name); default dependencies as above, and
  a path unit in the transaction with `paths.target` is added to its
  wants.
- `UnitManager`: path units are set up with timers and sockets
  (`_SetUpTriggers()`); the inotify descriptor is one more slot of the
  monitor thread's poll. Starting a path unit (`MakeDirectory=`, then the
  watches) marks it for a check of its state conditions; so do the end of
  a trigger's start and its service reaching `inactive`, `exited`,
  `failed`, `stopped` or `skipped`. The check runs on the monitor thread
  once the service is not starting, active or stopping. A condition that
  fires while the service is starting, active or stopping is dropped and
  not counted for the trigger limit; otherwise it counts, and the service
  starts as a timer's elapse does. The trigger limit, and stopping the
  path unit, remove its watches.

Tested (2026-12-09) with `launch_unit_test` on the host (x86_64, glibc
2.43, Linux 7.0, `/tmp` on tmpfs): 1239 checks, 0 failed (327 of them for
paths), also under AddressSanitizer and UndefinedBehaviorSanitizer:

- configuration: line order across the keys, empty resets, `//` and a
  trailing `/`, glob directories, specifiers, instances, the service from
  `Unit=`, 11 invalid values with their error text;
- each condition in a test directory, with the events that must not
  fire it: `PathExists=` (another name, writes, removal; a rename onto the
  name fires), `PathExistsGlob=` (`job-[0-9]*.conf` against non-matching
  names and a directory; a rename into the directory), `PathChanged=`
  (reading and unclosed writes do not fire; close after a write, `chmod`,
  rename away, create, delete and rename back do), `PathModified=` (each
  write), `DirectoryNotEmpty=` (a file and a subdirectory; a file at the
  path), two conditions of one unit;
- a path three directories below the nearest existing one, created one
  level at a time and with `mkdir -p` at once; removed back up level by
  level and with `rm -rf`; a file in the way; `PathChanged=` when a
  directory above it is removed;
- a watched directory removed and created again (empty, and with an entry
  at once), moved away and back, the moved-away directory no longer
  watched;
- `MakeDirectory=` with `DirectoryMode=0750` (under umask 022) and the
  default 0755 (under umask 077), existing directories left alone, a file
  in the way failing the start, nothing created without it;
- re-triggering: a flag present before the start, a oneshot service
  (`spawn_process()`) that leaves it runs again after each stop, one that
  removes it does not; a spool directory emptied one entry per run;
- the trigger limit: burst 3 in 2 s, spaced triggers, the default 200, no
  limit with 0, a held condition whose service leaves it failing on the
  sixth trigger with burst 5;
- an `IN_Q_OVERFLOW` (more creations than `max_queued_events`): the
  `PathExists=` created and the `PathChanged=` file replaced during the
  overflow fire, an untouched `PathChanged=` does not, watching goes on;
- two units sharing a directory's watch, one's wider mask not firing the
  other, the watch kept until the last unit stops;
- the loader: services, default dependencies, `paths.target`, ordering.

Not verified: `UnitManager.cpp` compiles against the tree's headers
(syntax check, with a stub `sd-bus.h`) but the launch_daemon was not
built into an image or booted, so the monitor thread's inotify slot, the
checks after a service stops, starting services from a path unit and
the status file were not run (no QEMU run). The image's own path units
(those not provided) are now started at boot; which of them work under
the launch_daemon was not checked. Known limit: a rename of a directory
above the watched ones is not noticed (the watches stay on the moved
directories) until an event of those directories or a queue overflow
moves them.

## Reload

- `ExecReload=`: `unitctl reload <unit>` runs its commands in order, as
  `ExecStartPost=` does (with `$MAINPID`), and waits for them
  (`TimeoutStartSec=` bounds it). A failing command fails the reload,
  not the unit. A unit without `ExecReload=` cannot be reloaded (error).
- `Type=notify-reload`: reload sends `ReloadSignal=` (default SIGHUP) to
  the main process and waits for `RELOADING=1` and then `READY=1` on the
  notify socket.
- While reloading, the unit's state is `reloading` in the status file.
- SIGHUP to the launch_daemon re-reads unit files, drop-ins and
  `launch_units.conf`. It changes what later starts, restarts and
  triggers use; running services are not touched and not reloaded.

## unitctl

A command-line tool installed as `/system/bin/unitctl` (or the tree's
equivalent bin directory) that talks to the running launch_daemon:

| Command | Does |
|---------|------|
| `unitctl list` | one line per unit: name, state, main PID |
| `unitctl status <unit>` | state, main PID, since when, the reason of a failure, the trigger's next elapse, the keys not applied |
| `unitctl start <unit>` | starts the unit (with what it requires), as a transaction |
| `unitctl stop <unit>` | stops the unit and the units that require it (as Phase 1's explicit stop) |
| `unitctl restart <unit>` | stop, then start |
| `unitctl reload <unit>` | reload (above) |
| `unitctl daemon-reload` | the same as SIGHUP to the launch_daemon |
| `unitctl security status` | the sandboxes of the machine for `[Sandboxed]` units: runsc and its version, whether KVM is usable (and why not), the mode a start gets now with its label, and the running `[Sandboxed]` units per mode ([LAUNCH-DAEMON-GVISOR.md](LAUNCH-DAEMON-GVISOR.md), "unitctl security") |
| `unitctl security list` | one line per running `[Sandboxed]` unit: name, mode, label, PID, vPID |
| `unitctl sc-service <unit>` | one unit's sandbox: whether it is in `[Sandboxed]`; running: mode, label, PID, vPID, since when, and the reason of a fallback; otherwise the mode of its next start |

- The launch_daemon listens on a Unix stream socket in
  `/run/launch_daemon/` with mode 0600, owned by root; it checks the
  peer's credentials and refuses commands that change units from any
  user but root. `list`, `status` and the read-only security commands are
  allowed to every user only if the socket is made readable to them (it
  is not by default).
- The protocol is the implementation's; it does not need to stay stable
  between versions of the tree.
- Exit status: 0 on success, 1 on failure with the reason on stderr, 2
  for a usage error, 3 for `status` of a unit that is not `active`.
- Commands wait for the job to finish (started, stopped or failed);
  `--no-block` returns once it is queued.

## Reload and unitctl: results

Implementation:

- `src/servers/launch/units/ControlProtocol.{h,cpp}`: the wire format,
  unitctl's command line, exit statuses and output. A request is one line
  of at most 1024 bytes, `unitctl1` TAB command TAB unit TAB flags LF
  (flags empty or `no-block`); the unit name is checked (printable ASCII,
  no white space or `/`, at most 255 bytes, a type after the last `.`).
  A reply is lines of TAB separated fields with backslash escapes
  (`\\`, `\t`, `\n`, `\xHH` for other control characters): `unit` name
  state pid since next path triggers reason, `note` text (a key not
  applied, of the unit before it), and one final `ok` or `error` line with
  a message. The security commands (G7 of LAUNCH-DAEMON-GVISOR.md) are
  `security-status`, `security-list` and `sc-service` on the wire and add
  the records `security`, `machine`, `running` and `sandbox`
  (`ControlProtocol.h`). Fields are cut to fixed limits (reason 1024 bytes, 64 notes
  of 512 bytes), so each line stays under 16 KiB; the client refuses
  replies over 8 MiB. Times are `CLOCK_REALTIME` microseconds and are
  printed in UTC.
- `src/servers/launch/units/ControlServer.{h,cpp}`: the socket
  `/run/launch_daemon/control`, bound by the launch_daemon (root) and
  given mode 0600 after the bind. One thread accepts connections; each
  connection is served by a thread of its own (at most 32 at a time,
  further ones get an error and are closed). The peer's credentials come
  from `SO_PEERCRED`; `start`, `stop`, `restart`, `reload` and
  `daemon-reload` from a uid other than 0 are refused ("permission
  denied"). The request must arrive within 5 s and the reply be taken
  within 10 s (non-blocking I/O with `poll()`), otherwise the connection
  is closed; a slow client blocks neither the monitor thread nor other
  clients.
- `UnitManager`:
  - `list`: every unit with a runtime (the boot transaction, what
    triggers pull in, what unitctl started).
  - `status`: state, main PID, since when (the last change of state),
    the reason, a timer's next elapse, the triggered service, the unit
    file, and the keys not applied: the sandboxing and resource keys of a
    service outside a sandbox, those `GvisorBundle` reports as not applied
    for a `[Sandboxed]` one, and the notes of trigger units. A unit
    without a runtime is reported from its file (`inactive`, or
    `provided`); an unknown one is an error.
  - `start`: loads the unit and its `Transaction()` and `Ordering()` with
    the current loader. Units without a runtime get one; the units are
    started in order as a trigger does, waiting for boot jobs that have
    not run. Units of the closure that are inactive, stopped or failed
    are started again, and so is the target unless it is active. Masked,
    missing and provided units are refused. The reply reports `started`,
    `ran and exited` (oneshot), `skipped: <reason>`, or the failure.
  - `stop`: the unit plus, recursively, the units whose `Requires=`,
    `BindsTo=`, `Requisite=` or `PartOf=` name it. They are stopped with
    the existing `_StopUnit()`, the dependants first (reverse start
    order). Each stop is waited for, then its `stopRequested` is cleared,
    so the unit can be started again (also by its triggers).
  - `restart`: that stop, then a start of the unit, then a start of the
    dependants that were active or starting before.
  - Waiting: these commands run in the connection's thread and reply when
    the job is done. With `--no-block` the checks are made and the job is
    started in a detached thread; the reply is "queued".
  - `daemon-reload` and SIGHUP (written to the launch_daemon's stop pipe
    and handled by its thread): a new `UnitLoader` reads
    `launch_units.conf`, then every unit with a runtime, outside the
    manager's lock. Under the lock it replaces the loader; each runtime
    gets its new unit as `nextUnit`, and `StartUnit()` takes it over at the
    next start (explicit, trigger, or `OnFailure=`). Running units keep
    their `Unit`. Earlier loaders are kept until the launch_daemon exits,
    because their units may still be in use. Exceptions: trigger units
    and `Accept=yes` instances keep the configuration they had at boot;
    a unit whose new file makes it an alias of another unit is left as it
    is; the closure and ordering that a trigger starts are still the ones
    computed at boot. A start of a unit whose file went or that became
    masked fails; a unit that became provided is marked `provided`.
- Reload (`unitctl reload`): only an active service with `ExecReload=` or
  `Type=notify-reload` (otherwise an error, and the unit is untouched).
  While it runs, the status file and unitctl show `reloading` (a flag;
  the state stays `active`, so restarts and triggers treat the unit as
  active). `Type=notify-reload`: `ReloadSignal=` (default SIGHUP; names
  with or without `SIG`, numbers, `RTMIN+n`, `RTMAX-n`) goes to the main
  process through `_KillUnit()`, which for `[Sandboxed]` units uses
  `gvisor_kill`. The reload then waits for `RELOADING=1` followed by
  `READY=1` on the notify socket. The `ExecReload=` commands of either
  kind run afterwards, in order, through `run_exec_lines()`
  (`ServiceExec`, also used for `ExecStartPre=`, `ExecStartPost=`,
  `ExecStop=`, `ExecStopPost=` now), with `$MAINPID`, on the host for
  `[Sandboxed]` units (logged). `TimeoutStartSec=` bounds each command
  and the whole reload. A failure ends the reload with its reason; the
  unit stays active. A reload uses the configuration the unit was
  started with, not that of a later daemon-reload.
- `src/bin/unitctl.cpp`: `main()` calls `unitctl_main()`; built with
  `Application()` in `src/bin/CMakeLists.txt` and installed with the
  other commands of `BIN_COMMANDS` (`build/profiles/bin.cmake`, `/bin`
  of the image). A name without a known unit type gets `.service`.
  `--no-block` is a usage error for `list` and `status`. For `status`,
  `reloading` counts as active (exit 0).

Tested (2026-12-10) with `launch_unit_test` on the host (x86_64, glibc,
Linux 7.0): 1505 checks, 0 failed (the 1239 earlier ones included), also
under AddressSanitizer and UndefinedBehaviorSanitizer. 266 checks are new:

- protocol: request round trips for every command, 13 malformed requests
  with their error text (no LF, over 1024 bytes, magic, field count,
  unknown command, bad unit names, unit given to `list`, flags, control
  characters, NUL); field escapes and 5 invalid ones; reply round trips
  with notes; 12 malformed replies; cutting of long fields (every line
  within the limit, 64 notes, no split UTF-8 sequence);
- command line: commands, `--no-block` in any position, `--help`, `--`,
  9 usage errors, `.service` added; exit statuses (3 for each state but
  `active` and `reloading`); durations, UTC timestamps, the `list` table
  and the `status` text;
- client against a fake server in a test directory: the socket is a
  socket of mode 0600 owned by the test's user; with the default
  privileged uid 0, `start` and `daemon-reload` from the (non-root) test
  are refused with "permission denied" and never reach the handler, while
  `list` and `status` work; peer pid, uid and gid reach the handler;
  outputs and exit statuses 0, 1, 2 and 3; usage errors never connect;
  an unreachable socket; `--no-block` returns at once while a blocking
  start waits for the handler (300 ms); malformed raw requests get an
  error and the server goes on; a request without LF is closed without
  a reply; a client that sends nothing is closed after the request
  timeout while others are served at once; a client that does not read a
  3 MB reply is cut off after the reply timeout, others meanwhile served;
  a reader that does read gets all 50000 units; `Stop()` ends idle
  connections at once and removes the socket; `MaxConnections` refusal;
- `ExecReload=` through `spawn_process()`: order and `$MAINPID`, `-`
  ignoring a failure, exit status and signal in the failure, a missing
  program, the overall deadline and the per-command timeout killing a
  `sleep 5`, an empty reset; `ReloadSignal=` names; the keys not applied.

Checked by compiling only (`-fsyntax-only`, the flags of
`generated.amd64/compile_commands.json`): `UnitManager.cpp`,
`LaunchDaemon.cpp`, `ServiceExec.cpp`, `ControlProtocol.cpp`,
`ControlServer.cpp`, `DBusClient.cpp` and `unitctl.cpp`, no warnings.
Since 2026-12-11 `UnitManager.cpp` includes no systemd header (the
`BusName=` check uses `DBusClient`, LAUNCH-DAEMON-UNITS.md), so no stub
is needed for it; the syntax checks of the socket and path results above
were made with a stub `sd-bus.h` before that change.

Not verified: the launch_daemon and unitctl were not built into an image
or booted (no QEMU run). So none of these ran inside the launch_daemon:
the control socket, the handlers in `UnitManager` (start transactions,
stop sets, restart, reload), the `Type=notify-reload` handshake, the
`reloading` state in the status file, daemon-reload and SIGHUP. Known
limits: a trigger unit (`.timer`, `.socket`, `.path`) that was not part
of the boot cannot be started by unitctl (it fails with "was not set
up"); a command that waits for a job holds its connection thread, so at
most 32 commands wait at once.

