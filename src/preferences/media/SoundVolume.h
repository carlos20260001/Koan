/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef SOUND_VOLUME_H
#define SOUND_VOLUME_H


#include <GroupView.h>


class BCheckBox;
class BSlider;
class BStringView;
class Card;
class PipeWireAudio;


/*!	The volume and mute of the sound server's default output (or input):
	what every program plays through (or records from), the Media Kit's
	mixer included. The Deskbar volume control changes the same output.
	When another device becomes the default, it shows that one's.
*/
class SoundVolume : public BGroupView {
public:
	static	SoundVolume*		Create(bool output);
									// NULL without a sound server
	virtual						~SoundVolume();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

private:
								SoundVolume(PipeWireAudio* audio,
									bool output);

			void				_Update();
			void				_ShowValue(int32 sliderValue);

			PipeWireAudio*		fAudio;
			bool				fOutput;
			uint32				fDeviceID;
			BSlider*			fSlider;
			BStringView*		fValue;
			BCheckBox*			fMute;
			bool				fDragging;
};


#endif	// SOUND_VOLUME_H
