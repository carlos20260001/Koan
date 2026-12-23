# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# The volume control: a Deskbar applet and a command in one file
# (RunnableAddOn). `desklink --add-volume` hands Deskbar its own path, and
# Deskbar loads it with load_add_on() and calls instantiate_deskbar_item(),
# which a plain executable cannot serve. The volume and the outputs are
# PipeWire's (the default output's, which all programs play to, the
# classic Media Kit's mixer included); without PipeWire, the Media Kit
# mixer's.
foreach(_lib media localestub)
	if(NOT TARGET ${_lib})
		message(STATUS "desklink: skipped, needs ${_lib}")
		return()
	endif()
endforeach()
find_package(PkgConfig REQUIRED)
pkg_check_modules(DESKLINK_PIPEWIRE REQUIRED libpipewire-0.3)

RunnableAddOn(desklink
	SOURCES
	desklink.cpp
	AudioDevices.cpp
	DeskButton.cpp
	MediaReplicant.cpp
	MixerControl.cpp
	VolumeControl.cpp
	VolumeWindow.cpp
	PipeWireAudio.cpp

	LIBS media localestub ${DESKLINK_PIPEWIRE_LINK_LIBRARIES}
	RDEF desklink.rdef SpeakerBox.rdef
)
UseMediaKit(desklink)
UsePrivateHeaders(desklink app interface locale media shared)
target_include_directories(desklink PRIVATE ${DESKLINK_PIPEWIRE_INCLUDE_DIRS})
target_compile_options(desklink PRIVATE ${DESKLINK_PIPEWIRE_CFLAGS_OTHER})
DoCatalogs("x-vnd.vos-desklink" bin/desklink)
