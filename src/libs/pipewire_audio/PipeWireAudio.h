/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PIPEWIRE_AUDIO_H
#define PIPEWIRE_AUDIO_H


#include <map>
#include <vector>

#include <Messenger.h>
#include <String.h>


struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_registry;
struct pw_metadata;
struct pw_stream;


//! What the window shows; copied out of the PipeWire thread.
struct SoundProfile {
	int32			index;
	BString			name;
	BString			description;
	bool			available;
};


struct SoundCard {
	uint32			id;
	BString			name;
	BString			description;
	std::vector<SoundProfile> profiles;
	int32			activeProfile;
		// index of the profile in use, -1 if unknown
};


struct SoundEndpoint {
	uint32			id;
	uint32			cardID;
		// the SoundCard it belongs to, or UINT32_MAX
	BString			name;
		// node.name, what a stream targets
	BString			description;
	bool			output;
		// a sink (playback) rather than a source (capture)
	bool			isDefault;
	float			volume;
		// 0 to 1, as the user sees it (cubic, like other desktops)
	bool			muted;
	bool			hasVolume;
};


struct SoundState {
	bool			connected;
	std::vector<SoundCard> cards;
	std::vector<SoundEndpoint> endpoints;
};


/*!	The sound cards, outputs and inputs PipeWire knows, and the controls
	the window needs: the default output and input, the volume and mute of
	each, the card's profile, and a test sound. Everything PipeWire sends
	arrives on its own thread; the target messenger then gets a
	kMsgAudioChanged, and Snapshot() hands out a copy.
*/
class PipeWireAudio {
public:
								PipeWireAudio(BMessenger target);
								~PipeWireAudio();

			void				SetTarget(BMessenger target);
				// who gets kMsgAudioChanged from now on; it gets one at once

			status_t			Init();
			status_t			Sync(bigtime_t timeout);
				// waits until PipeWire told what it has: the outputs and
				// inputs, their volumes, the defaults

			void				Snapshot(SoundState& state);
			bool				GetDefault(bool output,
									SoundEndpoint& endpoint);
				// the output (or input) programs use now

			status_t			SetDefault(bool output, const char* name);
			status_t			SetVolume(uint32 endpointID, float volume);
			status_t			SetMuted(uint32 endpointID, bool muted);
			status_t			SetProfile(uint32 cardID, int32 profile);

			status_t			PlayTestSound(const char* sinkName);
			void				StopTestSound();
			bool				IsPlayingTestSound();

	struct Card;
	struct Node;

			void				_Changed();
				// on PipeWire's thread: tells the target, once until the
				// next Snapshot()

private:
	static	void				_Global(void* data, uint32_t id,
									uint32_t permissions, const char* type,
									uint32_t version,
									const struct spa_dict* props);
	static	void				_GlobalRemove(void* data, uint32_t id);
	static	int					_MetadataProperty(void* data,
									uint32_t subject, const char* key,
									const char* type, const char* value);
	static	void				_TestProcess(void* data);
	static	void				_CoreDone(void* data, uint32_t id, int seq);
	static	void				_CoreError(void* data, uint32_t id, int seq,
									int res, const char* message);

	static	void				_NumberSameNames(SoundState& state);
			status_t			_SetNodeControls(Node* node, bool setVolume,
									float volume, bool setMute, bool muted);

			BMessenger			fTarget;
			pw_thread_loop*		fLoop;
			pw_context*			fContext;
			pw_core*			fCore;
			pw_registry*		fRegistry;
			void*				fRegistryListener;
			void*				fCoreListener;
			int					fSyncSeq;
			bool				fSyncDone;
			bool				fCoreFailed;
			pw_metadata*		fMetadata;
			uint32				fMetadataID;
			void*				fMetadataListener;
			std::map<uint32, Card*> fCards;
			std::map<uint32, Node*> fNodes;
			BString				fDefaultSink;
			BString				fDefaultSource;
			bool				fChangePending;

			pw_stream*			fTestStream;
			void*				fTestListener;
			uint64				fTestFrame;
			bool				fTestDone;
};


static const uint32 kMsgAudioChanged = 'auch';
static const uint32 kMsgTestSoundDone = 'tsdn';


#endif	// PIPEWIRE_AUDIO_H
