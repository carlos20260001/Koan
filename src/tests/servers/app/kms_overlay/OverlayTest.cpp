/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// Shows an overlay bitmap in a window and animates it by writing into its
// bits: on the KMS backend's GPU pass the overlay is an area app_server
// reads as a dma-buf, shown where the window has the key colour.
//
//   OverlayTest [seconds]

#include <Application.h>
#include <Bitmap.h>
#include <View.h>
#include <Window.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static const int32 kWidth = 320;
static const int32 kHeight = 240;


class OverlayWindow : public BWindow {
public:
	OverlayWindow(bigtime_t duration)
		:
		BWindow(BRect(120, 120, 120 + 640 - 1, 120 + 480 - 1),
			"OverlayTest", B_TITLED_WINDOW, B_QUIT_ON_WINDOW_CLOSE),
		fDuration(duration),
		fBitmap(NULL),
		fThread(-1),
		fQuit(false)
	{
		fView = new BView(Bounds(), "overlay", B_FOLLOW_ALL, B_WILL_DRAW);
		AddChild(fView);

		fBitmap = new BBitmap(BRect(0, 0, kWidth - 1, kHeight - 1),
			B_BITMAP_WILL_OVERLAY | B_BITMAP_RESERVE_OVERLAY_CHANNEL,
			B_RGB32);
		if (fBitmap->InitCheck() != B_OK) {
			printf("OverlayTest: no overlay: %s\n",
				strerror(fBitmap->InitCheck()));
			delete fBitmap;
			fBitmap = NULL;
			return;
		}
		rgb_color key;
		status_t status = fView->SetViewOverlay(fBitmap, fBitmap->Bounds(),
			fView->Bounds(), &key, B_FOLLOW_ALL,
			B_OVERLAY_FILTER_HORIZONTAL | B_OVERLAY_FILTER_VERTICAL);
		printf("OverlayTest: overlay %s, key %d,%d,%d, %" B_PRId32
			" bytes per row\n", status == B_OK ? "granted" : strerror(status),
			key.red, key.green, key.blue, fBitmap->BytesPerRow());
		fflush(stdout);
	}

	void Start()
	{
		if (fBitmap == NULL) {
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		fThread = spawn_thread(_Entry, "overlay writer", B_NORMAL_PRIORITY,
			this);
		resume_thread(fThread);
	}

	virtual bool QuitRequested()
	{
		fQuit = true;
		if (fThread >= 0) {
			status_t result;
			wait_for_thread(fThread, &result);
			fThread = -1;
		}
		return true;
	}

private:
	static status_t _Entry(void* data)
	{
		((OverlayWindow*)data)->_Write();
		return B_OK;
	}

	// A gradient that moves, with a bar that sweeps: easy to tell apart
	// from a still frame and from the key colour.
	void _Write()
	{
		bigtime_t start = system_time();
		bigtime_t second = start;
		int32 frames = 0;
		for (int32 frame = 0; !fQuit; frame++) {
			status_t locked = fBitmap->LockBits();
			if (locked != B_OK && frame < 3) {
				printf("OverlayTest: LockBits: %s\n", strerror(locked));
				fflush(stdout);
			}
			if (locked == B_OK) {
				uint8* bits = (uint8*)fBitmap->Bits();
				int32 stride = fBitmap->BytesPerRow();
				if (bits != NULL) {
					int32 bar = frame % kWidth;
					for (int32 y = 0; y < kHeight; y++) {
						uint32* row = (uint32*)(bits + y * stride);
						for (int32 x = 0; x < kWidth; x++) {
							uint8 red = (uint8)(x * 255 / kWidth + frame);
							uint8 green = (uint8)(y * 255 / kHeight);
							uint8 blue = (uint8)(255 - frame * 2);
							if (x >= bar && x < bar + 8)
								red = green = blue = 255;
							row[x] = 0xff000000 | (red << 16) | (green << 8)
								| blue;
						}
					}
				}
				fBitmap->UnlockBits();
			}
			frames++;
			bigtime_t now = system_time();
			if (now - second >= 1000000) {
				printf("OverlayTest: %.1f frames/s, Bits() %p\n",
					frames * 1e6 / (now - second), fBitmap->Bits());
				fflush(stdout);
				frames = 0;
				second = now;
			}
			if (fDuration > 0 && now - start > fDuration) {
				PostMessage(B_QUIT_REQUESTED);
				break;
			}
			snooze(8000);
		}
	}

	bigtime_t	fDuration;
	BView*		fView;
	BBitmap*	fBitmap;
	thread_id	fThread;
	volatile bool fQuit;
};


class OverlayApp : public BApplication {
public:
	OverlayApp(bigtime_t duration)
		:
		BApplication("application/x-vnd.vos-OverlayTest"),
		fDuration(duration)
	{
	}

	virtual void ReadyToRun()
	{
		OverlayWindow* window = new OverlayWindow(fDuration);
		window->Show();
		window->Start();
	}

private:
	bigtime_t	fDuration;
};


int
main(int argc, char** argv)
{
	bigtime_t duration = argc > 1 ? atoll(argv[1]) * 1000000LL : 0;
	OverlayApp app(duration);
	app.Run();
	return 0;
}
