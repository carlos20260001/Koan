# air/OS's launch_daemon (Haiku's, with air/OS changes). VitruvianOS has no
# launch_daemon: under systemd, janus answers the launch daemon port for the
# system daemons and janus_session does it for a login's servers, and the
# launch_daemon is not started (two answers to B_LAUNCH_DAEMON_PORT_NAME
# would race, PORTING.md M9-W3).
#
# It is the init daemon of the other boot: GRUB's "launch_daemon" entry
# runs launch_init as PID 1 (linux/launch_init.c), which prepares the
# system without systemd and starts the launch_daemon; that one reads
# data/launch/linux/system (installed by build/profiles/data.cmake) and
# starts the system services, janus among them. janus answers the launch
# daemon port and runs the sessions there too, so the launch_daemon keeps a
# port of another name. systemd stays the default boot.
Server(
	launch_daemon

	SOURCES
	LaunchDaemon.cpp

	BaseJob.cpp
	Conditions.cpp
	Events.cpp
	FileWatcher.cpp
	Job.cpp
	Log.cpp
	NetworkWatcher.cpp
	SettingsParser.cpp
	Target.cpp
	Utility.cpp
	VolumeWatcher.cpp
	Worker.cpp

	# systemd unit files (docs/koan/LAUNCH-DAEMON-UNITS.md)
	units/Calendar.cpp
	units/ControlProtocol.cpp
	units/ControlServer.cpp
	units/DBusClient.cpp
	units/GvisorBundle.cpp
	units/PathUnit.cpp
	units/SandboxMode.cpp
	units/ServiceExec.cpp
	units/SocketUnit.cpp
	units/TimerUnit.cpp
	units/UnitConditions.cpp
	units/UnitFile.cpp
	units/UnitLoader.cpp
	units/UnitManager.cpp

	# init jobs
	AbstractEmptyDirectoryJob.cpp
	InitRealTimeClockJob.cpp
	InitSharedMemoryDirectoryJob.cpp
	InitTemporaryDirectoryJob.cpp

	# libmultiuser_utils.a in the Jam build
	../../bin/multiuser/multiuser_utils.cpp

	INCLUDES
	"${CMAKE_SOURCE_DIR}/src/bin/multiuser"
	"${CMAKE_CURRENT_SOURCE_DIR}/units"
	LIBS shared crypt
	RDEF LaunchDaemon.rdef
)

UsePrivateHeaders(launch_daemon app libroot shared storage support kernel
	system)

# PID 1 stage of the launch_daemon boot. libc only: libroot2 exits in a
# constructor until the Nexus module it loads is there.
add_executable(launch_init linux/launch_init.c)
target_compile_options(launch_init PRIVATE -Wall -Wextra)
# It has no resources, but SYSTEM_SERVERS packs every server's attribute
# placeholder (build/profiles/base.cmake), so give it an empty one.
add_custom_command(TARGET launch_init POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/apps_attrs_staging"
	COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/apps_attrs_staging/launch_init"
)
