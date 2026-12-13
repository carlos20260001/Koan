# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.
#
# Only the systemd unit support is built here: the parser, loader,
# conditions and process execution use the C++ standard library and POSIX,
# so the test runs on the build host without Nexus. The other tests of this directory are Jam's.

set(_UNITS "${CMAKE_SOURCE_DIR}/src/servers/launch/units")

add_executable(launch_unit_test
	units/launch_unit_test.cpp
	"${_UNITS}/Calendar.cpp"
	"${_UNITS}/ControlProtocol.cpp"
	"${_UNITS}/ControlServer.cpp"
	"${_UNITS}/DBusClient.cpp"
	"${_UNITS}/GvisorBundle.cpp"
	"${_UNITS}/PathUnit.cpp"
	"${_UNITS}/SandboxMode.cpp"
	"${_UNITS}/SocketUnit.cpp"
	"${_UNITS}/TimerUnit.cpp"
	"${_UNITS}/UnitFile.cpp"
	"${_UNITS}/UnitLoader.cpp"
	"${_UNITS}/UnitConditions.cpp"
	"${_UNITS}/ServiceExec.cpp"
)
target_include_directories(launch_unit_test PRIVATE "${_UNITS}")
target_link_libraries(launch_unit_test PRIVATE pthread)
add_test(NAME launch_unit_test COMMAND launch_unit_test)
