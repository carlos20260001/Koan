/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SoundVolume.h"

#include <math.h>
#include <new>
#include <stdio.h>

#include <Catalog.h>
#include <CheckBox.h>
#include <ControlLook.h>
#include <GroupLayout.h>
#include <Slider.h>
#include <SpaceLayoutItem.h>
#include <StringView.h>

#include "Cards.h"
#include "PipeWireAudio.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Media pages"


static const uint32 kMsgVolumeMoved = 'ovMv';
static const uint32 kMsgVolumeDone = 'ovDn';
static const uint32 kMsgMute = 'ovMt';

// The sound server's volume (0 to 1, cubic, as people hear it) shown in
// dB, as the Deskbar volume control shows it: 60 * log10(volume), from
// -60 dB (silence) to 0 dB, in tenths of a dB on the slider.
static const float kMinimumDB = -60.0f;
static const int32 kSteps = 600;
static const bigtime_t kSyncTimeout = 1000000;


static int32
volume_to_slider(float volume)
{
	if (volume <= 0.001f)
		return 0;
	float db = 60.0f * log10f(volume);
	if (db < kMinimumDB)
		db = kMinimumDB;
	if (db > 0.0f)
		db = 0.0f;
	return (int32)roundf((db - kMinimumDB) * kSteps / -kMinimumDB);
}


static float
slider_to_volume(int32 value)
{
	if (value <= 0)
		return 0.0f;
	float db = kMinimumDB + value * -kMinimumDB / kSteps;
	return powf(10.0f, db / 60.0f);
}


static float
slider_to_db(int32 value)
{
	return kMinimumDB + value * -kMinimumDB / kSteps;
}


/*static*/ SoundVolume*
SoundVolume::Create(bool output)
{
	PipeWireAudio* audio = new(std::nothrow) PipeWireAudio(BMessenger());
	if (audio == NULL)
		return NULL;
	if (audio->Init() != B_OK || audio->Sync(kSyncTimeout) != B_OK) {
		delete audio;
		return NULL;
	}
	SoundEndpoint device;
	if (!audio->GetDefault(output, device)) {
		delete audio;
		return NULL;
	}
	return new(std::nothrow) SoundVolume(audio, output);
}


SoundVolume::SoundVolume(PipeWireAudio* audio, bool output)
	:
	BGroupView(B_VERTICAL, 0),
	fAudio(audio),
	fOutput(output),
	fDeviceID(UINT32_MAX),
	fDragging(false)
{
	fSlider = new BSlider("volume", NULL, new BMessage(kMsgVolumeDone), 0,
		kSteps, B_HORIZONTAL);
	fSlider->SetModificationMessage(new BMessage(kMsgVolumeMoved));
	fSlider->SetKeyIncrementValue(kSteps / 50);
	rgb_color fill = ui_color(B_CONTROL_HIGHLIGHT_COLOR);
	fSlider->UseFillColor(true, &fill);
	fSlider->SetExplicitMinSize(BSize(ceilf(be_plain_font->Size() * 7),
		B_SIZE_UNSET));
	fSlider->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));

	fValue = new BStringView("value", "");
	BString widest;
	widest.SetToFormat(B_TRANSLATE("%.1f dB"), kMinimumDB);
	fValue->SetAlignment(B_ALIGN_RIGHT);
	fValue->SetExplicitSize(BSize(ceilf(fValue->StringWidth(widest)) + 4,
		B_SIZE_UNSET));

	fMute = new BCheckBox("mute", B_TRANSLATE("Mute"),
		new BMessage(kMsgMute));

	BGroupView* row = new BGroupView(B_HORIZONTAL, B_USE_SMALL_SPACING);
	row->GroupLayout()->AddView(fSlider, 1.0f);
	row->GroupLayout()->AddView(fValue, 0.0f);
	row->GroupLayout()->AddItem(BSpaceLayoutItem::CreateHorizontalStrut(
		be_control_look->DefaultItemSpacing() / 2));
	row->GroupLayout()->AddView(fMute, 0.0f);

	Card* card = new Card();
	card->AddRow(B_TRANSLATE("Volume"), row);
	GroupLayout()->AddView(card);
}


SoundVolume::~SoundVolume()
{
	delete fAudio;
}


void
SoundVolume::AttachedToWindow()
{
	BGroupView::AttachedToWindow();

	fSlider->SetTarget(this);
	fMute->SetTarget(this);
	fAudio->SetTarget(BMessenger(this));
	_Update();
}


void
SoundVolume::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgAudioChanged:
			// the volume changed elsewhere (the Deskbar, another program),
			// or another device became the default
			_Update();
			break;

		case kMsgVolumeMoved:
			fDragging = true;
			_ShowValue(fSlider->Value());
			if (fDeviceID != UINT32_MAX)
				fAudio->SetVolume(fDeviceID, slider_to_volume(fSlider->Value()));
			break;

		case kMsgVolumeDone:
			fDragging = false;
			_ShowValue(fSlider->Value());
			if (fDeviceID != UINT32_MAX)
				fAudio->SetVolume(fDeviceID, slider_to_volume(fSlider->Value()));
			break;

		case kMsgMute:
			if (fDeviceID != UINT32_MAX)
				fAudio->SetMuted(fDeviceID, fMute->Value() == B_CONTROL_ON);
			break;

		default:
			BGroupView::MessageReceived(message);
			break;
	}
}


void
SoundVolume::_Update()
{
	SoundEndpoint device;
	bool found = fAudio->GetDefault(fOutput, device);
	fDeviceID = found ? device.id : UINT32_MAX;

	bool usable = found && device.hasVolume;
	fSlider->SetEnabled(usable);
	fMute->SetEnabled(usable);
	if (!found)
		return;

	// while the slider is dragged it shows where the pointer is
	if (!fDragging) {
		int32 value = volume_to_slider(device.volume);
		if (fSlider->Value() != value)
			fSlider->SetValue(value);
		_ShowValue(value);
	}
	int32 muted = device.muted ? B_CONTROL_ON : B_CONTROL_OFF;
	if (fMute->Value() != muted)
		fMute->SetValue(muted);
}


void
SoundVolume::_ShowValue(int32 sliderValue)
{
	BString text;
	text.SetToFormat(B_TRANSLATE("%.1f dB"), slider_to_db(sliderValue));
	fValue->SetText(text);
}
