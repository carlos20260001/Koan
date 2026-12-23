/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef MEDIA_KIT_DEFAULT_H
#define MEDIA_KIT_DEFAULT_H


#include <SupportDefs.h>


/*!	Points the Media Kit's default output (or input) at the PipeWire media
	add-on's node that follows PipeWire's default sink (or source), so that
	the programs playing through the Media Kit go where everything else
	does. Does nothing when it already points there.
*/
status_t follow_pipewire_default(bool output);


#endif	// MEDIA_KIT_DEFAULT_H
