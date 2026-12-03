/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "XWindow.h"

#include <WindowPrivate.h>

#include <Message.h>
#include <Screen.h>

#include <algorithm>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "XHost.h"


static uint32
now_ms()
{
	return (uint32)(system_time() / 1000);
}


// X geometry is in X pixels, the host's coordinates times the scale.
static BRect
frame_for(const host_geometry& geometry, float scale)
{
	float left = roundf(geometry.x / scale);
	float top = roundf(geometry.y / scale);
	float width = std::max(1.0f, roundf(geometry.width / scale));
	float height = std::max(1.0f, roundf(geometry.height / scale));
	return BRect(left, top, left + width - 1, top + height - 1);
}


// A size limit in X pixels (0: none) as BWindow's (width - 1).
static float
limit_for(uint32 pixels, float scale, float none)
{
	return pixels > 0 ? std::max(0.0f, roundf(pixels / scale) - 1) : none;
}


// The view the frames are drawn in; everything it receives goes to X.
class XView : public BView {
public:
	XView(XWindow* window, BRect bounds)
		:
		BView(bounds, "x", B_FOLLOW_ALL, B_WILL_DRAW),
		fWindow(window),
		fButtons(0),
		fInside(false)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	virtual void Draw(BRect updateRect)
	{
		// X pixels are the frame buffer's: one to one, not scaled.
		(void)updateRect;
		if (fWindow->fBitmap != NULL) {
			DrawBitmap(fWindow->fBitmap, fWindow->fBitmap->Bounds(), Bounds(),
				B_DEVICE_PIXEL_BITMAP);
		}
	}

	virtual void MouseDown(BPoint where)
	{
		SetMouseEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
		_Pointer(where, HOST_POINTER_MOTION);
		_Buttons();
	}

	virtual void MouseUp(BPoint where)
	{
		// The release still goes to X, which saw the press: where the
		// drag began, as if the pointer had not moved (the window manager
		// had it), so the client takes no drag of its own from it.
		if (fWindow->_Dragging()) {
			fWindow->_EndDrag();
			_Pointer(fWindow->fDragLocal, HOST_POINTER_MOTION);
			_Buttons();
			_Pointer(where, HOST_POINTER_MOTION);
			return;
		}
		_Pointer(where, HOST_POINTER_MOTION);
		_Buttons();
	}

	virtual void MouseMoved(BPoint where, uint32 transit,
		const BMessage* dragMessage)
	{
		if (fWindow->_Dragging()) {
			// The window manager has the pointer: X hears nothing until
			// the buttons go up.
			BPoint screenWhere;
			BMessage* message = Window()->CurrentMessage();
			if (message == NULL
				|| message->FindPoint("screen_where", &screenWhere) != B_OK)
				screenWhere = ConvertToScreen(where);
			fWindow->_DragTo(screenWhere);
			return;
		}
		switch (transit) {
			case B_ENTERED_VIEW:
				fInside = true;
				_Pointer(where, HOST_POINTER_ENTER);
				break;
			case B_EXITED_VIEW:
				fInside = false;
				// A drag keeps the pointer with X until the buttons go up.
				if (fButtons == 0)
					_Pointer(where, HOST_POINTER_LEAVE);
				else
					_Pointer(where, HOST_POINTER_MOTION);
				break;
			default:
				_Pointer(where, HOST_POINTER_MOTION);
				break;
		}
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case B_MOUSE_WHEEL_CHANGED:
			{
				host_scroll scroll = {};
				scroll.time = now_ms();
				scroll.dx = message->GetFloat("be:wheel_delta_x", 0);
				scroll.dy = message->GetFloat("be:wheel_delta_y", 0);
				fWindow->fConnection->Send(HOST_SCROLL, &scroll,
					sizeof(scroll));
				break;
			}
			default:
				BView::MessageReceived(message);
				break;
		}
	}

private:
	void _Pointer(BPoint where, uint32 kind)
	{
		host_pointer pointer = {};
		pointer.id = kind == HOST_POINTER_LEAVE ? 0 : fWindow->fId;
		float scale = fWindow->fHost->Scale();
		pointer.x = where.x * scale;
		pointer.y = where.y * scale;
		pointer.time = now_ms();
		pointer.kind = kind;
		fWindow->fConnection->Send(HOST_POINTER, &pointer, sizeof(pointer));
	}

	// The buttons of the message being handled, against those sent.
	void _Buttons()
	{
		int32 buttons = 0;
		BMessage* message = Window()->CurrentMessage();
		if (message != NULL)
			message->FindInt32("buttons", &buttons);

		static const struct {
			uint32 bit;
			uint16 code;
		} kButtons[] = {
			{ B_PRIMARY_MOUSE_BUTTON, kButtonLeft },
			{ B_SECONDARY_MOUSE_BUTTON, kButtonRight },
			{ B_TERTIARY_MOUSE_BUTTON, kButtonMiddle },
			{ 1 << 3, kButtonSide },
			{ 1 << 4, kButtonExtra },
		};
		uint32 changed = fButtons ^ (uint32)buttons;
		for (size_t i = 0; i < sizeof(kButtons) / sizeof(kButtons[0]); i++) {
			if ((changed & kButtons[i].bit) == 0)
				continue;
			host_button button = {};
			button.time = now_ms();
			button.button = kButtons[i].code;
			button.pressed = (buttons & kButtons[i].bit) != 0;
			fWindow->fConnection->Send(HOST_BUTTON, &button, sizeof(button));
		}
		fButtons = (uint32)buttons;
		if (fButtons == 0 && !fInside) {
			host_pointer pointer = {};
			pointer.time = now_ms();
			pointer.kind = HOST_POINTER_LEAVE;
			fWindow->fConnection->Send(HOST_POINTER, &pointer,
				sizeof(pointer));
		}
	}

	XWindow*	fWindow;
	uint32		fButtons;
	bool		fInside;
};


XWindow::XWindow(XHost* host, const server_mapped& info, const char* title)
	:
	BWindow(frame_for(info.geometry, host->Scale()), title,
		info.kind == HOST_WINDOW_POPUP
			? B_NO_BORDER_WINDOW_LOOK : B_TITLED_WINDOW_LOOK,
		info.kind == HOST_WINDOW_POPUP
			? B_FLOATING_ALL_WINDOW_FEEL : B_NORMAL_WINDOW_FEEL,
		B_ASYNCHRONOUS_CONTROLS | B_NO_WORKSPACE_ACTIVATION
			| (info.kind == HOST_WINDOW_POPUP
				? B_AVOID_FOCUS | B_NOT_MOVABLE | B_NOT_RESIZABLE : 0)
			| ((info.flags & HOST_WINDOW_NOT_RESIZABLE) != 0
				? B_NOT_RESIZABLE | B_NOT_ZOOMABLE : 0)),
	fHost(host),
	fConnection(host->Connection()),
	fId(info.id),
	fView(NULL),
	fBitmap(NULL),
	fShown(false),
	fPlaced(false),
	fPopup(info.kind == HOST_WINDOW_POPUP),
	fClientTeam(-1),
	fGeneration(0),
	fMap(NULL),
	fMapSize(0),
	fWidth(0),
	fHeight(0),
	fStride(0),
	fApplied(frame_for(info.geometry, host->Scale())),
	fModifiers(modifiers()),
	fLastSerial(0),
	fDrag(kDragNone),
	fDragEdge(0)
{
	modifier_keys(fModifierKeys);

	// X programs that state no position are mapped at the origin and
	// left to the window manager: cascade them below the title tabs.
	if (info.kind == HOST_WINDOW_MANAGED && info.geometry.x == 0
		&& info.geometry.y == 0) {
		static int32 sCascade = 0;
		BRect screen = BScreen(this).Frame();
		float x = 48 + (sCascade % 8) * 32;
		float y = 64 + (sCascade % 8) * 32;
		sCascade++;
		if (x + Frame().Width() > screen.right)
			x = std::max(0.0f, screen.right - Frame().Width());
		if (y + Frame().Height() > screen.bottom)
			y = std::max(32.0f, screen.bottom - Frame().Height());
		MoveTo(x, y);
		fApplied = Frame();
		fPlaced = true;
	}

	fView = new XView(this, Bounds());
	AddChild(fView);
	fView->MakeFocus(true);

	float scale = fHost->Scale();
	SetSizeLimits(limit_for(info.min_width, scale, 0),
		limit_for(info.max_width, scale, 32767),
		limit_for(info.min_height, scale, 0),
		limit_for(info.max_height, scale, 32767));

	UpdateCursor();
	// Hidden until its first frame.
	Hide();
	Show();
}


XWindow::~XWindow()
{
	_ReleaseBacking();
	delete fBitmap;
}


void
XWindow::SetBacking(const server_backing& backing, int fd)
{
	_ReleaseBacking();
	size_t slot = (size_t)backing.height * backing.stride;
	size_t size = slot * HOST_BACKING_SLOTS;
	void* map = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (map == MAP_FAILED) {
		fprintf(stderr, "x_host: mapping backing of %llu: %s\n",
			(unsigned long long)fId, strerror(errno));
		return;
	}
	fMap = (uint8*)map;
	fMapSize = size;
	fGeneration = backing.generation;
	fWidth = backing.width;
	fHeight = backing.height;
	fStride = backing.stride;

	BRect bounds(0, 0, fWidth - 1, fHeight - 1);
	if (fBitmap == NULL || fBitmap->Bounds() != bounds) {
		delete fBitmap;
		fBitmap = new BBitmap(bounds, B_RGB32);
	}
}


void
XWindow::ShowFrame(const server_frame& frame, const host_rect* damage)
{
	host_frame_released release = {};
	release.id = frame.id;
	release.generation = frame.generation;
	release.seq = frame.seq;
	release.slot = frame.slot;

	if (fMap != NULL && frame.generation == fGeneration
		&& frame.slot < HOST_BACKING_SLOTS && fBitmap != NULL
		&& fBitmap->InitCheck() == B_OK) {
		size_t slot = (size_t)fHeight * fStride;
		fBitmap->ImportBits(fMap + frame.slot * slot, (int32)slot,
			(int32)fStride, 0, B_RGB32);
	}
	// The bytes are copied: the slot is free again.
	fConnection->Send(HOST_FRAME_RELEASED, &release, sizeof(release));

	if (frame.damage_count == 0)
		fView->Invalidate();
	float scale = fHost->Scale();
	for (uint32 i = 0; i < frame.damage_count; i++) {
		const host_rect& r = damage[i];
		fView->Invalidate(BRect(floorf(r.x / scale), floorf(r.y / scale),
			ceilf((r.x + (int32)r.width) / scale) - 1,
			ceilf((r.y + (int32)r.height) / scale) - 1));
	}

	if (!fShown) {
		fShown = true;
		Show();
		if ((Flags() & B_AVOID_FOCUS) == 0)
			Activate();
	}
}


void
XWindow::ApplyGeometry(const host_geometry& geometry, uint64 acked)
{
	// The answer to a move sent before a later resize (a zoom sends both)
	// has the old size: the later answer follows.
	if (acked != 0 && acked < fLastSerial)
		return;
	BRect frame = frame_for(geometry, fHost->Scale());
	fApplied = frame;
	if (Frame().LeftTop() != frame.LeftTop())
		MoveTo(frame.LeftTop());
	if (Frame().Width() != frame.Width() || Frame().Height() != frame.Height())
		ResizeTo(frame.Width(), frame.Height());
}


void
XWindow::ApplyInfo(const server_info& info, const char* title)
{
	SetTitle(title);
	float scale = fHost->Scale();
	SetSizeLimits(limit_for(info.min_width, scale, 0),
		limit_for(info.max_width, scale, 32767),
		limit_for(info.min_height, scale, 0),
		limit_for(info.max_height, scale, 32767));
}


void
XWindow::ApplyRequest(const server_wm_request& request)
{
	switch (request.request) {
		case HOST_WM_ACTIVATE:
			Activate();
			break;
		case HOST_WM_MINIMIZE:
			BWindow::Minimize(true);
			break;
		case HOST_WM_MAXIMIZE:
		{
			// The native zoom toggles between the user's frame and the
			// screen's; ask only when it would change the state.
			BRect screen = BScreen(this).Frame();
			bool maximized = Frame().Width() >= screen.Width() - 1
				&& Frame().Height() >= screen.Height() - 32;
			if ((request.arg != 0) != maximized)
				Zoom();
			break;
		}
		case HOST_WM_FULLSCREEN:
		{
			if (request.arg != 0) {
				SetLook(B_NO_BORDER_WINDOW_LOOK);
				BRect screen = BScreen(this).Frame();
				MoveTo(screen.LeftTop());
				ResizeTo(screen.Width(), screen.Height());
			} else
				SetLook(B_TITLED_WINDOW_LOOK);
			break;
		}
		case HOST_WM_BEGIN_MOVE:
		case HOST_WM_BEGIN_RESIZE:
			_BeginDrag(request.request, request.arg);
			break;
		default:
			// Close is the client's own.
			break;
	}
}


void
XWindow::_BeginDrag(uint32 request, uint32 arg)
{
	if ((Flags() & B_NOT_MOVABLE) != 0)
		return;
	if (request == HOST_WM_BEGIN_RESIZE && (Flags() & B_NOT_RESIZABLE) != 0)
		return;
	// Asked for with a button down: when it is already up, the click is
	// over and there is nothing to follow.
	BPoint where;
	uint32 buttons = 0;
	fView->GetMouse(&where, &buttons, false);
	if (buttons == 0)
		return;
	uint32 edge = (arg >> 8) & 0xff;
	if (request == HOST_WM_BEGIN_RESIZE && edge > HOST_EDGE_LEFT)
		return;

	fDrag = request == HOST_WM_BEGIN_MOVE ? kDragMove : kDragResize;
	fDragEdge = edge;
	fDragLocal = where;
	fDragStart = fView->ConvertToScreen(where);
	fDragFrame = Frame();
	// The view's MouseDown asked for every pointer event until the
	// release, wherever the pointer goes: the drag follows them.
}


void
XWindow::_DragTo(BPoint screenWhere)
{
	float dx = screenWhere.x - fDragStart.x;
	float dy = screenWhere.y - fDragStart.y;
	if (fDrag == kDragMove) {
		MoveTo(fDragFrame.left + dx, fDragFrame.top + dy);
		return;
	}

	float minWidth, maxWidth, minHeight, maxHeight;
	GetSizeLimits(&minWidth, &maxWidth, &minHeight, &maxHeight);
	BRect frame = fDragFrame;
	bool left = fDragEdge == HOST_EDGE_TOP_LEFT
		|| fDragEdge == HOST_EDGE_LEFT || fDragEdge == HOST_EDGE_BOTTOM_LEFT;
	bool right = fDragEdge == HOST_EDGE_TOP_RIGHT
		|| fDragEdge == HOST_EDGE_RIGHT || fDragEdge == HOST_EDGE_BOTTOM_RIGHT;
	bool top = fDragEdge == HOST_EDGE_TOP_LEFT || fDragEdge == HOST_EDGE_TOP
		|| fDragEdge == HOST_EDGE_TOP_RIGHT;
	bool bottom = fDragEdge == HOST_EDGE_BOTTOM_LEFT
		|| fDragEdge == HOST_EDGE_BOTTOM
		|| fDragEdge == HOST_EDGE_BOTTOM_RIGHT;
	// The edge that does not move stays where it was, within the limits.
	if (left) {
		frame.left = std::min(std::max(frame.left + dx,
			frame.right - maxWidth), frame.right - minWidth);
	} else if (right) {
		frame.right = std::min(std::max(frame.right + dx,
			frame.left + minWidth), frame.left + maxWidth);
	}
	if (top) {
		frame.top = std::min(std::max(frame.top + dy,
			frame.bottom - maxHeight), frame.bottom - minHeight);
	} else if (bottom) {
		frame.bottom = std::min(std::max(frame.bottom + dy,
			frame.top + minHeight), frame.top + maxHeight);
	}
	frame.left = roundf(frame.left);
	frame.top = roundf(frame.top);
	frame.right = roundf(frame.right);
	frame.bottom = roundf(frame.bottom);
	if (frame.LeftTop() != Frame().LeftTop())
		MoveTo(frame.LeftTop());
	if (frame.Width() != Frame().Width() || frame.Height() != Frame().Height())
		ResizeTo(frame.Width(), frame.Height());
}


void
XWindow::_EndDrag()
{
	fDrag = kDragNone;
}


void
XWindow::UpdateCursor()
{
	if (fView != NULL)
		fView->SetViewCursor(fHost->Cursor(), true);
}


void
XWindow::DispatchMessage(BMessage* message, BHandler* handler)
{
	// Keys go to X as they are: no window shortcuts, no keyboard
	// navigation.
	switch (message->what) {
		case B_KEY_DOWN:
		case B_UNMAPPED_KEY_DOWN:
		case B_KEY_UP:
		case B_UNMAPPED_KEY_UP:
		{
			int32 key = 0;
			if (message->FindInt32("key", &key) == B_OK) {
				uint16 code = evdev_for_key(key);
				if (code != 0) {
					_Key(code, message->what == B_KEY_DOWN
						|| message->what == B_UNMAPPED_KEY_DOWN);
				}
			}
			return;
		}
		case B_MODIFIERS_CHANGED:
		{
			int32 mods = 0;
			if (message->FindInt32("modifiers", &mods) == B_OK)
				_Modifiers((uint32)mods);
			return;
		}
	}
	BWindow::DispatchMessage(message, handler);
}


void
XWindow::FrameMoved(BPoint origin)
{
	if (origin == fApplied.LeftTop())
		return;
	_SendConfigure(HOST_MOVED);
}


void
XWindow::FrameResized(float width, float height)
{
	if (width == fApplied.Width() && height == fApplied.Height())
		return;
	_SendConfigure(HOST_RESIZED);
}


void
XWindow::SetClientTeam(team_id team)
{
	if (team <= 0 || team == fClientTeam)
		return;
	// window lists, activation and the active application follow the X
	// client, not x_host
	if (_set_window_team_(this, team) == B_OK)
		fClientTeam = team;
}


void
XWindow::WindowActivated(bool active)
{
	if (active) {
		// Modifiers held while another window was active.
		_Modifiers(modifiers());
		host_window window = { fId };
		fConnection->Send(HOST_ACTIVATED, &window, sizeof(window));
	} else
		fConnection->Send(HOST_DEACTIVATED, NULL, 0);
}


void
XWindow::Minimize(bool minimize)
{
	BWindow::Minimize(minimize);
	host_state state = {};
	state.id = fId;
	state.state = minimize ? HOST_STATE_MINIMIZED : 0;
	fConnection->Send(HOST_STATE_CHANGED, &state, sizeof(state));
}


bool
XWindow::QuitRequested()
{
	// The client decides (WM_DELETE_WINDOW); yserver unmaps the window,
	// and x_host closes it then.
	host_window window = { fId };
	fConnection->Send(HOST_CLOSE_REQUESTED, &window, sizeof(window));
	return false;
}


void
XWindow::SendPosition()
{
	_SendConfigure(HOST_MOVED);
}


void
XWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgXWindowResendGeometry:
			// The scale changed: the same frame is other X pixels.
			_SendConfigure(HOST_MOVED);
			_SendConfigure(HOST_RESIZED);
			break;
		default:
			BWindow::MessageReceived(message);
			break;
	}
}


void
XWindow::_SendConfigure(uint16 type)
{
	BRect frame = Frame();
	host_configure configure = {};
	configure.id = fId;
	configure.serial = fHost->NextSerial();
	fLastSerial = configure.serial;
	float scale = fHost->Scale();
	configure.geometry.x = (int32)roundf(frame.left * scale);
	configure.geometry.y = (int32)roundf(frame.top * scale);
	configure.geometry.width
		= (uint16)roundf((frame.IntegerWidth() + 1) * scale);
	configure.geometry.height
		= (uint16)roundf((frame.IntegerHeight() + 1) * scale);
	// Only what this message tells yserver: a zoom moves and resizes
	// before either hook runs, and the resize must still be sent.
	if (type == HOST_MOVED)
		fApplied.OffsetTo(frame.LeftTop());
	else {
		fApplied.right = fApplied.left + frame.Width();
		fApplied.bottom = fApplied.top + frame.Height();
	}
	fConnection->Send(type, &configure, sizeof(configure));
}


void
XWindow::_ReleaseBacking()
{
	if (fMap != NULL)
		munmap(fMap, fMapSize);
	fMap = NULL;
	fMapSize = 0;
}


void
XWindow::_Key(uint16 code, bool pressed)
{
	host_key key = {};
	key.time = now_ms();
	key.code = code;
	key.pressed = pressed ? 1 : 0;
	fConnection->Send(HOST_KEY, &key, sizeof(key));
}


void
XWindow::_Modifiers(uint32 mods)
{
	uint32 changed = fModifiers ^ mods;
	for (int i = 0; i < kModifierKeyCount; i++) {
		if ((changed & fModifierKeys[i].bit) != 0) {
			_Key(fModifierKeys[i].evdev,
				(mods & fModifierKeys[i].bit) != 0);
		}
	}
	// Caps Lock is a lock: one press and release per change.
	if ((changed & B_CAPS_LOCK) != 0) {
		_Key(kEvdevCapsLock, true);
		_Key(kEvdevCapsLock, false);
	}
	fModifiers = mods;
}
