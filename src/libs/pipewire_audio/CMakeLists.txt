# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.

# The sound server's cards, outputs and inputs, their volume and mute and
# the default output and input, through libpipewire: what the Deskbar
# volume applet (desklink) and the Media preferences show and change; and
# pointing the Media Kit at the node that follows PipeWire's default.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
	pkg_check_modules(PIPEWIRE_AUDIO QUIET libpipewire-0.3)
endif()
if(NOT PIPEWIRE_AUDIO_FOUND OR NOT TARGET media)
	message(STATUS "pipewire_audio: skipped, needs libpipewire-0.3 and media")
	return()
endif()

AddOn(pipewire_audio STATIC
	SOURCES
	MediaKitDefault.cpp
	PipeWireAudio.cpp

	LIBS
	be
	media
	${PIPEWIRE_AUDIO_LINK_LIBRARIES}

	INCLUDES
	${PIPEWIRE_AUDIO_INCLUDE_DIRS}
)
set_target_properties(pipewire_audio PROPERTIES POSITION_INDEPENDENT_CODE ON)
UseMediaKit(pipewire_audio)
target_compile_options(pipewire_audio PRIVATE ${PIPEWIRE_AUDIO_CFLAGS_OTHER})
# what its users need: the header, and libpipewire at their link
target_include_directories(pipewire_audio INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(pipewire_audio INTERFACE ${PIPEWIRE_AUDIO_LINK_LIBRARIES})
