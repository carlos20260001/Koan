/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef OUTPUT_VOLUME_H
#define OUTPUT_VOLUME_H


#include <GroupView.h>


class BCheckBox;
class BSlider;
class BStringView;
class Card;
class PipeWireAudio;


/*!	The volume and mute of the sound server's default output: what every
	program plays through, the Media Kit's mixer included, and what the
	Deskbar volume control changes too.
*/
class OutputVolume : public BGroupView {
public:
	static	OutputVolume*		Create();
									// NULL without a sound server
	virtual						~OutputVolume();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

private:
								OutputVolume(PipeWireAudio* audio);

			void				_Update();
			void				_ShowValue(int32 sliderValue);

			PipeWireAudio*		fAudio;
			uint32				fOutputID;
			BSlider*			fSlider;
			BStringView*		fValue;
			BCheckBox*			fMute;
			bool				fDragging;
};


#endif	// OUTPUT_VOLUME_H
