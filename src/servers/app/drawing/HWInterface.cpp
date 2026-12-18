/*
 * Copyright 2026, Dario Casalinuovo. All rights reserved.
 * Copyright 2005-2012, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stephan Aßmus <superstippi@gmx.de>
 */


#include "HWInterface.h"

#include "DisplayProfile.h"

#include <new>
#include <Autolock.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <OS.h>

#include <vesa/vesa_info.h>

#include "drawing_support.h"

#include <Autolock.h>

#include "DrawingEngine.h"
#include "GlobalSubpixelSettings.h"
#include "RenderingBuffer.h"
#include "SystemPalette.h"


using std::nothrow;


HWInterfaceListener::HWInterfaceListener()
{
}


HWInterfaceListener::~HWInterfaceListener()
{
}


// #pragma mark - HWInterface


HWInterface::HWInterface()
	:
	BRWLocker("hw interface lock"),
	fFloatingOverlaysLock("floating overlays lock"),
	fStaleLock("stale drawing buffer"),
	fHasStale(0),
	fPublishLock("publish lock"),
	fDefersPublish(false),
	fTracePublish(false),
	fStatRects(0),
	fStatBatches(0),
	fStatTimeouts(0),
	fStatBatchTimeouts(0),
	fCursor(NULL),
	fDragBitmap(NULL),
	fDragBitmapOffset(0, 0),
	fCursorAndDragBitmap(NULL),
	fCursorVisible(false),
	fSoftwareScale(100),
	fRenderScale(100),
	fLogicalWidth(0),
	fLogicalHeight(0),
	fCursorObscured(false),
	fHardwareCursorEnabled(false),
	fCursorLocation(0, 0),
	fVGADevice(-1),
	fListeners(20)
{
}


HWInterface::~HWInterface()
{
}


status_t
HWInterface::Initialize()
{
	return BRWLocker::InitCheck();
}


DrawingEngine*
HWInterface::CreateDrawingEngine()
{
	return new(std::nothrow) DrawingEngine(this);
}


EventStream*
HWInterface::CreateEventStream()
{
	return NULL;
}


status_t
HWInterface::GetAccelerantPath(BString &path)
{
	return B_ERROR;
}


status_t
HWInterface::GetDriverPath(BString &path)
{
	return B_ERROR;
}


void
HWInterface::OnSeatEnabled()
{
}


void
HWInterface::OnSeatDisabled()
{
}


status_t
HWInterface::GetPreferredMode(display_mode* mode)
{
	return B_NOT_SUPPORTED;
}


status_t
HWInterface::GetMonitorInfo(monitor_info* info)
{
	return B_NOT_SUPPORTED;
}


// #pragma mark -


void
HWInterface::SetCursor(ServerCursor* cursor)
{
	if (!fFloatingOverlaysLock.Lock())
		return;

	if (fSourceCursor.Get() != cursor || fCursor.Get() == NULL
		|| (fCursor->PixelScale() != RenderScaleFactor() && cursor != NULL)) {
		BRect oldFrame = _CursorFrame();

		fSourceCursor.SetTo(cursor);
		if (cursor != NULL && cursor->PixelScale() != RenderScaleFactor())
			fCursor.SetTo(_CursorAtRenderScale(cursor), true);
		else
			fCursor.SetTo(cursor);

		Invalidate(oldFrame);

		_AdoptDragBitmap();
		Invalidate(_CursorFrame());
	}
	fFloatingOverlaysLock.Unlock();
}


ServerCursorReference
HWInterface::Cursor() const
{
	if (!fFloatingOverlaysLock.Lock())
		return ServerCursorReference(NULL);

	fFloatingOverlaysLock.Unlock();
	return fCursor;
}


ServerCursorReference
HWInterface::CursorAndDragBitmap() const
{
	if (!fFloatingOverlaysLock.Lock())
		return ServerCursorReference(NULL);

	fFloatingOverlaysLock.Unlock();
	return fCursorAndDragBitmap;
}


void
HWInterface::SetCursorVisible(bool visible)
{
	if (!fFloatingOverlaysLock.Lock())
		return;

	if (fCursorVisible != visible) {
		// NOTE: _CursorFrame() will
		// return an invalid rect if
		// fCursorVisible == false!
		if (visible) {
			fCursorVisible = visible;
			fCursorObscured = false;
			IntRect r = _CursorFrame();

			_DrawCursor(r);
			Invalidate(r);
		} else {
			IntRect r = _CursorFrame();
			fCursorVisible = visible;

			_RestoreCursorArea();
			Invalidate(r);
		}
	}
	fFloatingOverlaysLock.Unlock();
}


bool
HWInterface::IsCursorVisible()
{
	bool visible = true;
	if (fFloatingOverlaysLock.Lock()) {
		visible = fCursorVisible;
		fFloatingOverlaysLock.Unlock();
	}
	return visible;
}


void
HWInterface::ObscureCursor()
{
	if (!fFloatingOverlaysLock.Lock())
		return;

	if (!fCursorObscured) {
		SetCursorVisible(false);
		fCursorObscured = true;
	}
	fFloatingOverlaysLock.Unlock();
}


void
HWInterface::MoveCursorTo(float x, float y)
{
	if (!fFloatingOverlaysLock.Lock())
		return;

	BPoint p(x, y);
	if (p != fCursorLocation) {
		// unhide cursor if it is obscured only
		if (fCursorObscured) {
			SetCursorVisible(true);
		}
		IntRect oldFrame = _CursorFrame();
		fCursorLocation = p;
		if (fCursorVisible) {
			// Invalidate and _DrawCursor would not draw
			// anything if the cursor is hidden
			// (invalid cursor frame), but explicitly
			// testing for it here saves us some cycles
			if (fCursorAreaBackup.IsSet()) {
				// means we have a software cursor which we need to draw
				_RestoreCursorArea();
				_DrawCursor(_CursorFrame());
			}
			IntRect newFrame = _CursorFrame();
			if (newFrame.Intersects(oldFrame))
				Invalidate(oldFrame | newFrame);
			else {
				Invalidate(oldFrame);
				Invalidate(newFrame);
			}
		}
	}
	fFloatingOverlaysLock.Unlock();
}


BPoint
HWInterface::CursorPosition()
{
	BPoint location;
	if (fFloatingOverlaysLock.Lock()) {
		location = fCursorLocation;
		fFloatingOverlaysLock.Unlock();
	}
	return location;
}


void
HWInterface::SetDragBitmap(const ServerBitmap* bitmap,
	const BPoint& offsetFromCursor)
{
	// The old cursor area, the new image and its redraw show as one frame.
	const bool batch = BeginPublishBatch();
	if (fFloatingOverlaysLock.Lock()) {
		fDragBitmap.SetTo((ServerBitmap*)bitmap, false);
		fDragBitmapOffset = offsetFromCursor;
		_AdoptDragBitmap();
		fFloatingOverlaysLock.Unlock();
	}
	if (batch)
		FinishPublishBatch();
}


status_t
HWInterface::GetDisplayOutputs(display_output** _outputs, uint32* _count)
{
	return B_UNSUPPORTED;
}


status_t
HWInterface::SetSoftwareScale(uint16 percent)
{
	if (percent < 100 || percent > 400)
		return B_BAD_VALUE;
	fSoftwareScale = percent;
	return B_OK;
}


status_t
HWInterface::SetRenderScale(uint16 percent)
{
	if (percent < 100 || percent > 400)
		return B_BAD_VALUE;
	if (percent == fRenderScale)
		return B_OK;
	fRenderScale = percent;
	gRenderScale = percent / 100.0f;

	// the cursor bitmap is kept at the buffer's density
	if (fFloatingOverlaysLock.Lock()) {
		if (fSourceCursor.Get() != NULL) {
			if (fSourceCursor->PixelScale() != RenderScaleFactor())
				fCursor.SetTo(_CursorAtRenderScale(fSourceCursor.Get()), true);
			else
				fCursor = fSourceCursor;
		}
		_AdoptDragBitmap();
		fFloatingOverlaysLock.Unlock();
	}
	return B_OK;
}


void
HWInterface::SetLogicalSize(int32 width, int32 height)
{
	fLogicalWidth = width;
	fLogicalHeight = height;
}


/*!	The logical size is what the layout says when there is one; otherwise
	the front buffer is the logical size times the software scale or the
	render scale.
*/
int32
HWInterface::LogicalWidth() const
{
	if (fLogicalWidth > 0)
		return fLogicalWidth;
	RenderingBuffer* front = FrontBuffer();
	if (front == NULL)
		return 0;
	uint16 scale = fSoftwareScale != 100 ? fSoftwareScale : fRenderScale;
	return (front->Width() * 100 + scale / 2) / scale;
}


int32
HWInterface::LogicalHeight() const
{
	if (fLogicalHeight > 0)
		return fLogicalHeight;
	RenderingBuffer* front = FrontBuffer();
	if (front == NULL)
		return 0;
	uint16 scale = fSoftwareScale != 100 ? fSoftwareScale : fRenderScale;
	return (front->Height() * 100 + scale / 2) / scale;
}


int32
HWInterface::BackBufferWidth() const
{
	RenderingBuffer* front = FrontBuffer();
	if (front == NULL)
		return 0;
	if (fSoftwareScale == 100)
		return front->Width();
	return (LogicalWidth() * fRenderScale + 50) / 100;
}


int32
HWInterface::BackBufferHeight() const
{
	RenderingBuffer* front = FrontBuffer();
	if (front == NULL)
		return 0;
	if (fSoftwareScale == 100)
		return front->Height();
	return (LogicalHeight() * fRenderScale + 50) / 100;
}


status_t
HWInterface::GetDisplayOutputModes(uint32 id, display_mode** _modes,
	uint32* _count)
{
	return B_UNSUPPORTED;
}


status_t
HWInterface::SetDisplayLayout(const display_output_config* configs,
	uint32 count, bool switchMode)
{
	return B_UNSUPPORTED;
}


// #pragma mark -


RenderingBuffer*
HWInterface::DrawingBuffer() const
{
	if (IsDoubleBuffered())
		return BackBuffer();
	return FrontBuffer();
}


// Invalidations of the thread inside a drawing batch.
static __thread HWInterface* sBatchOwner = NULL;
static __thread BRegion* sBatch = NULL;
// How the publish in progress on this thread was reached.
static __thread const char* sPublishKind = NULL;


void
HWInterface::SetPublishKind(const char* kind)
{
	sPublishKind = kind;
}


// VOS_COMPOSE_HOLD_STATS: big publishes, and the same one twice in 20 ms.
void
HWInterface::_TracePublish(const BRect& frame, const char* kind)
{
	if (!fTracePublish || !frame.IsValid()
		|| (frame.Width() + 1) * (frame.Height() + 1) < 10000)
		return;

	static BLocker sLock;
	static bigtime_t sSecond = 0;
	static int32 sLines = 0;
	static BRect sLastFrame;
	static bigtime_t sLastAt = 0;
	static thread_id sLastThread = -1;

	const bigtime_t now = system_time();
	const thread_id thread = find_thread(NULL);

	BAutolock locker(sLock);
	const bool twice = sLastThread == thread && sLastFrame == frame
		&& now - sLastAt < 20000;
	const bigtime_t gap = now - sLastAt;
	sLastFrame = frame;
	sLastAt = now;
	sLastThread = thread;
	if (now - sSecond >= 1000000) {
		sSecond = now;
		sLines = 0;
	}
	if (sLines >= 20)
		return;
	sLines++;

	// Looked up once per thread, only when a line is printed.
	static __thread char sThreadName[32];
	static __thread bool sThreadNamed = false;
	if (!sThreadNamed) {
		thread_info info;
		if (get_thread_info(thread, &info) == B_OK)
			strlcpy(sThreadName, info.name, sizeof(sThreadName));
		sThreadNamed = true;
	}
	fprintf(stderr, "publish-big: %s thread=\"%s\" rect=(%d,%d,%d,%d) "
		"kind=%s\n", twice ? "TWICE" : "once", sThreadName,
		(int)frame.left, (int)frame.top, (int)frame.right, (int)frame.bottom,
		kind != NULL ? kind : "direct");
	if (twice)
		fprintf(stderr, "publish-big: twice gap=%lldus\n", (long long)gap);
}


/*! The object needs to be already locked!
*/
status_t
HWInterface::InvalidateRegion(const BRegion& region)
{
	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		status_t result = Invalidate(region.RectAt(i));
		if (result != B_OK)
			return result;
	}

	return B_OK;
}


/*!	The drawing buffer is out of date in \a region (frame buffer pixels):
	a direct window put newer pixels only into the frame buffer there. Only
	where the drawing buffer is a copy of the screen of its own (double
	buffered).
*/
void
HWInterface::MarkStale(const BRegion& region)
{
	if (!IsDoubleBuffered() || region.CountRects() == 0)
		return;
	BAutolock _(fStaleLock);
	fStaleRegion.Include(&region);
	if (BackBuffer() != NULL) {
		BRegion bounds((BRect)BackBuffer()->Bounds());
		fStaleRegion.IntersectWith(&bounds);
	}
	atomic_set(&fHasStale, fStaleRegion.CountRects() > 0 ? 1 : 0);
}


/*!	Before the drawing buffer is read as the screen's contents in \a region
	(moved, read back): its out of date parts there are taken from the frame
	buffer, and are current from then on. Read locked.
*/
void
HWInterface::RefreshStale(const BRegion& region)
{
	if (atomic_get(&fHasStale) == 0)
		return;
	RenderingBuffer* front = FrontBuffer();
	RenderingBuffer* back = BackBuffer();
	if (front == NULL || back == NULL || front == back)
		return;

	BAutolock _(fStaleLock);
	BRegion refresh(fStaleRegion);
	refresh.IntersectWith(&region);
	BRegion bounds((BRect)front->Bounds());
	refresh.IntersectWith(&bounds);
	int32 count = refresh.CountRects();
	if (count == 0)
		return;

	uint32 frontBPR = front->BytesPerRow();
	uint32 backBPR = back->BytesPerRow();
	for (int32 i = 0; i < count; i++) {
		clipping_rect r = refresh.RectAtInt(i);
		size_t bytes = (r.right - r.left + 1) * 4;
		const uint8* src = (const uint8*)front->Bits() + r.top * frontBPR
			+ r.left * 4;
		uint8* dst = (uint8*)back->Bits() + r.top * backBPR + r.left * 4;
		for (int32 y = r.top; y <= r.bottom; y++) {
			memcpy(dst, src, bytes);
			src += frontBPR;
			dst += backBPR;
		}
	}
	fStaleRegion.Exclude(&refresh);
	atomic_set(&fHasStale, fStaleRegion.CountRects() > 0 ? 1 : 0);
}


//!	The buffers change (a mode change): nothing in them is out of date.
void
HWInterface::ForgetStale()
{
	BAutolock _(fStaleLock);
	fStaleRegion.MakeEmpty();
	atomic_set(&fHasStale, 0);
}


/*! The object needs to be already locked!
*/
status_t
HWInterface::Invalidate(const BRect& frame)
{
	if (sBatchOwner == this && sBatch != NULL) {
		if (sBatch->CountRects() > 64)
			sBatch->Set(sBatch->Frame());
		sBatch->Include(frame);
		return B_OK;
	}

	BRegion rest(frame);
	if (_HoldUpdating(frame, rest)) {
		for (int32 i = 0; i < rest.CountRects(); i++)
			_InvalidateNow(rest.RectAt(i));
		return B_OK;
	}

	return _InvalidateNow(frame);
}


status_t
HWInterface::_InvalidateNow(const BRect& frame)
{
	if (atomic_get(&fHasStale) != 0) {
		// drawn into: the drawing buffer is the current one there
		BAutolock _(fStaleLock);
		fStaleRegion.Exclude(frame);
		atomic_set(&fHasStale, fStaleRegion.CountRects() > 0 ? 1 : 0);
	}
	_NotifyFrameCommitted(frame);
	_TracePublish(frame, sPublishKind);

	if (IsDoubleBuffered())
		return CopyBackToFront(frame);

	return B_OK;
}


static const bigtime_t kUpdateHoldMax = 200000;


// What other threads' updates are drawing is kept out of rest and held.
bool
HWInterface::_HoldUpdating(const BRect& frame, BRegion& rest)
{
	BAutolock locker(fPublishLock);
	if (fUpdating.empty())
		return false;
	const bigtime_t now = system_time();
	const thread_id thread = find_thread(NULL);
	BRegion others;
	for (std::map<const void*, UpdateHold>::iterator it = fUpdating.begin();
			it != fUpdating.end(); ++it) {
		if (it->second.thread != thread && now - it->second.at < kUpdateHoldMax)
			others.Include(&it->second.region);
	}
	BRegion hit(frame);
	hit.IntersectWith(&others);
	if (hit.CountRects() == 0)
		return false;
	fHeld.Include(&hit);
	rest.Exclude(&others);
	return true;
}


void
HWInterface::BeginUpdateRegion(const void* owner, const BRegion& region)
{
	if (!fDefersPublish)
		return;
	BAutolock locker(fPublishLock);
	UpdateHold& hold = fUpdating[owner];
	_ToBufferRegion(region, hold.region);
	hold.thread = find_thread(NULL);
	hold.at = system_time();
	locker.Unlock();
	WakePublisher();
}


// Parallel access held by the caller when publishing.
void
HWInterface::EndUpdateRegion(const void* owner, bool publish)
{
	BRegion ready;
	{
		BAutolock locker(fPublishLock);
		std::map<const void*, UpdateHold>::iterator it = fUpdating.find(owner);
		if (it == fUpdating.end())
			return;
		ready = fHeld;
		ready.IntersectWith(&it->second.region);
		fUpdating.erase(it);
		for (it = fUpdating.begin(); it != fUpdating.end(); ++it)
			ready.Exclude(&it->second.region);
		fHeld.Exclude(&ready);
	}
	if (publish && ready.CountRects() > 0) {
		sPublishKind = "update-held";
		Publish(ready);
		sPublishKind = NULL;
	} else if (ready.CountRects() > 0) {
		{
			BAutolock locker(fPublishLock);
			fHeld.Include(&ready);
		}
		WakePublisher();
	}
}


/*!	\a region in desktop units as buffer pixels, rounded as the
	DrawingEngine rounds what it draws (see DrawingEngine::_ScaleRegion()).
	Publishing and Invalidate() work in buffer pixels.
*/
void
HWInterface::_ToBufferRegion(const BRegion& region, BRegion& buffer) const
{
	if (fRenderScale == 100) {
		buffer = region;
		return;
	}
	const float scale = RenderScaleFactor();
	buffer.MakeEmpty();
	const int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect r = region.RectAtInt(i);
		r.left = (int32)floorf(r.left * scale);
		r.top = (int32)floorf(r.top * scale);
		r.right = (int32)floorf((r.right + 1) * scale) - 1;
		r.bottom = (int32)floorf((r.bottom + 1) * scale) - 1;
		buffer.Include(r);
	}
}


status_t
HWInterface::Publish(const BRegion& region)
{
	atomic_add(&fStatRects, region.CountRects());
	return InvalidateRegion(region);
}


bigtime_t
HWInterface::RefreshPeriod(const BRect& frame)
{
	display_mode mode;
	GetMode(&mode);
	if (mode.timing.pixel_clock == 0)
		return 16667;
	return (bigtime_t)((uint64)mode.timing.h_total * mode.timing.v_total
		* 1000 / mode.timing.pixel_clock);
}


bool
HWInterface::BeginPublishBatch()
{
	if (sBatch != NULL)
		return false;
	sBatch = new(nothrow) BRegion;
	sBatchOwner = sBatch != NULL ? this : NULL;
	if (sBatch == NULL)
		return false;
	atomic_add(&fStatBatches, 1);
	return true;
}


// Parallel access held by the caller.
void
HWInterface::EndPublishBatch()
{
	if (sBatch == NULL || sBatchOwner != this)
		return;
	BRegion* region = sBatch;
	sBatch = NULL;
	sBatchOwner = NULL;
	if (region->CountRects() > 0) {
		const char* outer = sPublishKind;
		if (outer == NULL)
			sPublishKind = "batch-end";
		Publish(*region);
		sPublishKind = outer;
	}
	delete region;
}


void
HWInterface::FinishPublishBatch()
{
	if (LockParallelAccess()) {
		EndPublishBatch();
		UnlockParallelAccess();
	} else if (sBatchOwner == this && sBatch != NULL) {
		delete sBatch;
		sBatch = NULL;
		sBatchOwner = NULL;
	}
}


void
HWInterface::DeferPublish(const void* owner, const BRegion& region,
	bigtime_t maxAge)
{
	if (region.CountRects() == 0) {
		CancelPublish(owner);
		return;
	}
	// No output thread to expire it: publish at once, as legacy did.
	if (!fDefersPublish) {
		BRegion buffer;
		_ToBufferRegion(region, buffer);
		sPublishKind = "defer-now";
		Publish(buffer);
		sPublishKind = NULL;
		return;
	}
	BAutolock locker(fPublishLock);
	const bool fresh = fDeferred.find(owner) == fDeferred.end();
	DeferredPublish& entry = fDeferred[owner];
	_ToBufferRegion(region, entry.region);
	// A merged entry keeps its age, so steady redraws cannot starve it.
	if (fresh)
		entry.at = system_time();
	entry.maxAge = maxAge;
	locker.Unlock();
	WakePublisher();
}


// Parallel access held by the caller.
void
HWInterface::FlushPublish(const void* owner)
{
	BRegion region;
	{
		BAutolock locker(fPublishLock);
		std::map<const void*, DeferredPublish>::iterator it
			= fDeferred.find(owner);
		if (it == fDeferred.end())
			return;
		region = it->second.region;
		fDeferred.erase(it);
	}
	sPublishKind = "flush";
	Publish(region);
	sPublishKind = NULL;
}


void
HWInterface::CancelPublish(const void* owner)
{
	BAutolock locker(fPublishLock);
	fDeferred.erase(owner);
}


void
HWInterface::ExpirePublishes()
{
	BRegion due;
	{
		BAutolock locker(fPublishLock);
		const bigtime_t now = system_time();
		for (std::map<const void*, DeferredPublish>::iterator it
				= fDeferred.begin(); it != fDeferred.end();) {
			if (now - it->second.at >= it->second.maxAge) {
				due.Include(&it->second.region);
				atomic_add(&fStatTimeouts, 1);
				fDeferred.erase(it++);
			} else
				++it;
		}
		// Updates that never ended, and what they kept back.
		BRegion live;
		for (std::map<const void*, UpdateHold>::iterator it
				= fUpdating.begin(); it != fUpdating.end();) {
			if (now - it->second.at >= kUpdateHoldMax)
				fUpdating.erase(it++);
			else {
				live.Include(&it->second.region);
				++it;
			}
		}
		BRegion free(fHeld);
		free.Exclude(&live);
		fHeld.Exclude(&free);
		due.Include(&free);
	}
	if (due.CountRects() > 0) {
		sPublishKind = "expire-timeout";
		Publish(due);
		sPublishKind = NULL;
	}
}


bool
HWInterface::HasDeferredPublish()
{
	BAutolock locker(fPublishLock);
	return !fDeferred.empty() || !fUpdating.empty()
		|| fHeld.CountRects() > 0;
}


bigtime_t
HWInterface::NextPublishDeadline(bool* held)
{
	BAutolock locker(fPublishLock);
	bigtime_t due = 0;
	*held = false;
	for (std::map<const void*, DeferredPublish>::iterator it
			= fDeferred.begin(); it != fDeferred.end(); ++it) {
		const bigtime_t at = it->second.at + it->second.maxAge;
		if (due == 0 || at < due)
			due = at;
	}
	for (std::map<const void*, UpdateHold>::iterator it
			= fUpdating.begin(); it != fUpdating.end(); ++it) {
		const bigtime_t at = it->second.at + kUpdateHoldMax;
		if (due == 0 || at < due)
			due = at;
	}
	if (fHeld.CountRects() > 0) {
		*held = due == 0 || fDeferred.empty();
		if (fUpdating.empty())
			due = 1;
	}
	return due;
}


RenderingBuffer*
HWInterface::PublishedBuffer() const
{
	return FrontBuffer();
}


void
HWInterface::TakePublishStats(uint32& rects, uint32& batches, uint32& timeouts)
{
	rects = (uint32)atomic_get_and_set(&fStatRects, 0);
	batches = (uint32)atomic_get_and_set(&fStatBatches, 0);
	timeouts = (uint32)atomic_get_and_set(&fStatTimeouts, 0);
}


/*! The object must already be locked!
*/
status_t
HWInterface::CopyBackToFront(const BRect& frame)
{
	RenderingBuffer* frontBuffer = FrontBuffer();
	RenderingBuffer* backBuffer = BackBuffer();

	if (!backBuffer || !frontBuffer)
		return B_NO_INIT;

	// we need to mess with the area, but it is const
	IntRect area(frame);
	IntRect bufferClip(backBuffer->Bounds());

	if (area.IsValid() && area.Intersects(bufferClip)) {

		// make sure we don't copy out of bounds
		area = bufferClip & area;

		bool cursorLocked = fFloatingOverlaysLock.Lock();

		BRegion region((BRect)area);
		if (IsDoubleBuffered())
			region.Exclude((clipping_rect)_CursorFrame());

		_CopyBackToFront(region);

		_DrawCursor(area);

		if (cursorLocked)
			fFloatingOverlaysLock.Unlock();

		return B_OK;
	}
	return B_BAD_VALUE;
}


status_t
HWInterface::CopyBackToFront(const BRegion& region)
{
	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++)
		CopyBackToFront(region.RectAt(i));
	return B_OK;
}


void
HWInterface::_CopyBackToFront(/*const*/ BRegion& region)
{
	RenderingBuffer* backBuffer = BackBuffer();

	uint32 srcBPR = backBuffer->BytesPerRow();
	uint8* src = (uint8*)backBuffer->Bits();

	int32 count = region.CountRects();
	for (int32 i = 0; i < count; i++) {
		clipping_rect r = region.RectAtInt(i);
		// offset to left top pixel in source buffer (always B_RGBA32)
		uint8* srcOffset = src + r.top * srcBPR + r.left * 4;
		_CopyToFront(srcOffset, srcBPR, r.left, r.top, r.right, r.bottom);
	}
}


// #pragma mark -


overlay_token
HWInterface::AcquireOverlayChannel()
{
	return NULL;
}


void
HWInterface::ReleaseOverlayChannel(overlay_token token)
{
}


status_t
HWInterface::AcquireOverlayPlane(color_space /*space*/, uint32 /*width*/,
	uint32 /*height*/, OverlayPlane** _plane)
{
	if (_plane != NULL)
		*_plane = NULL;
	return B_UNSUPPORTED;
}


status_t
HWInterface::AcquireOverlayPlaneForBitmap(ServerBitmap* /*bitmap*/,
	OverlayPlane** _plane, const BRect& /*destination*/)
{
	if (_plane != NULL)
		*_plane = NULL;
	return B_UNSUPPORTED;
}


void
HWInterface::ReleaseOverlayPlane(OverlayPlane* /*plane*/)
{
}


status_t
HWInterface::AcquireComposeForBitmap(ServerBitmap* /*bitmap*/,
	OverlayPlane** _plane, const BRect& /*destination*/,
	const BRegion& /*visible*/)
{
	if (_plane != NULL)
		*_plane = NULL;
	return B_UNSUPPORTED;
}


status_t
HWInterface::AcquireScanoutForBitmap(ServerBitmap* /*bitmap*/,
	OverlayPlane** _plane, const BRect& /*destination*/)
{
	if (_plane != NULL)
		*_plane = NULL;
	return B_UNSUPPORTED;
}


void
HWInterface::ReleaseScanout(OverlayPlane* /*plane*/)
{
}


status_t
HWInterface::GetOverlayRestrictions(const Overlay* overlay,
	overlay_restrictions* restrictions)
{
	return B_NOT_SUPPORTED;
}


bool
HWInterface::CheckOverlayRestrictions(int32 width, int32 height,
	color_space colorSpace)
{
	return false;
}


const overlay_buffer*
HWInterface::AllocateOverlayBuffer(int32 width, int32 height, color_space space)
{
	return NULL;
}


void
HWInterface::FreeOverlayBuffer(const overlay_buffer* buffer)
{
}


void
HWInterface::ConfigureOverlay(Overlay* overlay)
{
}


void
HWInterface::HideOverlay(Overlay* overlay)
{
}


// #pragma mark -


bool
HWInterface::HideFloatingOverlays(const BRect& area)
{
	if (IsDoubleBuffered())
		return false;
	if (!fFloatingOverlaysLock.Lock())
		return false;
	if (fCursorAreaBackup.IsSet() && !fCursorAreaBackup->cursor_hidden) {
		BRect backupArea(fCursorAreaBackup->left, fCursorAreaBackup->top,
			fCursorAreaBackup->right, fCursorAreaBackup->bottom);
		if (area.Intersects(backupArea)) {
			_RestoreCursorArea();
			// do not unlock the cursor lock
			return true;
		}
	}
	fFloatingOverlaysLock.Unlock();
	return false;
}


bool
HWInterface::HideFloatingOverlays()
{
	if (IsDoubleBuffered())
		return false;
	if (!fFloatingOverlaysLock.Lock())
		return false;

	_RestoreCursorArea();
	return true;
}


void
HWInterface::ShowFloatingOverlays()
{
	if (fCursorAreaBackup.IsSet() && fCursorAreaBackup->cursor_hidden)
		_DrawCursor(_CursorFrame());

	fFloatingOverlaysLock.Unlock();
}


// #pragma mark -


bool
HWInterface::AddListener(HWInterfaceListener* listener)
{
	if (listener && !fListeners.HasItem(listener))
		return fListeners.AddItem(listener);
	return false;
}


void
HWInterface::RemoveListener(HWInterfaceListener* listener)
{
	fListeners.RemoveItem(listener);
}


// #pragma mark -


/*!	Default implementation, can be used as fallback or for software cursor.
	\param area is where we potentially draw the cursor, the cursor
		might be somewhere else, in which case this function does nothing
*/
void
HWInterface::_DrawCursor(IntRect area) const
{
	RenderingBuffer* backBuffer = DrawingBuffer();
	if (!backBuffer || !area.IsValid())
		return;

	IntRect cf = _CursorFrame();

	// make sure we don't copy out of bounds
	area = backBuffer->Bounds() & area;

	if (cf.IsValid() && area.Intersects(cf)) {

		// clip to common area
		area = area & cf;

		int32 width = area.right - area.left + 1;
		int32 height = area.bottom - area.top + 1;

		// make a bitmap from the backbuffer
		// that has the cursor blended on top of it

		// blending buffer
		uint8* buffer = new(std::nothrow) uint8[width * height * 4];
			// TODO: cache this buffer
		if (buffer == NULL)
			return;

		// offset into back buffer
		uint8* src = (uint8*)backBuffer->Bits();
		uint32 srcBPR = backBuffer->BytesPerRow();
		src += area.top * srcBPR + area.left * 4;

		// offset into cursor bitmap
		uint8* crs = (uint8*)fCursorAndDragBitmap->Bits();
		uint32 crsBPR = fCursorAndDragBitmap->BytesPerRow();
		// since area is clipped to cf,
		// the diff between area.top and cf.top is always positive,
		// same for diff between area.left and cf.left
		crs += (area.top - (int32)floorf(cf.top)) * crsBPR
				+ (area.left - (int32)floorf(cf.left)) * 4;

		uint8* dst = buffer;

		if (fCursorAreaBackup.IsSet() && fCursorAreaBackup->buffer
			&& fFloatingOverlaysLock.Lock()) {
			fCursorAreaBackup->cursor_hidden = false;
			// remember which area the backup contains
			fCursorAreaBackup->left = area.left;
			fCursorAreaBackup->top = area.top;
			fCursorAreaBackup->right = area.right;
			fCursorAreaBackup->bottom = area.bottom;
			uint8* bup = fCursorAreaBackup->buffer;
			uint32 bupBPR = fCursorAreaBackup->bpr;

			// blending and backup of drawing buffer
			for (int32 y = area.top; y <= area.bottom; y++) {
				uint8* s = src;
				uint8* c = crs;
				uint8* d = dst;
				uint8* b = bup;

				for (int32 x = area.left; x <= area.right; x++) {
					*(uint32*)b = *(uint32*)s;
					// assumes backbuffer alpha = 255
					// assuming pre-multiplied cursor bitmap
					int a = 255 - c[3];
					d[0] = ((int)(b[0] * a + 255) >> 8) + c[0];
					d[1] = ((int)(b[1] * a + 255) >> 8) + c[1];
					d[2] = ((int)(b[2] * a + 255) >> 8) + c[2];

					s += 4;
					c += 4;
					d += 4;
					b += 4;
				}
				crs += crsBPR;
				src += srcBPR;
				dst += width * 4;
				bup += bupBPR;
			}
			fFloatingOverlaysLock.Unlock();
		} else {
			// blending
			for (int32 y = area.top; y <= area.bottom; y++) {
				uint8* s = src;
				uint8* c = crs;
				uint8* d = dst;
				for (int32 x = area.left; x <= area.right; x++) {
					// assumes backbuffer alpha = 255
					// assuming pre-multiplied cursor bitmap
					uint8 a = 255 - c[3];
					d[0] = ((s[0] * a + 255) >> 8) + c[0];
					d[1] = ((s[1] * a + 255) >> 8) + c[1];
					d[2] = ((s[2] * a + 255) >> 8) + c[2];

					s += 4;
					c += 4;
					d += 4;
				}
				crs += crsBPR;
				src += srcBPR;
				dst += width * 4;
			}
		}
		// copy result to front buffer
		_CopyToFront(buffer, width * 4, area.left, area.top, area.right,
			area.bottom);

		delete[] buffer;
	}
}


/*!	- source is assumed to be already at the right offset
	- source is assumed to be in B_RGBA32 format
	- location in front buffer is calculated
	- conversion from B_RGBA32 to format of front buffer is taken care of
*/
/*!	Enlarges the logical rectangle \a x, \a y - \a right, \a bottom of the
	B_RGBA32 source onto the front buffer, by the software scale. Whole
	scales duplicate pixels, which keeps text crisp; fractional ones
	interpolate. Neighbours outside the source rectangle are taken from
	its edge, which is right for the cursor's private buffer and close
	enough for a partial update of the back buffer.
*/
void
HWInterface::_CopyToFrontScaled(uint8* src, uint32 srcBPR, int32 x, int32 y,
	int32 right, int32 bottom) const
{
	RenderingBuffer* frontBuffer = FrontBuffer();
	RenderingBuffer* backBuffer = BackBuffer();
	// from back buffer pixels to front buffer pixels
	const float scale = (float)frontBuffer->Width() / backBuffer->Width();
	const bool whole = fabsf(scale - roundf(scale)) < 0.001f;

	int32 left = (int32)floorf(x * scale);
	int32 top = (int32)floorf(y * scale);
	int32 physicalRight = (int32)ceilf((right + 1) * scale) - 1;
	int32 physicalBottom = (int32)ceilf((bottom + 1) * scale) - 1;
	if (left < 0)
		left = 0;
	if (top < 0)
		top = 0;
	if (physicalRight > (int32)frontBuffer->Width() - 1)
		physicalRight = frontBuffer->Width() - 1;
	if (physicalBottom > (int32)frontBuffer->Height() - 1)
		physicalBottom = frontBuffer->Height() - 1;
	if (left > physicalRight || top > physicalBottom)
		return;

	const int32 width = physicalRight - left + 1;
	const int32 sourceWidth = right - x + 1;
	const int32 sourceHeight = bottom - y + 1;

	uint8* row = new(std::nothrow) uint8[width * 4];
	int32* column = new(std::nothrow) int32[width];
	uint16* columnWeight = new(std::nothrow) uint16[width];
	if (row == NULL || column == NULL || columnWeight == NULL) {
		delete[] row;
		delete[] column;
		delete[] columnWeight;
		return;
	}

	// where each output column samples the source, relative to the source
	// rectangle, and how far it is towards the next column (in 1/256)
	for (int32 i = 0; i < width; i++) {
		float sourceX = whole ? (left + i) / scale
			: (left + i + 0.5f) / scale - 0.5f;
		float relative = sourceX - x;
		int32 index = (int32)floorf(relative);
		int32 weight = whole ? 0 : (int32)((relative - index) * 256);
		if (index < 0) {
			index = 0;
			weight = 0;
		}
		if (index >= sourceWidth - 1) {
			index = sourceWidth - 1;
			weight = 0;
		}
		column[i] = index;
		columnWeight[i] = weight;
	}

	for (int32 py = top; py <= physicalBottom; py++) {
		float sourceY = whole ? py / scale : (py + 0.5f) / scale - 0.5f;
		float relative = sourceY - y;
		int32 rowIndex = (int32)floorf(relative);
		int32 rowWeight = whole ? 0 : (int32)((relative - rowIndex) * 256);
		if (rowIndex < 0) {
			rowIndex = 0;
			rowWeight = 0;
		}
		if (rowIndex >= sourceHeight - 1) {
			rowIndex = sourceHeight - 1;
			rowWeight = 0;
		}
		const uint8* line0 = src + rowIndex * srcBPR;
		const uint8* line1 = rowWeight != 0 ? line0 + srcBPR : line0;

		uint8* out = row;
		for (int32 i = 0; i < width; i++) {
			const uint8* p00 = line0 + column[i] * 4;
			int32 wx = columnWeight[i];
			if (wx == 0 && rowWeight == 0) {
				out[0] = p00[0];
				out[1] = p00[1];
				out[2] = p00[2];
				out[3] = 255;
			} else {
				const uint8* p01 = wx != 0 ? p00 + 4 : p00;
				const uint8* p10 = line1 + column[i] * 4;
				const uint8* p11 = wx != 0 ? p10 + 4 : p10;
				for (int32 c = 0; c < 3; c++) {
					int32 top = p00[c] * (256 - wx) + p01[c] * wx;
					int32 bottom = p10[c] * (256 - wx) + p11[c] * wx;
					out[c] = (uint8)((top * (256 - rowWeight)
						+ bottom * rowWeight) >> 16);
				}
				out[3] = 255;
			}
			out += 4;
		}
		_CopyRowToFront(row, left, py, width);
	}

	delete[] row;
	delete[] column;
	delete[] columnWeight;
}


/*!	One row of B_RGBA32 pixels to the front buffer at \a x, \a y, converted
	to its color space.
*/
void
HWInterface::_CopyRowToFront(const uint8* row, int32 x, int32 y,
	int32 count) const
{
	RenderingBuffer* frontBuffer = FrontBuffer();
	uint8* dst = (uint8*)frontBuffer->Bits();
	uint32 dstBPR = frontBuffer->BytesPerRow();
	const uint8* srcHandle = row;

	switch (frontBuffer->ColorSpace()) {
		case B_RGB32:
		case B_RGBA32:
			memcpy(dst + y * dstBPR + x * 4, row, count * 4);
			break;

		case B_RGB30:
		{
			uint32* dstHandle = (uint32*)(dst + y * dstBPR + x * 4);
			for (int32 i = 0; i < count; i++, srcHandle += 4) {
				uint32 r = srcHandle[0];
				uint32 g = srcHandle[1];
				uint32 b = srcHandle[2];
				*dstHandle++ = ((r * 1023) / 255) | (((g * 1023) / 255) << 10)
					| (((b * 1023) / 255) << 20);
			}
			break;
		}

		case B_RGB24:
		{
			uint8* dstHandle = dst + y * dstBPR + x * 3;
			for (int32 i = 0; i < count; i++, srcHandle += 4) {
				dstHandle[0] = srcHandle[0];
				dstHandle[1] = srcHandle[1];
				dstHandle[2] = srcHandle[2];
				dstHandle += 3;
			}
			break;
		}

		case B_RGB16:
		{
			uint16* dstHandle = (uint16*)(dst + y * dstBPR + x * 2);
			for (int32 i = 0; i < count; i++, srcHandle += 4) {
				*dstHandle++ = (uint16)(((srcHandle[2] & 0xf8) << 8)
					| ((srcHandle[1] & 0xfc) << 3) | (srcHandle[0] >> 3));
			}
			break;
		}

		case B_RGB15:
		case B_RGBA15:
		{
			uint16* dstHandle = (uint16*)(dst + y * dstBPR + x * 2);
			for (int32 i = 0; i < count; i++, srcHandle += 4) {
				*dstHandle++ = (uint16)(((srcHandle[2] & 0xf8) << 7)
					| ((srcHandle[1] & 0xf8) << 2) | (srcHandle[0] >> 3));
			}
			break;
		}

		case B_CMAP8:
		{
			const color_map* colorMap = SystemColorMap();
			uint8* dstHandle = dst + y * dstBPR + x;
			for (int32 i = 0; i < count; i++, srcHandle += 4) {
				uint16 index = ((srcHandle[2] & 0xf8) << 7)
					| ((srcHandle[1] & 0xf8) << 2) | (srcHandle[0] >> 3);
				*dstHandle++ = colorMap->index_map[index];
			}
			break;
		}

		default:
			break;
	}
}


void
HWInterface::_CopyToFront(uint8* src, uint32 srcBPR, int32 x, int32 y,
	int32 right, int32 bottom) const
{
	RenderingBuffer* frontBuffer = FrontBuffer();
	RenderingBuffer* backBuffer = BackBuffer();
	if (backBuffer != NULL && (backBuffer->Width() != frontBuffer->Width()
			|| backBuffer->Height() != frontBuffer->Height())) {
		_CopyToFrontScaled(src, srcBPR, x, y, right, bottom);
		return;
	}

	_CopyToBuffer(frontBuffer, src, srcBPR, x, y, right, bottom);
}


void
HWInterface::_CopyToBuffer(RenderingBuffer* buffer, uint8* src,
	uint32 srcBPR, int32 x, int32 y, int32 right, int32 bottom) const
{
	if (buffer == NULL)
		return;

	uint8* dst = (uint8*)buffer->Bits();
	uint32 dstBPR = buffer->BytesPerRow();

	// transfer, handle colorspace conversion
	switch (buffer->ColorSpace()) {
		case B_RGB32:
		case B_RGBA32:
		{
			int32 bytes = (right - x + 1) * 4;

			if (bytes > 0) {
				// offset to left top pixel in dest buffer
				dst += y * dstBPR + x * 4;
				// copy
				for (; y <= bottom; y++) {
					// bytes is guaranteed to be multiple of 4
					memcpy(dst, src, bytes);
					dst += dstBPR;
					src += srcBPR;
				}
			}
			break;
		}

		case B_RGB24:
		{
			// offset to left top pixel in dest buffer
			dst += y * dstBPR + x * 3;
			int32 left = x;
			// copy
			for (; y <= bottom; y++) {
				uint8* srcHandle = src;
				uint8* dstHandle = dst;
				for (x = left; x <= right; x++) {
					dstHandle[0] = srcHandle[0];
					dstHandle[1] = srcHandle[1];
					dstHandle[2] = srcHandle[2];
					dstHandle += 3;
					srcHandle += 4;
				}
				dst += dstBPR;
				src += srcBPR;
			}
			break;
		}

		case B_RGB16:
		{
			// offset to left top pixel in dest buffer
			dst += y * dstBPR + x * 2;
			int32 left = x;
			// copy
			// TODO: assumes BGR order, does this work on big endian as well?
			for (; y <= bottom; y++) {
				uint8* srcHandle = src;
				uint16* dstHandle = (uint16*)dst;
				for (x = left; x <= right; x++) {
					*dstHandle = (uint16)(((srcHandle[2] & 0xf8) << 8)
						| ((srcHandle[1] & 0xfc) << 3) | (srcHandle[0] >> 3));
					dstHandle ++;
					srcHandle += 4;
				}
				dst += dstBPR;
				src += srcBPR;
			}
			break;
		}

		case B_RGB15:
		case B_RGBA15:
		{
			// offset to left top pixel in dest buffer
			dst += y * dstBPR + x * 2;
			int32 left = x;
			// copy
			// TODO: assumes BGR order, does this work on big endian as well?
			for (; y <= bottom; y++) {
				uint8* srcHandle = src;
				uint16* dstHandle = (uint16*)dst;
				for (x = left; x <= right; x++) {
					*dstHandle = (uint16)(((srcHandle[2] & 0xf8) << 7)
						| ((srcHandle[1] & 0xf8) << 2) | (srcHandle[0] >> 3));
					dstHandle ++;
					srcHandle += 4;
				}
				dst += dstBPR;
				src += srcBPR;
			}
			break;
		}

		case B_CMAP8:
		{
			const color_map *colorMap = SystemColorMap();
			// offset to left top pixel in dest buffer
			dst += y * dstBPR + x;
			int32 left = x;
			uint16 index;
			// copy
			// TODO: assumes BGR order again
			for (; y <= bottom; y++) {
				uint8* srcHandle = src;
				uint8* dstHandle = dst;
				for (x = left; x <= right; x++) {
					index = ((srcHandle[2] & 0xf8) << 7)
						| ((srcHandle[1] & 0xf8) << 2) | (srcHandle[0] >> 3);
					*dstHandle = colorMap->index_map[index];
					dstHandle ++;
					srcHandle += 4;
				}
				dst += dstBPR;
				src += srcBPR;
			}

			break;
		}

		case B_GRAY8:
			if (buffer->Width() > dstBPR) {
				// VGA 16 color grayscale planar mode
				if (fVGADevice >= 0) {
					vga_planar_blit_args args;
					args.source = src;
					args.source_bytes_per_row = srcBPR;
					args.left = x;
					args.top = y;
					args.right = right;
					args.bottom = bottom;
					if (ioctl(fVGADevice, VGA_PLANAR_BLIT, &args, sizeof(args))
							== 0)
						break;
				}

				// Since we cannot set the plane, we do monochrome output
				dst += y * dstBPR + x / 8;
				int32 left = x;

				// TODO: this is awfully slow...
				// TODO: assumes BGR order
				for (; y <= bottom; y++) {
					uint8* srcHandle = src;
					uint8* dstHandle = dst;
					uint8 current8 = dstHandle[0];
						// we store 8 pixels before writing them back

					for (x = left; x <= right; x++) {
						uint8 pixel = (308 * srcHandle[2] + 600 * srcHandle[1]
							+ 116 * srcHandle[0]) / 1024;
						srcHandle += 4;

						if (pixel > 128)
							current8 |= 0x80 >> (x & 7);
						else
							current8 &= ~(0x80 >> (x & 7));

						if ((x & 7) == 7) {
							// last pixel in 8 pixel group
							dstHandle[0] = current8;
							dstHandle++;
							current8 = dstHandle[0];
						}
					}

					if (x & 7) {
						// last pixel has not been written yet
						dstHandle[0] = current8;
					}
					dst += dstBPR;
					src += srcBPR;
				}
			} else {
				// offset to left top pixel in dest buffer
				dst += y * dstBPR + x;
				int32 left = x;
				// copy
				// TODO: assumes BGR order, does this work on big endian as well?
				for (; y <= bottom; y++) {
					uint8* srcHandle = src;
					uint8* dstHandle = dst;
					for (x = left; x <= right; x++) {
						*dstHandle = (308 * srcHandle[2] + 600 * srcHandle[1]
							+ 116 * srcHandle[0]) / 1024;
						dstHandle ++;
						srcHandle += 4;
					}
					dst += dstBPR;
					src += srcBPR;
				}
			}
			break;

		default:
			fprintf(stderr, "HWInterface::CopyBackToFront() - unsupported "
				"front buffer format! (0x%x)\n", buffer->ColorSpace());
			break;
	}
}


/*!	The object must be locked
*/
IntRect
HWInterface::_CursorFrame() const
{
	IntRect frame(0, 0, -1, -1);
	if (fCursorAndDragBitmap && fCursorVisible && !fHardwareCursorEnabled) {
		frame = fCursorAndDragBitmap->Bounds();
		// the cursor location is logical, the bitmap is in buffer pixels
		float factor = RenderScaleFactor();
		BPoint location(floorf(fCursorLocation.x * factor),
			floorf(fCursorLocation.y * factor));
		frame.OffsetTo(location - fCursorAndDragBitmap->GetHotSpot());
	}
	return frame;
}


/*!	A copy of \a cursor with fRenderScale pixels per pixel of the density it
	was made for, by duplicating (or dropping) pixels. System cursors are
	rendered at the right density to begin with; this is for the cursors
	programs bring along.
*/
ServerCursor*
HWInterface::_CursorAtRenderScale(ServerCursor* cursor)
{
	float from = cursor->PixelScale() < 1 ? 1 : cursor->PixelScale();
	float to = RenderScaleFactor();
	int32 width = (int32)roundf(cursor->Width() * to / from);
	int32 height = (int32)roundf(cursor->Height() * to / from);
	if (width < 1 || height < 1 || cursor->ColorSpace() != B_RGBA32) {
		ServerCursor* copy = new(std::nothrow) ServerCursor(cursor);
		if (copy != NULL)
			copy->SetPixelScale(to);
		return copy;
	}

	BPoint hotSpot = cursor->GetHotSpot();
	hotSpot.x = floorf(hotSpot.x * to / from);
	hotSpot.y = floorf(hotSpot.y * to / from);
	ServerCursor* scaled = new(std::nothrow) ServerCursor(
		BRect(0, 0, width - 1, height - 1), B_RGBA32, 0, hotSpot);
	if (scaled == NULL || scaled->Bits() == NULL) {
		delete scaled;
		return new(std::nothrow) ServerCursor(cursor);
	}
	scaled->SetPixelScale(to);

	const uint8* src = (const uint8*)cursor->Bits();
	uint32 srcBPR = cursor->BytesPerRow();
	uint8* dst = (uint8*)scaled->Bits();
	uint32 dstBPR = scaled->BytesPerRow();
	int32 srcWidth = cursor->Width();
	int32 srcHeight = cursor->Height();
	for (int32 y = 0; y < height; y++) {
		int32 sy = min_c((int32)(y * from / to), srcHeight - 1);
		const uint32* srcRow = (const uint32*)(src + sy * srcBPR);
		uint32* dstRow = (uint32*)(dst + y * dstBPR);
		for (int32 x = 0; x < width; x++)
			dstRow[x] = srcRow[min_c((int32)(x * from / to), srcWidth - 1)];
	}
	return scaled;
}


void
HWInterface::_RestoreCursorArea() const
{
	if (fCursorAreaBackup.IsSet() && !fCursorAreaBackup->cursor_hidden) {
		_CopyToFront(fCursorAreaBackup->buffer, fCursorAreaBackup->bpr,
			fCursorAreaBackup->left, fCursorAreaBackup->top,
			fCursorAreaBackup->right, fCursorAreaBackup->bottom);

		fCursorAreaBackup->cursor_hidden = true;
	}
}


void
HWInterface::_AdoptDragBitmap()
{
	// TODO: support other colorspaces/convert bitmap
	if (fDragBitmap && !(fDragBitmap->ColorSpace() == B_RGB32
		|| fDragBitmap->ColorSpace() == B_RGBA32)) {
		fprintf(stderr, "HWInterface::_AdoptDragBitmap() - bitmap has yet "
			"unsupported colorspace\n");
		return;
	}

	_RestoreCursorArea();
	BRect oldCursorFrame = _CursorFrame();

	if (fDragBitmap != NULL && fDragBitmap->Bounds().Width() > 0 && fDragBitmap->Bounds().Height() > 0) {
		// the drag bitmap and its offset are logical; everything here is in
		// buffer pixels
		float factor = RenderScaleFactor();
		BRect bitmapFrame = fDragBitmap->Bounds();
		bitmapFrame.right = roundf((bitmapFrame.right + 1) * factor) - 1;
		bitmapFrame.bottom = roundf((bitmapFrame.bottom + 1) * factor) - 1;
		BPoint dragOffset(floorf(fDragBitmapOffset.x * factor),
			floorf(fDragBitmapOffset.y * factor));
		if (fCursor) {
			// put bitmap frame and cursor frame into the same
			// coordinate space (the cursor location is the origin)
			bitmapFrame.OffsetTo(BPoint(-dragOffset.x, -dragOffset.y));

			BRect cursorFrame(fCursor->Bounds());
			BPoint hotspot(fCursor->GetHotSpot());
				// the hotspot is at the origin
			cursorFrame.OffsetTo(-hotspot.x, -hotspot.y);

			BRect combindedBounds = bitmapFrame | cursorFrame;

			BPoint shift;
			shift.x = -combindedBounds.left;
			shift.y = -combindedBounds.top;

			combindedBounds.OffsetBy(shift);
			cursorFrame.OffsetBy(shift);
			bitmapFrame.OffsetBy(shift);

			fCursorAndDragBitmap.SetTo(new(std::nothrow) ServerCursor(combindedBounds,
				fDragBitmap->ColorSpace(), 0, shift), true);

			uint8* dst = fCursorAndDragBitmap ? (uint8*)fCursorAndDragBitmap->Bits() : NULL;
			if (dst == NULL) {
				// Oops, we could not allocate memory for the drag bitmap.
				// Let's show the cursor only.
				fCursorAndDragBitmap = fCursor;
			} else {
				// clear the combined buffer
				uint32 dstBPR = fCursorAndDragBitmap->BytesPerRow();

				memset(dst, 0, fCursorAndDragBitmap->BitsLength());

				// put drag bitmap into combined buffer, enlarged to the
				// buffer's density
				uint8* src = (uint8*)fDragBitmap->Bits();
				uint32 srcBPR = fDragBitmap->BytesPerRow();

				dst += (int32)bitmapFrame.top * dstBPR
					+ (int32)bitmapFrame.left * 4;

				uint32 width = bitmapFrame.IntegerWidth() + 1;
				uint32 height = bitmapFrame.IntegerHeight() + 1;

				uint32 srcWidth = fDragBitmap->Width();
				uint32 srcHeight = fDragBitmap->Height();
				for (uint32 y = 0; y < height; y++) {
					uint32 sy = min_c((uint32)(y / factor), srcHeight - 1);
					const uint32* s = (const uint32*)(src + sy * srcBPR);
					uint32* d = (uint32*)dst;
					for (uint32 x = 0; x < width; x++)
						d[x] = s[min_c((uint32)(x / factor), srcWidth - 1)];
					dst += dstBPR;
				}

				// compose cursor into combined buffer
				dst = (uint8*)fCursorAndDragBitmap->Bits();
				dst += (int32)cursorFrame.top * dstBPR
					+ (int32)cursorFrame.left * 4;

				src = (uint8*)fCursor->Bits();
				srcBPR = fCursor->BytesPerRow();

				width = cursorFrame.IntegerWidth() + 1;
				height = cursorFrame.IntegerHeight() + 1;

				for (uint32 y = 0; y < height; y++) {
					uint8* d = dst;
					uint8* s = src;
					for (uint32 x = 0; x < width; x++) {
						// takes two semi-transparent pixels
						// with unassociated alpha (not pre-multiplied)
						// and stays within non-premultiplied color space
						if (s[3] > 0) {
							if (s[3] == 255) {
								d[0] = s[0];
								d[1] = s[1];
								d[2] = s[2];
								d[3] = 255;
							} else {
								uint8 alphaRest = 255 - s[3];
								uint32 alphaTemp
									= (65025 - alphaRest * (255 - d[3]));
								uint32 alphaDest = d[3] * alphaRest;
								uint32 alphaSrc = 255 * s[3];
								d[0] = (d[0] * alphaDest + s[0] * alphaSrc)
									/ alphaTemp;
								d[1] = (d[1] * alphaDest + s[1] * alphaSrc)
									/ alphaTemp;
								d[2] = (d[2] * alphaDest + s[2] * alphaSrc)
									/ alphaTemp;
								d[3] = alphaTemp / 255;
							}
						}
						// TODO: make sure the alpha is always upside down,
						// then it doesn't need to be done when drawing the cursor
						// (see _DrawCursor())
						//					d[3] = 255 - d[3];
						d += 4;
						s += 4;
					}
					dst += dstBPR;
					src += srcBPR;
				}

				// handle pre-multiplication with alpha
				// for faster compositing during cursor drawing
				width = combindedBounds.IntegerWidth() + 1;
				height = combindedBounds.IntegerHeight() + 1;

				dst = (uint8*)fCursorAndDragBitmap->Bits();

				for (uint32 y = 0; y < height; y++) {
					uint8* d = dst;
					for (uint32 x = 0; x < width; x++) {
						d[0] = (d[0] * d[3]) >> 8;
						d[1] = (d[1] * d[3]) >> 8;
						d[2] = (d[2] * d[3]) >> 8;
						d += 4;
					}
					dst += dstBPR;
				}
			}
		} else {
			ServerCursor* dragCursor = new(std::nothrow) ServerCursor(
				fDragBitmap->Bits(), fDragBitmap->Width(),
				fDragBitmap->Height(), fDragBitmap->ColorSpace());
			if (dragCursor != NULL && fRenderScale != 100) {
				ServerCursor* scaled = _CursorAtRenderScale(dragCursor);
				delete dragCursor;
				dragCursor = scaled;
			}
			fCursorAndDragBitmap.SetTo(dragCursor, true);
			if (fCursorAndDragBitmap)
				fCursorAndDragBitmap->SetHotSpot(BPoint(-dragOffset.x, -dragOffset.y));
		}
	} else {
		fCursorAndDragBitmap = fCursor;
	}

	Invalidate(oldCursorFrame);

	fCursorAreaBackup.Unset();

	if (!fCursorAndDragBitmap)
		return;

	if (fCursorAndDragBitmap && !IsDoubleBuffered()) {
		BRect cursorBounds = fCursorAndDragBitmap->Bounds();
		fCursorAreaBackup.SetTo(new buffer_clip(cursorBounds.IntegerWidth() + 1,
			cursorBounds.IntegerHeight() + 1));
		if (fCursorAreaBackup->buffer == NULL)
			fCursorAreaBackup.Unset();
	}
 	_DrawCursor(_CursorFrame());
}


void
HWInterface::_NotifyFrameBufferChanged()
{
	BList listeners(fListeners);
	int32 count = listeners.CountItems();
	for (int32 i = 0; i < count; i++) {
		HWInterfaceListener* listener
			= (HWInterfaceListener*)listeners.ItemAtFast(i);
		listener->FrameBufferChanged();
	}
}


void
HWInterface::_NotifyScreenChanged()
{
	BList listeners(fListeners);
	int32 count = listeners.CountItems();
	for (int32 i = 0; i < count; i++) {
		HWInterfaceListener* listener
			= (HWInterfaceListener*)listeners.ItemAtFast(i);
		listener->ScreenChanged(this);
	}
}


void
HWInterface::_NotifyFrameCommitted(const BRect& frame)
{
	BList listeners(fListeners);
	int32 count = listeners.CountItems();
	for (int32 i = 0; i < count; i++) {
		HWInterfaceListener* listener
			= (HWInterfaceListener*)listeners.ItemAtFast(i);
		listener->FrameCommitted(this, frame);
	}
}


/*static*/ bool
HWInterface::_IsValidMode(const display_mode& mode)
{
	// TODO: more of those!
	if (mode.virtual_width < 320
		|| mode.virtual_height < 200)
		return false;

	return true;
}



void
HWInterface::GetDisplayPolicy(DisplayPolicy& policy)
{
	policy.swapChains = false;
	policy.swapChainsReason = "backend has no buffer allocator";
	policy.singleOutput = false;
	policy.singleOutputReason = "backend drives one output";
}


bool
HWInterface::SwapChainsEnabled()
{
	DisplayPolicy policy;
	GetDisplayPolicy(policy);
	return policy.swapChains;
}


void
HWInterface::GetDisplayProfile(DisplayProfile& profile)
{
	GetDisplayPolicy(profile.policy);
	display_mode mode;
	GetMode(&mode);
	DisplayOutputProfile output;
	output.connector = 0;
	output.crtc = 0;
	output.gpu = 0;
	output.connected = true;
	output.disabled = false;
	output.first = true;
	output.internal = IsInternalPanel();
	output.x = (int32)Origin().x;
	output.y = (int32)Origin().y;
	output.width = mode.virtual_width;
	output.height = mode.virtual_height;
	const uint32 total = (uint32)mode.timing.h_total * mode.timing.v_total;
	output.refresh = total > 0 ? mode.timing.pixel_clock * 1000.0f / total : 0;
	output.period = RefreshPeriod(BRect());
	output.vrrCapable = VariableRefreshSupported();
	output.vrrEnabled = false;
	output.vrrMin = output.vrrMax = 0;
	output.cursorPlane = false;
	GetConnectorName(output.name);
	profile.outputs.push_back(output);

	BAutolock locker(fPublishLock);
	profile.publish.deferred = fDefersPublish;
	profile.publish.rects = (uint32)fStatRects;
	profile.publish.batches = (uint32)fStatBatches;
	profile.publish.timeouts = (uint32)fStatTimeouts;
	profile.publish.pending = (uint32)fDeferred.size();
}
