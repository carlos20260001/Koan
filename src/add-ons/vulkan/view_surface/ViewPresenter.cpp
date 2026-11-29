/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ViewPresenter.h"

#include <Bitmap.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <new>


// How long a call waits for the view's window. The window's thread may be
// waiting for the thread that presents (to stop it, say): a frame is
// dropped rather than that thread kept waiting.
static const bigtime_t kLockTimeout = 100000;


struct vos_view_presenter {
	BView*		view;
	BBitmap*	bitmaps[2];
	// The bitmap that is the view bitmap now, -1 for none.
	int			onScreen;
	// The bitmap the frame being written goes to.
	int			writing;
};


extern "C" vos_view_presenter*
vos_view_presenter_create(void* view)
{
	BView* target = (BView*)view;
	if (target == NULL || target->Window() == NULL)
		return NULL;
	vos_view_presenter* presenter = new(std::nothrow) vos_view_presenter;
	if (presenter == NULL)
		return NULL;
	presenter->view = target;
	presenter->bitmaps[0] = NULL;
	presenter->bitmaps[1] = NULL;
	presenter->onScreen = -1;
	presenter->writing = -1;
	return presenter;
}


extern "C" void
vos_view_presenter_destroy(vos_view_presenter* presenter)
{
	if (presenter == NULL)
		return;
	if (presenter->onScreen >= 0
		&& presenter->view->LockLooperWithTimeout(kLockTimeout) == B_OK) {
		presenter->view->ClearViewBitmap();
		presenter->view->Invalidate();
		presenter->view->Sync();
		presenter->view->UnlockLooper();
		presenter->onScreen = -1;
	}
	// A view bitmap the window still holds (the lock was not to be had)
	// keeps app_server's own reference; this one can go.
	delete presenter->bitmaps[0];
	delete presenter->bitmaps[1];
	delete presenter;
}


extern "C" int
vos_view_presenter_size(vos_view_presenter* presenter, uint32_t* width,
	uint32_t* height)
{
	if (presenter->view->LockLooperWithTimeout(kLockTimeout) != B_OK)
		return 1;
	BRect bounds = presenter->view->Bounds();
	presenter->view->UnlockLooper();
	*width = (uint32_t)(bounds.IntegerWidth() + 1);
	*height = (uint32_t)(bounds.IntegerHeight() + 1);
	return 0;
}


extern "C" uint64_t
vos_view_presenter_refresh_interval(vos_view_presenter* presenter)
{
	display_mode mode;
	BScreen screen(presenter->view->Window());
	if (screen.GetMode(&mode) == B_OK && mode.timing.h_total > 0
		&& mode.timing.v_total > 0 && mode.timing.pixel_clock > 0) {
		// pixel_clock is in kHz.
		uint64_t pixels = (uint64_t)mode.timing.h_total * mode.timing.v_total;
		return pixels * 1000 / mode.timing.pixel_clock;
	}
	return 1000000 / 60;
}


extern "C" void*
vos_view_presenter_begin(vos_view_presenter* presenter, uint32_t width,
	uint32_t height, uint32_t* stride)
{
	if (width == 0 || height == 0)
		return NULL;
	int slot = presenter->onScreen == 0 ? 1 : 0;
	BRect bounds(0, 0, width - 1, height - 1);
	BBitmap*& bitmap = presenter->bitmaps[slot];
	if (bitmap == NULL || bitmap->Bounds() != bounds) {
		delete bitmap;
		bitmap = new(std::nothrow) BBitmap(bounds, 0, B_RGB32);
		if (bitmap == NULL || bitmap->InitCheck() != B_OK) {
			delete bitmap;
			bitmap = NULL;
			return NULL;
		}
	}
	presenter->writing = slot;
	*stride = (uint32_t)bitmap->BytesPerRow();
	return bitmap->Bits();
}


extern "C" void
vos_view_presenter_show(vos_view_presenter* presenter)
{
	int slot = presenter->writing;
	presenter->writing = -1;
	if (slot < 0 || presenter->bitmaps[slot] == NULL)
		return;
	BView* view = presenter->view;
	if (view->LockLooperWithTimeout(kLockTimeout) != B_OK)
		return;
	BBitmap* bitmap = presenter->bitmaps[slot];
	view->SetViewBitmap(bitmap, bitmap->Bounds(), view->Bounds(),
		B_FOLLOW_TOP | B_FOLLOW_LEFT, 0);
	view->Invalidate();
	// app_server has taken the new view bitmap and let go of the old one,
	// which the next frame may then be written into.
	view->Sync();
	view->UnlockLooper();
	presenter->onScreen = slot;
}
