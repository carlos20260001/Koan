/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SoundDevices.h"

#include <new>

#include <Catalog.h>
#include <GroupLayout.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <RadioButton.h>

#include "Cards.h"
#include "MediaKitDefault.h"
#include "PipeWireAudio.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Media pages"


static const uint32 kMsgChooseDevice = 'sdCh';
static const uint32 kMsgChooseProfile = 'sdPr';
static const bigtime_t kSyncTimeout = 1000000;


/*static*/ SoundDevices*
SoundDevices::Create(bool output)
{
	PipeWireAudio* audio = new(std::nothrow) PipeWireAudio(BMessenger());
	if (audio == NULL)
		return NULL;
	if (audio->Init() != B_OK || audio->Sync(kSyncTimeout) != B_OK) {
		delete audio;
		return NULL;
	}
	return new(std::nothrow) SoundDevices(audio, output);
}


SoundDevices::SoundDevices(PipeWireAudio* audio, bool output)
	:
	BGroupView(B_VERTICAL, B_USE_DEFAULT_SPACING),
	fAudio(audio),
	fOutput(output),
	fDevices(NULL),
	fProfilesTitle(NULL),
	fProfiles(NULL)
{
	_Update();
}


SoundDevices::~SoundDevices()
{
	delete fAudio;
}


void
SoundDevices::AttachedToWindow()
{
	BGroupView::AttachedToWindow();
	// built before it was in a window: again, now that its controls can
	// be aimed at it (SetTarget() sends an update)
	fShown = "";
	fAudio->SetTarget(BMessenger(this));
}


void
SoundDevices::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgAudioChanged:
			_Update();
			break;

		case kMsgChooseDevice:
		{
			const char* name;
			if (message->FindString("name", &name) != B_OK)
				break;
			if (fAudio->SetDefault(fOutput, name) == B_OK)
				follow_pipewire_default(fOutput);
			break;
		}

		case kMsgChooseProfile:
		{
			int32 card;
			int32 profile;
			if (message->FindInt32("card", &card) == B_OK
				&& message->FindInt32("profile", &profile) == B_OK) {
				fAudio->SetProfile((uint32)card, profile);
			}
			break;
		}

		default:
			BGroupView::MessageReceived(message);
			break;
	}
}


void
SoundDevices::_Update()
{
	SoundState state;
	fAudio->Snapshot(state);

	// What the cards would show; the volume changes often and is not in it.
	BString shown;
	for (size_t i = 0; i < state.endpoints.size(); i++) {
		const SoundEndpoint& endpoint = state.endpoints[i];
		if (endpoint.output != fOutput)
			continue;
		shown << endpoint.id << ' ' << endpoint.name << ' '
			<< endpoint.description << ' ' << (int)endpoint.isDefault << '\n';
	}
	if (fOutput) {
		for (size_t i = 0; i < state.cards.size(); i++) {
			const SoundCard& card = state.cards[i];
			shown << "card " << card.id << ' ' << card.description << ' '
				<< card.activeProfile;
			for (size_t j = 0; j < card.profiles.size(); j++) {
				shown << ' ' << card.profiles[j].index
					<< (card.profiles[j].available ? "+" : "-");
			}
			shown << '\n';
		}
	}
	if (fDevices != NULL && shown == fShown && fShown.Length() > 0)
		return;
	fShown = shown;

	if (fDevices != NULL) {
		fDevices->RemoveSelf();
		delete fDevices;
	}
	if (fProfiles != NULL) {
		fProfilesTitle->RemoveSelf();
		delete fProfilesTitle;
		fProfilesTitle = NULL;
		fProfiles->RemoveSelf();
		delete fProfiles;
		fProfiles = NULL;
	}

	BMessenger target(this);
	fDevices = new Card();
	for (size_t i = 0; i < state.endpoints.size(); i++) {
		const SoundEndpoint& endpoint = state.endpoints[i];
		if (endpoint.output != fOutput)
			continue;
		BMessage* message = new BMessage(kMsgChooseDevice);
		message->AddString("name", endpoint.name);
		BRadioButton* radio = new BRadioButton("choice",
			endpoint.description.Length() > 0
				? endpoint.description.String() : endpoint.name.String(),
			message);
		radio->SetValue(endpoint.isDefault ? B_CONTROL_ON : B_CONTROL_OFF);
		if (Window() != NULL)
			radio->SetTarget(target);
		fDevices->AddFullRow(radio);
	}
	if (fDevices->CountRows() == 0)
		fDevices->AddFullRow(make_caption(B_TRANSLATE("No devices found.")));
	GroupLayout()->AddView(fDevices);

	// A card's profile picks the connectors it drives; a card switched off
	// has no output to choose above, so every card with a choice is here.
	if (fOutput) {
		for (size_t i = 0; i < state.cards.size(); i++) {
			const SoundCard& card = state.cards[i];
			if (card.profiles.size() < 2)
				continue;

			BPopUpMenu* menu = new BPopUpMenu("profile");
			for (size_t j = 0; j < card.profiles.size(); j++) {
				const SoundProfile& profile = card.profiles[j];
				if (!profile.available && profile.index != card.activeProfile)
					continue;
				BMessage* message = new BMessage(kMsgChooseProfile);
				message->AddInt32("card", (int32)card.id);
				message->AddInt32("profile", profile.index);
				BMenuItem* item = new BMenuItem(profile.description, message);
				item->SetMarked(profile.index == card.activeProfile);
				menu->AddItem(item);
			}
			if (menu->CountItems() < 2) {
				delete menu;
				continue;
			}
			if (Window() != NULL)
				menu->SetTargetForItems(target);

			if (fProfiles == NULL)
				fProfiles = new Card();
			BMenuField* field = new BMenuField("profile", NULL, menu);
			field->SetExplicitAlignment(BAlignment(B_ALIGN_LEFT,
				B_ALIGN_VERTICAL_CENTER));
			fProfiles->AddRow(card.description, field);
		}
		if (fProfiles != NULL) {
			fProfilesTitle = make_section_title(
				B_TRANSLATE("Sound card profiles"));
			GroupLayout()->AddView(fProfilesTitle);
			GroupLayout()->AddView(fProfiles);
		}
	}
}
