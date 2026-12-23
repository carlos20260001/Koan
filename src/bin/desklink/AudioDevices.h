/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT license.
 */
#ifndef AUDIO_DEVICES_H
#define AUDIO_DEVICES_H


#include <vector>

#include <MediaDefs.h>
#include <String.h>


class PipeWireAudio;


/*!	The physical audio inputs and outputs (sound cards, HDMI audio, USB
	headsets and webcam microphones), and which of them are the defaults
	that applications use. With a PipeWire connection, they are PipeWire's
	sinks and sources and its defaults, which all programs use, the Media
	Kit's mixer included; without, the media server's physical nodes.
*/
class AudioDevices {
public:
			struct Device {
				media_node_id	node;
				int32			inputID;
					// destination ID of the node's input to use, or -1 for
					// the node as a whole
				BString			name;
				bool			isDefault;
				BString			pipeWireName;
					// node.name of a PipeWire sink or source, else empty
			};

								AudioDevices(PipeWireAudio* audio = NULL);

			status_t			GetOutputs(std::vector<Device>& devices);
			status_t			GetInputs(std::vector<Device>& devices);

			//! The names of the default output and input, if any
			bool				GetDefaultOutputName(BString& name);
			bool				GetDefaultInputName(BString& name);

			status_t			SetOutput(media_node_id node, int32 inputID);
			status_t			SetInput(media_node_id node);

			//! Makes a PipeWire sink or source the default for everyone
			status_t			SetPipeWireDefault(bool output,
									const char* name);

private:
			bool				_UsesPipeWire();
			status_t			_GetPipeWireDevices(bool outputs,
									std::vector<Device>& devices);
			status_t			_FollowPipeWireDefault(bool output);

			status_t			_GetDevices(bool outputs,
									std::vector<Device>& devices);

			PipeWireAudio*		fAudio;
};


#endif	// AUDIO_DEVICES_H
