/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SOUND_DEVICES_H
#define SOUND_DEVICES_H


#include <GroupView.h>
#include <String.h>


class Card;
class PipeWireAudio;


/*!	The sound server's outputs (or inputs) to choose from, and for the
	outputs the profile of each sound card (which of its connectors it
	drives: analog, HDMI, off...). The one chosen becomes the sound
	server's default, which every program uses; the Media Kit is pointed
	at the node that follows it, so its programs move too.
*/
class SoundDevices : public BGroupView {
public:
	static	SoundDevices*		Create(bool output);
									// NULL without a sound server
	virtual						~SoundDevices();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

private:
								SoundDevices(PipeWireAudio* audio,
									bool output);

			void				_Update();

			PipeWireAudio*		fAudio;
			bool				fOutput;
			BString				fShown;
				// what the cards show now, to rebuild them only on change
			Card*				fDevices;
			BView*				fProfilesTitle;
			Card*				fProfiles;
};


#endif	// SOUND_DEVICES_H
