/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef X_WINDOW_H
#define X_WINDOW_H


#include <Bitmap.h>
#include <View.h>
#include <Window.h>

#include "HostProtocol.h"
#include "KeyMap.h"


class HostConnection;
class XHost;


// One X top-level: a native window whose view shows the frames yserver
// writes into the shared backing, and sends the view's input back.
class XWindow : public BWindow {
public:
								XWindow(XHost* host, const server_mapped& info,
									const char* title);
	virtual						~XWindow();

			uint64				Id() const { return fId; }
			bool				IsPopup() const { return fPopup; }
			// the X client's team the window is presented as, or -1
			team_id				ClientTeam() const { return fClientTeam; }
			void				SetClientTeam(team_id team);
			// Moved from where X put it to a free spot on screen: yserver
			// must hear the new position.
			bool				WasPlaced() const { return fPlaced; }
			void				SendPosition();
	virtual	void				MessageReceived(BMessage* message);

	// Called with the window locked, from the connection's reader.
			void				SetBacking(const server_backing& backing,
									int fd);
			void				ShowFrame(const server_frame& frame,
									const host_rect* damage);
			void				ApplyGeometry(const host_geometry& geometry,
									uint64 acked);
			void				ApplyInfo(const server_info& info,
									const char* title);
			void				ApplyRequest(const server_wm_request& request);
			void				UpdateCursor();

	virtual	void				DispatchMessage(BMessage* message,
									BHandler* handler);
	virtual	void				FrameMoved(BPoint origin);
	virtual	void				FrameResized(float width, float height);
	virtual	void				WindowActivated(bool active);
	virtual	void				Minimize(bool minimize);
	virtual	bool				QuitRequested();

private:
	friend class XView;

			void				_SendConfigure(uint16 type);
			void				_ReleaseBacking();
			void				_Key(uint16 code, bool pressed);
			void				_Modifiers(uint32 modifiers);

			// A move or resize the client asked for (_NET_WM_MOVERESIZE):
			// the window follows the pointer until the buttons go up.
			bool				_Dragging() const { return fDrag != kDragNone; }
			void				_BeginDrag(uint32 request, uint32 arg);
			void				_DragTo(BPoint screenWhere);
			void				_EndDrag();

			XHost*				fHost;
			HostConnection*		fConnection;
			uint64				fId;
			BView*				fView;
			BBitmap*			fBitmap;
			bool				fShown;
			bool				fPlaced;
			bool				fPopup;
			team_id				fClientTeam;

			uint64				fGeneration;
			uint8*				fMap;
			size_t				fMapSize;
			uint16				fWidth;
			uint16				fHeight;
			uint32				fStride;

			// The geometry yserver last set: the native move or resize it
			// causes is not sent back.
			BRect				fApplied;
			uint32				fModifiers;
			// The serial of the last move or resize sent: an answer to an
			// older one carries a geometry already superseded.
			uint64				fLastSerial;
			ModifierKey			fModifierKeys[8];

			enum { kDragNone, kDragMove, kDragResize };
			int32				fDrag;
			uint32				fDragEdge;
			BPoint				fDragStart;
			BPoint				fDragLocal;
			BRect				fDragFrame;
};


#endif	// X_WINDOW_H
