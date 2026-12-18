/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef KMS_GLES_H
#define KMS_GLES_H


/*	The GPU pass of the KMS backend (VOS_HAVE_KMS_EGL): EGL on the device's
	GBM, one GLES2 context. Each scan-out is a gbm_surface of its buffer's
	size; a frame uploads the damaged parts of app_server's frame buffer
	(what Painter drew, B_RGB32) into a texture of the region's size and
	draws it into the surface, filtered to the monitor's size there: the
	fractional render scale's resample costs the CPU nothing. Only the part
	of the surface the buffer's age says is out of date is drawn.

	All calls come from one thread (the device's present thread).
*/


#include "KmsLayout.h"

#include <map>
#include <mutex>

#include <vector>


struct gbm_bo;
struct gbm_device;
struct KmsGlTarget;
struct KmsGlImport;




class KmsGles {
public:
								KmsGles();
								~KmsGles();

			status_t			Init(gbm_device* device);
			void				Uninit();
			bool				IsInitialized() const { return fDisplay != NULL; }
			// llvmpipe/softpipe: the CPU path is faster than that
			bool				IsSoftware() const { return fSoftware; }
			const char*			Renderer() const { return fRenderer; }
			int32				MaxTextureSize() const
									{ return fMaxTextureSize; }

			// a surface of width x height showing a region of
			// regionWidth x regionHeight at destination
			KmsGlTarget*		CreateTarget(uint32 width, uint32 height,
									uint32 regionWidth, uint32 regionHeight,
									const KmsRect& destination,
									status_t* error = NULL);
			void				DestroyTarget(KmsGlTarget* target);

			/*!	Draws a frame: \a damage are the parts of the region (region
				coordinates) that changed since the last frame, \a source
				the region's first pixel in the frame buffer. Returns the
				frame's buffer object, locked until ReleaseFrame(). */
			gbm_bo*				Render(KmsGlTarget* target,
									const uint8* source,
									uint32 sourceBytesPerRow,
									const std::vector<KmsRect>& damage,
									bool full,
									const std::vector<KmsOverlay>& overlays,
									const std::vector<KmsRect>&
										overlayDamage);
			/*!	The overlays draw over the frame buffer on top of a frame;
				\a overlayDamage (region pixels) are repainted without the
				frame buffer being uploaded again: an overlay's buffer
				changes without app_server drawing. */
			bool				SupportsOverlays() const
									{ return fUploadProgram != 0; }
			// may be called from any thread: the import goes at the
			// next frame
			// \a released(cookie), if given, once its import is gone
			// Drops the imports of the buffers forgotten so far, and tells
			// their owners. Called by the present thread after all of a
			// cycle's frames (which share one snapshot of the overlays) are
			// drawn, so none of them still reads a forgotten buffer.
			void				DropForgotten(KmsGlTarget* target);
			void				ForgetOverlay(uint64 buffer,
									void (*released)(void*) = NULL,
									void* cookie = NULL);
			void				ReleaseFrame(KmsGlTarget* target, gbm_bo* bo);

private:
			bool				_MakeCurrent(KmsGlTarget* target);
			bool				_InitOverlays();
			KmsGlImport*		_Import(const KmsOverlay& overlay);
	static	uint32				_OpaqueFourcc(uint32 fourcc);
			void				_DropForgotten();
			void				_DrawOverlays(KmsGlTarget* target,
									const std::vector<KmsOverlay>& overlays);
			void				_UploadRect(const uint8* source,
									uint32 bytesPerRow, const KmsRect& rect);
			void				_Upload(KmsGlTarget* target,
									const uint8* source,
									uint32 sourceBytesPerRow,
									const KmsRect& rect);

			void*				fDisplay;		// EGLDisplay
			void*				fConfig;		// EGLConfig
			void*				fContext;		// EGLContext
			gbm_device*			fDevice;
			uint32				fProgram;
			int32				fPositionLocation;
			int32				fTextureLocation;
			bool				fUnpackSubimage;
			bool				fBufferAge;
			bool				fSoftware;
			int32				fMaxTextureSize;
			char				fRenderer[128];
			std::vector<uint8>	fStaging;

			// overlays
			uint32				fOverlayProgram;
			int32				fOverlayPositionLocation;
			int32				fOverlayCoordinateLocation;
			int32				fOverlayFrameLocation;
			int32				fOverlayImageLocation;
			int32				fOverlayKeyedLocation;
			int32				fOverlayKeyLocation;
			// where a dma-buf cannot be imported (a virtual GPU): the
			// overlay uploaded from its pixels, one copy
			uint32				fUploadProgram;
			int32				fUploadFrameLocation;
			int32				fUploadImageLocation;
			int32				fUploadKeyedLocation;
			int32				fUploadKeyLocation;
			bool				fImportFailed;
			std::map<uint64, KmsGlImport*> fImports;
			std::mutex			fForgottenLock;
			struct Forgotten {
				uint64			buffer;
				void			(*released)(void*);
				void*			cookie;
			};
			std::vector<Forgotten>	fForgotten;
};


#endif	// KMS_GLES_H
