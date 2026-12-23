/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "MediaKitDefault.h"

#include <MediaRoster.h>

#include <PipeWireNodes.h>


status_t
follow_pipewire_default(bool output)
{
	if (!BMediaRoster::IsRunning())
		return B_NO_INIT;

	status_t status;
	BMediaRoster* roster = BMediaRoster::Roster(&status);
	if (roster == NULL)
		return status;

	media_format format;
	format.type = B_MEDIA_RAW_AUDIO;
	live_node_info info[8];
	int32 count = 8;
	status = roster->GetLiveNodes(info, &count, output ? &format : NULL,
		output ? NULL : &format,
		output ? PIPEWIRE_DEFAULT_OUTPUT_NAME : PIPEWIRE_DEFAULT_INPUT_NAME,
		output ? (B_BUFFER_CONSUMER | B_PHYSICAL_OUTPUT)
			: (B_BUFFER_PRODUCER | B_PHYSICAL_INPUT));
	if (status != B_OK)
		return status;
	if (count < 1)
		return B_NAME_NOT_FOUND;

	media_node current;
	status = output ? roster->GetAudioOutput(&current)
		: roster->GetAudioInput(&current);
	if (status == B_OK) {
		bool same = current.node == info[0].node.node;
		roster->ReleaseNode(current);
		if (same)
			return B_OK;
	}

	return output ? roster->SetAudioOutput(info[0].node)
		: roster->SetAudioInput(info[0].node);
}
