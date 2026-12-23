/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "PipeWireAudio.h"

#include <algorithm>

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <OS.h>

#include <pipewire/pipewire.h>
#include <pipewire/extensions/metadata.h>
#include <spa/param/audio/format-utils.h>
#include <spa/param/profile.h>
#include <spa/param/props.h>
#include <spa/param/route.h>
#include <spa/pod/builder.h>
#include <spa/pod/iter.h>


static const uint32 kNoCard = UINT32_MAX;
static const uint32 kMaxChannels = 64;

// the test sound: a note on the left, one on the right, one on both
static const uint32 kTestRate = 48000;
static const uint32 kTestNoteFrames = kTestRate / 2;
static const uint32 kTestFrames = kTestNoteFrames * 3;
static const uint32 kTestTailFrames = kTestRate / 4;
	// silence, so that the last note is not cut short
static const float kTestNotes[3] = { 523.25f, 659.25f, 783.99f };
static const float kTestAmplitude = 0.3f;


struct PipeWireAudio::Card {
	struct Route {
		int32		index;
		int32		device;
		uint32		direction;
	};

	PipeWireAudio*	audio;
	uint32			id;
	pw_proxy*		proxy;
	spa_hook		listener;
	BString			name;
	BString			description;
	std::vector<SoundProfile> profiles;
	int32			activeProfile;
	std::vector<Route> routes;
	int				enumProfileSeq;
	int				profileSeq;
	int				routeSeq;
};


struct PipeWireAudio::Node {
	PipeWireAudio*	audio;
	uint32			id;
	pw_proxy*		proxy;
	spa_hook		listener;
	BString			name;
	BString			description;
	bool			output;
	uint32			cardID;
	int32			profileDevice;
		// card.profile.device: which of the card's routes it plays to
	float			volumes[kMaxChannels];
	uint32			channels;
	bool			muted;
	bool			hasVolume;
	int				propsSeq;
};


static int sSeq = 0;


static const char*
dict_get(const spa_dict* dict, const char* key)
{
	return dict != NULL ? spa_dict_lookup(dict, key) : NULL;
}


/*!	The "name" of a metadata value such as { "name": "alsa_output.x" }. */
static BString
json_name(const char* value)
{
	BString result;
	if (value == NULL)
		return result;
	const char* key = strstr(value, "\"name\"");
	if (key == NULL)
		return result;
	const char* start = strchr(key + 6, '"');
	if (start == NULL)
		return result;
	start++;
	const char* end = start;
	while (*end != '\0' && *end != '"') {
		if (*end == '\\' && end[1] != '\0')
			end++;
		end++;
	}
	result.SetTo(start, end - start);
	return result;
}


static spa_pod*
write_props(spa_pod_builder* builder, bool setVolume, const float* volumes,
	uint32 channels, bool setMute, bool muted)
{
	spa_pod_frame frame;
	spa_pod_builder_push_object(builder, &frame, SPA_TYPE_OBJECT_Props,
		SPA_PARAM_Props);
	if (setVolume) {
		spa_pod_builder_prop(builder, SPA_PROP_channelVolumes, 0);
		spa_pod_builder_array(builder, sizeof(float), SPA_TYPE_Float,
			channels, volumes);
	}
	if (setMute) {
		spa_pod_builder_prop(builder, SPA_PROP_mute, 0);
		spa_pod_builder_bool(builder, muted);
	}
	return (spa_pod*)spa_pod_builder_pop(builder, &frame);
}


// #pragma mark - device (card) events


static void
card_info(void* data, const struct pw_device_info* info)
{
	PipeWireAudio::Card* card = (PipeWireAudio::Card*)data;

	if ((info->change_mask & PW_DEVICE_CHANGE_MASK_PROPS) != 0) {
		const char* description = dict_get(info->props, "device.description");
		if (description == NULL)
			description = dict_get(info->props, "device.nick");
		const char* name = dict_get(info->props, "device.name");
		card->name = name != NULL ? name : "";
		card->description = description != NULL ? description
			: card->name.String();
	}

	if ((info->change_mask & PW_DEVICE_CHANGE_MASK_PARAMS) == 0)
		return;

	for (uint32 i = 0; i < info->n_params; i++) {
		const spa_param_info& param = info->params[i];
		if ((param.flags & SPA_PARAM_INFO_READ) == 0)
			continue;

		if (param.id != SPA_PARAM_EnumProfile && param.id != SPA_PARAM_Profile
			&& param.id != SPA_PARAM_Route) {
			continue;
		}

		// The answers carry what the call returns (the connection's own
		// sequence number, flagged asynchronous), not the one passed in.
		int seq = pw_device_enum_params((pw_device*)card->proxy, ++sSeq,
			param.id, 0, UINT32_MAX, NULL);
		switch (param.id) {
			case SPA_PARAM_EnumProfile:
				card->enumProfileSeq = seq;
				card->profiles.clear();
				break;
			case SPA_PARAM_Profile:
				card->profileSeq = seq;
				break;
			case SPA_PARAM_Route:
				card->routeSeq = seq;
				card->routes.clear();
				break;
		}
	}
}


static void
card_param(void* data, int seq, uint32_t id, uint32_t index, uint32_t next,
	const struct spa_pod* param)
{
	PipeWireAudio::Card* card = (PipeWireAudio::Card*)data;
	if (param == NULL || !spa_pod_is_object(param))
		return;

	const spa_pod_object* object = (const spa_pod_object*)param;
	const spa_pod_prop* prop;

	if (id == SPA_PARAM_EnumProfile && seq == card->enumProfileSeq) {
		SoundProfile profile;
		profile.index = -1;
		profile.available = true;
		SPA_POD_OBJECT_FOREACH(object, prop) {
			switch (prop->key) {
				case SPA_PARAM_PROFILE_index:
					spa_pod_get_int(&prop->value, &profile.index);
					break;
				case SPA_PARAM_PROFILE_name:
				{
					const char* string;
					if (spa_pod_get_string(&prop->value, &string) == 0)
						profile.name = string;
					break;
				}
				case SPA_PARAM_PROFILE_description:
				{
					const char* string;
					if (spa_pod_get_string(&prop->value, &string) == 0)
						profile.description = string;
					break;
				}
				case SPA_PARAM_PROFILE_available:
				{
					uint32_t available;
					if (spa_pod_get_id(&prop->value, &available) == 0)
						profile.available = available != SPA_PARAM_AVAILABILITY_no;
					break;
				}
			}
		}
		if (profile.index >= 0) {
			if (profile.description.IsEmpty())
				profile.description = profile.name;
			card->profiles.push_back(profile);
		}
	} else if (id == SPA_PARAM_Profile && seq == card->profileSeq) {
		SPA_POD_OBJECT_FOREACH(object, prop) {
			if (prop->key == SPA_PARAM_PROFILE_index)
				spa_pod_get_int(&prop->value, &card->activeProfile);
		}
	} else if (id == SPA_PARAM_Route && seq == card->routeSeq) {
		PipeWireAudio::Card::Route route = { -1, -1, 0 };
		SPA_POD_OBJECT_FOREACH(object, prop) {
			switch (prop->key) {
				case SPA_PARAM_ROUTE_index:
					spa_pod_get_int(&prop->value, &route.index);
					break;
				case SPA_PARAM_ROUTE_device:
					spa_pod_get_int(&prop->value, &route.device);
					break;
				case SPA_PARAM_ROUTE_direction:
					spa_pod_get_id(&prop->value, &route.direction);
					break;
			}
		}
		if (route.index >= 0 && route.device >= 0)
			card->routes.push_back(route);
	} else
		return;

	card->audio->_Changed();
}


static pw_device_events
make_card_events()
{
	pw_device_events events;
	memset(&events, 0, sizeof(events));
	events.version = PW_VERSION_DEVICE_EVENTS;
	events.info = card_info;
	events.param = card_param;
	return events;
}


static const pw_device_events sCardEvents = make_card_events();


// #pragma mark - node (output, input) events


static void
node_info(void* data, const struct pw_node_info* info)
{
	PipeWireAudio::Node* node = (PipeWireAudio::Node*)data;

	if ((info->change_mask & PW_NODE_CHANGE_MASK_PROPS) != 0) {
		const char* name = dict_get(info->props, PW_KEY_NODE_NAME);
		const char* description = dict_get(info->props,
			PW_KEY_NODE_DESCRIPTION);
		if (description == NULL)
			description = dict_get(info->props, PW_KEY_NODE_NICK);
		node->name = name != NULL ? name : "";
		node->description = description != NULL ? description
			: node->name.String();

		const char* device = dict_get(info->props, PW_KEY_DEVICE_ID);
		node->cardID = device != NULL ? strtoul(device, NULL, 10) : kNoCard;
		const char* profileDevice = dict_get(info->props,
			"card.profile.device");
		node->profileDevice = profileDevice != NULL
			? strtol(profileDevice, NULL, 10) : -1;
		node->audio->_Changed();
	}

	if ((info->change_mask & PW_NODE_CHANGE_MASK_PARAMS) == 0)
		return;

	for (uint32 i = 0; i < info->n_params; i++) {
		const spa_param_info& param = info->params[i];
		if (param.id != SPA_PARAM_Props
			|| (param.flags & SPA_PARAM_INFO_READ) == 0) {
			continue;
		}
		int result = pw_node_enum_params((pw_node*)node->proxy, ++sSeq,
			SPA_PARAM_Props, 0, UINT32_MAX, NULL);
		node->propsSeq = result;
	}
}


static void
node_param(void* data, int seq, uint32_t id, uint32_t index, uint32_t next,
	const struct spa_pod* param)
{
	PipeWireAudio::Node* node = (PipeWireAudio::Node*)data;
	if (id != SPA_PARAM_Props || seq != node->propsSeq || param == NULL
		|| !spa_pod_is_object(param)) {
		return;
	}

	const spa_pod_object* object = (const spa_pod_object*)param;
	const spa_pod_prop* prop;
	bool changed = false;
	SPA_POD_OBJECT_FOREACH(object, prop) {
		switch (prop->key) {
			case SPA_PROP_channelVolumes:
			{
				uint32 count = spa_pod_copy_array(&prop->value, SPA_TYPE_Float,
					node->volumes, kMaxChannels);
				if (count > 0) {
					node->channels = count;
					node->hasVolume = true;
					changed = true;
				}
				break;
			}
			case SPA_PROP_mute:
			{
				bool muted;
				if (spa_pod_get_bool(&prop->value, &muted) == 0) {
					node->muted = muted;
					changed = true;
				}
				break;
			}
		}
	}
	if (changed)
		node->audio->_Changed();
}


static pw_node_events
make_node_events()
{
	pw_node_events events;
	memset(&events, 0, sizeof(events));
	events.version = PW_VERSION_NODE_EVENTS;
	events.info = node_info;
	events.param = node_param;
	return events;
}


static const pw_node_events sNodeEvents = make_node_events();


// #pragma mark - PipeWireAudio


PipeWireAudio::PipeWireAudio(BMessenger target)
	:
	fTarget(target),
	fLoop(NULL),
	fContext(NULL),
	fCore(NULL),
	fRegistry(NULL),
	fRegistryListener(NULL),
	fCoreListener(NULL),
	fSyncSeq(-1),
	fSyncDone(false),
	fCoreFailed(false),
	fMetadata(NULL),
	fMetadataID(UINT32_MAX),
	fMetadataListener(NULL),
	fChangePending(false),
	fTestStream(NULL),
	fTestListener(NULL),
	fTestFrame(0),
	fTestDone(false)
{
}


PipeWireAudio::~PipeWireAudio()
{
	if (fLoop == NULL)
		return;

	pw_thread_loop_lock(fLoop);

	if (fTestStream != NULL) {
		spa_hook_remove((spa_hook*)fTestListener);
		pw_stream_destroy(fTestStream);
	}
	delete (spa_hook*)fTestListener;

	for (std::map<uint32, Card*>::iterator it = fCards.begin();
			it != fCards.end(); it++) {
		spa_hook_remove(&it->second->listener);
		pw_proxy_destroy(it->second->proxy);
		delete it->second;
	}
	for (std::map<uint32, Node*>::iterator it = fNodes.begin();
			it != fNodes.end(); it++) {
		spa_hook_remove(&it->second->listener);
		pw_proxy_destroy(it->second->proxy);
		delete it->second;
	}
	if (fMetadata != NULL) {
		spa_hook_remove((spa_hook*)fMetadataListener);
		pw_proxy_destroy((pw_proxy*)fMetadata);
	}
	delete (spa_hook*)fMetadataListener;
	if (fRegistry != NULL) {
		spa_hook_remove((spa_hook*)fRegistryListener);
		pw_proxy_destroy((pw_proxy*)fRegistry);
	}
	delete (spa_hook*)fRegistryListener;
	if (fCoreListener != NULL)
		spa_hook_remove((spa_hook*)fCoreListener);
	delete (spa_hook*)fCoreListener;

	pw_thread_loop_unlock(fLoop);
	pw_thread_loop_stop(fLoop);

	if (fCore != NULL)
		pw_core_disconnect(fCore);
	if (fContext != NULL)
		pw_context_destroy(fContext);
	pw_thread_loop_destroy(fLoop);
}


status_t
PipeWireAudio::Init()
{
	pw_init(NULL, NULL);

	fLoop = pw_thread_loop_new("sound card", NULL);
	if (fLoop == NULL)
		return B_NO_MEMORY;

	fContext = pw_context_new(pw_thread_loop_get_loop(fLoop), NULL, 0);
	if (fContext == NULL)
		return B_NO_MEMORY;

	if (pw_thread_loop_start(fLoop) < 0)
		return B_ERROR;

	pw_thread_loop_lock(fLoop);

	fCore = pw_context_connect(fContext,
		pw_properties_new(PW_KEY_APP_NAME, pw_get_prgname(), NULL), 0);
	if (fCore == NULL) {
		pw_thread_loop_unlock(fLoop);
		return B_ERROR;
	}

	static pw_core_events coreEvents;
	memset(&coreEvents, 0, sizeof(coreEvents));
	coreEvents.version = PW_VERSION_CORE_EVENTS;
	coreEvents.done = _CoreDone;
	coreEvents.error = _CoreError;
	spa_hook* coreListener = new spa_hook;
	memset(coreListener, 0, sizeof(*coreListener));
	fCoreListener = coreListener;
	pw_core_add_listener(fCore, coreListener, &coreEvents, this);

	static pw_registry_events registryEvents;
	memset(&registryEvents, 0, sizeof(registryEvents));
	registryEvents.version = PW_VERSION_REGISTRY_EVENTS;
	registryEvents.global = _Global;
	registryEvents.global_remove = _GlobalRemove;

	fRegistry = pw_core_get_registry(fCore, PW_VERSION_REGISTRY, 0);
	spa_hook* listener = new spa_hook;
	memset(listener, 0, sizeof(*listener));
	fRegistryListener = listener;
	pw_registry_add_listener(fRegistry, listener, &registryEvents, this);

	pw_thread_loop_unlock(fLoop);
	return B_OK;
}


/*!	Three round trips: the registry announces the objects, binding them
	brings their info, and the info asks for their parameters (volume,
	profiles), whose answers the third one waits for.
*/
status_t
PipeWireAudio::Sync(bigtime_t timeout)
{
	if (fLoop == NULL || fCore == NULL)
		return B_NO_INIT;

	bigtime_t deadline = system_time() + timeout;
	pw_thread_loop_lock(fLoop);
	status_t status = B_OK;
	for (int round = 0; round < 3 && status == B_OK; round++) {
		fSyncDone = false;
		fSyncSeq = pw_core_sync(fCore, PW_ID_CORE, fSyncSeq);
		while (!fSyncDone && !fCoreFailed) {
			bigtime_t left = deadline - system_time();
			if (left <= 0) {
				status = B_TIMED_OUT;
				break;
			}
			struct timespec abstime;
			pw_thread_loop_get_time(fLoop, &abstime, left * 1000);
			pw_thread_loop_timed_wait_full(fLoop, &abstime);
		}
		if (fCoreFailed)
			status = B_ERROR;
	}
	pw_thread_loop_unlock(fLoop);
	return status;
}


bool
PipeWireAudio::GetDefault(bool output, SoundEndpoint& endpoint)
{
	SoundState state;
	Snapshot(state);
	for (size_t i = 0; i < state.endpoints.size(); i++) {
		if (state.endpoints[i].output == output
			&& state.endpoints[i].isDefault) {
			endpoint = state.endpoints[i];
			return true;
		}
	}
	return false;
}


void
PipeWireAudio::Snapshot(SoundState& state)
{
	state.cards.clear();
	state.endpoints.clear();
	state.connected = fCore != NULL && !fCoreFailed;
	if (fLoop == NULL)
		return;

	pw_thread_loop_lock(fLoop);
	fChangePending = false;

	for (std::map<uint32, Card*>::iterator it = fCards.begin();
			it != fCards.end(); it++) {
		Card* card = it->second;
		SoundCard copy;
		copy.id = card->id;
		copy.name = card->name;
		copy.description = card->description;
		copy.profiles = card->profiles;
		copy.activeProfile = card->activeProfile;
		state.cards.push_back(copy);
	}

	for (std::map<uint32, Node*>::iterator it = fNodes.begin();
			it != fNodes.end(); it++) {
		Node* node = it->second;
		SoundEndpoint copy;
		copy.id = node->id;
		copy.cardID = node->cardID;
		copy.name = node->name;
		copy.description = node->description;
		copy.output = node->output;
		copy.isDefault = node->name == (node->output
			? fDefaultSink : fDefaultSource);
		copy.muted = node->muted;
		copy.hasVolume = node->hasVolume;
		float linear = 0;
		for (uint32 i = 0; i < node->channels; i++)
			linear = std::max(linear, node->volumes[i]);
		copy.volume = cbrtf(linear);
		state.endpoints.push_back(copy);
	}

	pw_thread_loop_unlock(fLoop);

	_NumberSameNames(state);
}


/*!	Two cards of one model have one name, and so do their outputs: the
	second and later get a number ("Built-in Audio 2"), an output the number
	of its card, so that a list tells them apart and an output matches its
	card's profile menu.
*/
/*static*/ void
PipeWireAudio::_NumberSameNames(SoundState& state)
{
	std::map<uint32, int32> cardNumber;
	for (size_t i = 0; i < state.cards.size(); i++) {
		int32 number = 1;
		for (size_t j = 0; j < i; j++) {
			if (state.cards[j].description == state.cards[i].description)
				number++;
		}
		cardNumber[state.cards[i].id] = number;
	}
	for (size_t i = 0; i < state.cards.size(); i++) {
		int32 number = cardNumber[state.cards[i].id];
		if (number > 1)
			state.cards[i].description << " " << number;
	}

	std::vector<BString> original;
	for (size_t i = 0; i < state.endpoints.size(); i++)
		original.push_back(state.endpoints[i].description);

	for (size_t i = 0; i < state.endpoints.size(); i++) {
		SoundEndpoint& endpoint = state.endpoints[i];
		std::map<uint32, int32>::iterator card
			= cardNumber.find(endpoint.cardID);
		int32 ownCardNumber = card != cardNumber.end() ? card->second : 0;

		int32 same = 0;
		int32 before = 0;
		bool cardNumberIsUnique = ownCardNumber > 0;
		for (size_t j = 0; j < state.endpoints.size(); j++) {
			if (j == i || state.endpoints[j].output != endpoint.output
				|| original[j] != original[i])
				continue;
			same++;
			if (j < i)
				before++;
			std::map<uint32, int32>::iterator other
				= cardNumber.find(state.endpoints[j].cardID);
			if (other == cardNumber.end() || other->second == ownCardNumber)
				cardNumberIsUnique = false;
		}
		if (same == 0)
			continue;

		// the number of its card when that tells them apart, else its place
		int32 number = cardNumberIsUnique ? ownCardNumber : before + 1;
		if (number > 1)
			endpoint.description << " " << number;
	}
}


/*!	Makes the sink or source of that node.name the one programs use, as
	PipeWire's session manager stores it: "default.configured.audio.sink".
*/
status_t
PipeWireAudio::SetDefault(bool output, const char* name)
{
	if (fLoop == NULL || name == NULL)
		return B_NO_INIT;

	BString value;
	value << "{ \"name\": \"" << name << "\" }";

	pw_thread_loop_lock(fLoop);
	status_t status = B_NO_INIT;
	if (fMetadata != NULL) {
		int result = pw_metadata_set_property(fMetadata, 0,
			output ? "default.configured.audio.sink"
				: "default.configured.audio.source",
			"Spa:String:JSON", value.String());
		status = result < 0 ? B_ERROR : B_OK;
	}
	pw_thread_loop_unlock(fLoop);
	return status;
}


status_t
PipeWireAudio::SetVolume(uint32 endpointID, float volume)
{
	if (fLoop == NULL)
		return B_NO_INIT;

	pw_thread_loop_lock(fLoop);
	status_t status = B_BAD_VALUE;
	std::map<uint32, Node*>::iterator found = fNodes.find(endpointID);
	if (found != fNodes.end())
		status = _SetNodeControls(found->second, true, volume, false, false);
	pw_thread_loop_unlock(fLoop);
	return status;
}


status_t
PipeWireAudio::SetMuted(uint32 endpointID, bool muted)
{
	if (fLoop == NULL)
		return B_NO_INIT;

	pw_thread_loop_lock(fLoop);
	status_t status = B_BAD_VALUE;
	std::map<uint32, Node*>::iterator found = fNodes.find(endpointID);
	if (found != fNodes.end())
		status = _SetNodeControls(found->second, false, 0, true, muted);
	pw_thread_loop_unlock(fLoop);
	return status;
}


status_t
PipeWireAudio::SetProfile(uint32 cardID, int32 profile)
{
	if (fLoop == NULL)
		return B_NO_INIT;

	pw_thread_loop_lock(fLoop);
	status_t status = B_BAD_VALUE;
	std::map<uint32, Card*>::iterator found = fCards.find(cardID);
	if (found != fCards.end()) {
		uint8 buffer[512];
		spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
		spa_pod_frame frame;
		spa_pod_builder_push_object(&builder, &frame,
			SPA_TYPE_OBJECT_ParamProfile, SPA_PARAM_Profile);
		spa_pod_builder_prop(&builder, SPA_PARAM_PROFILE_index, 0);
		spa_pod_builder_int(&builder, profile);
		spa_pod_builder_prop(&builder, SPA_PARAM_PROFILE_save, 0);
		spa_pod_builder_bool(&builder, true);
		spa_pod* pod = (spa_pod*)spa_pod_builder_pop(&builder, &frame);

		int result = pw_device_set_param((pw_device*)found->second->proxy,
			SPA_PARAM_Profile, 0, pod);
		status = result < 0 ? B_ERROR : B_OK;
	}
	pw_thread_loop_unlock(fLoop);
	return status;
}


status_t
PipeWireAudio::PlayTestSound(const char* sinkName)
{
	if (fLoop == NULL || fCore == NULL)
		return B_NO_INIT;

	StopTestSound();

	pw_thread_loop_lock(fLoop);

	pw_properties* props = pw_properties_new(
		PW_KEY_MEDIA_TYPE, "Audio",
		PW_KEY_MEDIA_CATEGORY, "Playback",
		PW_KEY_APP_NAME, pw_get_prgname(),
		PW_KEY_NODE_DESCRIPTION, "Test sound",
		NULL);
	if (sinkName != NULL && sinkName[0] != '\0')
		pw_properties_set(props, PW_KEY_TARGET_OBJECT, sinkName);

	fTestStream = pw_stream_new(fCore, "sound-card-test", props);
	if (fTestStream == NULL) {
		pw_thread_loop_unlock(fLoop);
		return B_NO_MEMORY;
	}

	static pw_stream_events streamEvents;
	memset(&streamEvents, 0, sizeof(streamEvents));
	streamEvents.version = PW_VERSION_STREAM_EVENTS;
	streamEvents.process = _TestProcess;

	if (fTestListener == NULL)
		fTestListener = new spa_hook;
	memset(fTestListener, 0, sizeof(spa_hook));
	pw_stream_add_listener(fTestStream, (spa_hook*)fTestListener,
		&streamEvents, this);

	fTestFrame = 0;
	fTestDone = false;

	spa_audio_info_raw info;
	memset(&info, 0, sizeof(info));
	info.format = SPA_AUDIO_FORMAT_F32;
	info.rate = kTestRate;
	info.channels = 2;
	info.position[0] = SPA_AUDIO_CHANNEL_FL;
	info.position[1] = SPA_AUDIO_CHANNEL_FR;

	uint8 buffer[1024];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
	const spa_pod* params[1];
	params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
		&info);

	int result = pw_stream_connect(fTestStream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
		(pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT
			| PW_STREAM_FLAG_MAP_BUFFERS),
		params, 1);
	if (result < 0) {
		spa_hook_remove((spa_hook*)fTestListener);
		pw_stream_destroy(fTestStream);
		fTestStream = NULL;
	}

	pw_thread_loop_unlock(fLoop);
	return result < 0 ? B_ERROR : B_OK;
}


void
PipeWireAudio::StopTestSound()
{
	if (fLoop == NULL)
		return;

	pw_thread_loop_lock(fLoop);
	if (fTestStream != NULL) {
		spa_hook_remove((spa_hook*)fTestListener);
		pw_stream_destroy(fTestStream);
		fTestStream = NULL;
	}
	pw_thread_loop_unlock(fLoop);
}


bool
PipeWireAudio::IsPlayingTestSound()
{
	if (fLoop == NULL)
		return false;

	pw_thread_loop_lock(fLoop);
	bool playing = fTestStream != NULL && !fTestDone;
	pw_thread_loop_unlock(fLoop);
	return playing;
}


/*static*/ void
PipeWireAudio::_Global(void* data, uint32_t id, uint32_t permissions,
	const char* type, uint32_t version, const struct spa_dict* props)
{
	PipeWireAudio* audio = (PipeWireAudio*)data;
	const char* mediaClass = dict_get(props, PW_KEY_MEDIA_CLASS);

	if (strcmp(type, PW_TYPE_INTERFACE_Device) == 0) {
		if (mediaClass == NULL || strcmp(mediaClass, "Audio/Device") != 0)
			return;

		Card* card = new Card;
		card->audio = audio;
		card->id = id;
		card->activeProfile = -1;
		card->enumProfileSeq = card->profileSeq = card->routeSeq = -1;
		memset(&card->listener, 0, sizeof(card->listener));
		card->proxy = (pw_proxy*)pw_registry_bind(audio->fRegistry, id, type,
			PW_VERSION_DEVICE, 0);
		if (card->proxy == NULL) {
			delete card;
			return;
		}
		pw_device_add_listener((pw_device*)card->proxy, &card->listener,
			&sCardEvents, card);
		audio->fCards[id] = card;
		audio->_Changed();
	} else if (strcmp(type, PW_TYPE_INTERFACE_Node) == 0) {
		if (mediaClass == NULL)
			return;
		bool output;
		if (strncmp(mediaClass, "Audio/Sink", 10) == 0)
			output = true;
		else if (strncmp(mediaClass, "Audio/Source", 12) == 0)
			output = false;
		else
			return;

		Node* node = new Node;
		node->audio = audio;
		node->id = id;
		node->output = output;
		node->cardID = kNoCard;
		node->profileDevice = -1;
		node->channels = 0;
		node->muted = false;
		node->hasVolume = false;
		node->propsSeq = -1;
		memset(&node->listener, 0, sizeof(node->listener));
		node->proxy = (pw_proxy*)pw_registry_bind(audio->fRegistry, id, type,
			PW_VERSION_NODE, 0);
		if (node->proxy == NULL) {
			delete node;
			return;
		}
		pw_node_add_listener((pw_node*)node->proxy, &node->listener,
			&sNodeEvents, node);
		audio->fNodes[id] = node;
		audio->_Changed();
	} else if (strcmp(type, PW_TYPE_INTERFACE_Metadata) == 0) {
		const char* name = dict_get(props, PW_KEY_METADATA_NAME);
		if (name == NULL || strcmp(name, "default") != 0
			|| audio->fMetadata != NULL) {
			return;
		}

		static pw_metadata_events metadataEvents;
		memset(&metadataEvents, 0, sizeof(metadataEvents));
		metadataEvents.version = PW_VERSION_METADATA_EVENTS;
		metadataEvents.property = _MetadataProperty;

		audio->fMetadata = (pw_metadata*)pw_registry_bind(audio->fRegistry,
			id, type, PW_VERSION_METADATA, 0);
		if (audio->fMetadata == NULL)
			return;
		audio->fMetadataID = id;
		spa_hook* listener = new spa_hook;
		memset(listener, 0, sizeof(*listener));
		audio->fMetadataListener = listener;
		pw_metadata_add_listener(audio->fMetadata, listener, &metadataEvents,
			audio);
	}
}


/*static*/ void
PipeWireAudio::_GlobalRemove(void* data, uint32_t id)
{
	PipeWireAudio* audio = (PipeWireAudio*)data;

	std::map<uint32, Card*>::iterator card = audio->fCards.find(id);
	if (card != audio->fCards.end()) {
		spa_hook_remove(&card->second->listener);
		pw_proxy_destroy(card->second->proxy);
		delete card->second;
		audio->fCards.erase(card);
		audio->_Changed();
		return;
	}

	std::map<uint32, Node*>::iterator node = audio->fNodes.find(id);
	if (node != audio->fNodes.end()) {
		spa_hook_remove(&node->second->listener);
		pw_proxy_destroy(node->second->proxy);
		delete node->second;
		audio->fNodes.erase(node);
		audio->_Changed();
		return;
	}

	if (id == audio->fMetadataID && audio->fMetadata != NULL) {
		spa_hook_remove((spa_hook*)audio->fMetadataListener);
		delete (spa_hook*)audio->fMetadataListener;
		audio->fMetadataListener = NULL;
		pw_proxy_destroy((pw_proxy*)audio->fMetadata);
		audio->fMetadata = NULL;
		audio->fMetadataID = UINT32_MAX;
	}
}


/*static*/ int
PipeWireAudio::_MetadataProperty(void* data, uint32_t subject,
	const char* key, const char* type, const char* value)
{
	PipeWireAudio* audio = (PipeWireAudio*)data;
	if (subject != 0)
		return 0;

	if (key == NULL) {
		audio->fDefaultSink = "";
		audio->fDefaultSource = "";
	} else if (strcmp(key, "default.audio.sink") == 0)
		audio->fDefaultSink = json_name(value);
	else if (strcmp(key, "default.audio.source") == 0)
		audio->fDefaultSource = json_name(value);
	else
		return 0;

	audio->_Changed();
	return 0;
}


/*static*/ void
PipeWireAudio::_TestProcess(void* data)
{
	PipeWireAudio* audio = (PipeWireAudio*)data;
	if (audio->fTestStream == NULL)
		return;

	pw_buffer* buffer = pw_stream_dequeue_buffer(audio->fTestStream);
	if (buffer == NULL)
		return;

	spa_data& spaData = buffer->buffer->datas[0];
	float* frames = (float*)spaData.data;
	if (frames == NULL) {
		pw_stream_queue_buffer(audio->fTestStream, buffer);
		return;
	}

	const uint32 stride = sizeof(float) * 2;
	uint32 count = spaData.maxsize / stride;
	if (buffer->requested != 0 && buffer->requested < count)
		count = buffer->requested;

	const uint32 fadeFrames = kTestRate / 50;
	for (uint32 i = 0; i < count; i++) {
		uint64 frame = audio->fTestFrame++;
		float left = 0;
		float right = 0;
		if (frame < kTestFrames) {
			uint32 note = frame / kTestNoteFrames;
			uint32 position = frame % kTestNoteFrames;
			float envelope = 1;
			if (position < fadeFrames)
				envelope = (float)position / fadeFrames;
			else if (position > kTestNoteFrames - fadeFrames)
				envelope = (float)(kTestNoteFrames - position) / fadeFrames;
			float sample = kTestAmplitude * envelope
				* sinf(2 * M_PI * kTestNotes[note] * frame / kTestRate);
			if (note != 1)
				left = sample;
			if (note != 0)
				right = sample;
		}
		frames[i * 2] = left;
		frames[i * 2 + 1] = right;
	}

	spaData.chunk->offset = 0;
	spaData.chunk->stride = stride;
	spaData.chunk->size = count * stride;
	pw_stream_queue_buffer(audio->fTestStream, buffer);

	if (!audio->fTestDone
		&& audio->fTestFrame >= kTestFrames + kTestTailFrames) {
		audio->fTestDone = true;
		audio->fTarget.SendMessage(kMsgTestSoundDone);
	}
}


/*static*/ void
PipeWireAudio::_CoreDone(void* data, uint32_t id, int seq)
{
	PipeWireAudio* audio = (PipeWireAudio*)data;
	if (id == PW_ID_CORE && seq == audio->fSyncSeq) {
		audio->fSyncDone = true;
		pw_thread_loop_signal(audio->fLoop, false);
	}
}


/*static*/ void
PipeWireAudio::_CoreError(void* data, uint32_t id, int seq, int res,
	const char* message)
{
	PipeWireAudio* audio = (PipeWireAudio*)data;
	if (id == PW_ID_CORE && res == -EPIPE) {
		// PipeWire went away
		audio->fCoreFailed = true;
		pw_thread_loop_signal(audio->fLoop, false);
		audio->_Changed();
	}
}


void
PipeWireAudio::SetTarget(BMessenger target)
{
	if (fLoop != NULL)
		pw_thread_loop_lock(fLoop);
	fTarget = target;
	// what changed while nobody was told: the new target reads it all
	fChangePending = true;
	fTarget.SendMessage(kMsgAudioChanged);
	if (fLoop != NULL)
		pw_thread_loop_unlock(fLoop);
}


void
PipeWireAudio::_Changed()
{
	if (fChangePending)
		return;
	fChangePending = true;
	fTarget.SendMessage(kMsgAudioChanged);
}


/*!	Sets the volume or mute of an output or input. A sound card's output
	keeps them on the card's route (the speakers, the headphones, HDMI):
	that is where the session manager remembers them, and where they use
	the card's own mixer. Others (a Bluetooth headset, a virtual sink) keep
	them on the node. The caller holds the loop lock.
*/
status_t
PipeWireAudio::_SetNodeControls(Node* node, bool setVolume, float volume,
	bool setMute, bool muted)
{
	float volumes[kMaxChannels];
	uint32 channels = node->channels > 0 ? node->channels : 2;
	if (setVolume) {
		if (volume < 0)
			volume = 0;
		else if (volume > 1.5f)
			volume = 1.5f;
		float linear = volume * volume * volume;
		float maximum = 0;
		for (uint32 i = 0; i < node->channels; i++)
			maximum = std::max(maximum, node->volumes[i]);
		// keep the balance between the channels
		for (uint32 i = 0; i < channels; i++) {
			volumes[i] = maximum > 0 && i < node->channels
				? node->volumes[i] / maximum * linear : linear;
		}
	}

	uint8 buffer[2048];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));

	std::map<uint32, Card*>::iterator card = fCards.find(node->cardID);
	if (card != fCards.end() && node->profileDevice >= 0) {
		const Card::Route* route = NULL;
		for (size_t i = 0; i < card->second->routes.size(); i++) {
			if (card->second->routes[i].device == node->profileDevice) {
				route = &card->second->routes[i];
				break;
			}
		}
		if (route != NULL) {
			spa_pod_frame frame;
			spa_pod_builder_push_object(&builder, &frame,
				SPA_TYPE_OBJECT_ParamRoute, SPA_PARAM_Route);
			spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_index, 0);
			spa_pod_builder_int(&builder, route->index);
			spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_device, 0);
			spa_pod_builder_int(&builder, route->device);
			spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_props, 0);
			write_props(&builder, setVolume, volumes, channels, setMute, muted);
			spa_pod_builder_prop(&builder, SPA_PARAM_ROUTE_save, 0);
			spa_pod_builder_bool(&builder, true);
			spa_pod* pod = (spa_pod*)spa_pod_builder_pop(&builder, &frame);

			int result = pw_device_set_param(
				(pw_device*)card->second->proxy, SPA_PARAM_Route, 0, pod);
			return result < 0 ? B_ERROR : B_OK;
		}
	}

	spa_pod* pod = write_props(&builder, setVolume, volumes, channels,
		setMute, muted);
	int result = pw_node_set_param((pw_node*)node->proxy, SPA_PARAM_Props, 0,
		pod);
	return result < 0 ? B_ERROR : B_OK;
}
