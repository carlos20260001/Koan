/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "XHost.h"

#include <Autolock.h>
#include <Bitmap.h>
#include <Clipboard.h>
#include <Keymap.h>
#include <Roster.h>
#include <Screen.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include "XWindow.h"


static const char* kSignature = "application/x-vnd.vos-x_host";
static const char* kServerPath = "/system/servers/yserver";
static const char* kSocketDir = "/tmp/.X11-unix";


// #pragma mark - HostConnection


HostConnection::HostConnection(int socket)
	:
	fSocket(socket),
	fLock("x_host connection")
{
}


HostConnection::~HostConnection()
{
	if (fSocket >= 0)
		close(fSocket);
}


status_t
HostConnection::Send(uint16 type, const void* body, size_t size, int fd)
{
	uint8 packet[HOST_MAX_PACKET];
	if (size + sizeof(host_header) > sizeof(packet))
		return B_BAD_VALUE;
	host_header header = {};
	header.type = type;
	header.size = (uint32)size;
	memcpy(packet, &header, sizeof(header));
	if (size > 0)
		memcpy(packet + sizeof(header), body, size);

	iovec iov = { packet, sizeof(header) + size };
	msghdr message = {};
	message.msg_iov = &iov;
	message.msg_iovlen = 1;
	char control[CMSG_SPACE(sizeof(int))] = {};
	if (fd >= 0) {
		message.msg_control = control;
		message.msg_controllen = sizeof(control);
		cmsghdr* c = CMSG_FIRSTHDR(&message);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}

	BAutolock locker(fLock);
	ssize_t sent;
	do {
		sent = sendmsg(fSocket, &message, MSG_NOSIGNAL);
	} while (sent < 0 && errno == EINTR);
	return sent < 0 ? errno : B_OK;
}


// A window never shown, there for B_SCREEN_CHANGED, which the Interface Kit
// gives windows only.
class ScreenWatcher : public BWindow {
public:
	ScreenWatcher()
		:
		BWindow(BRect(0, 0, 0, 0), "x_host screen", B_NO_BORDER_WINDOW_LOOK,
			B_NORMAL_WINDOW_FEEL, B_AVOID_FOCUS | B_NOT_MOVABLE
				| B_NOT_RESIZABLE)
	{
	}

	virtual void ScreenChanged(BRect frame, color_space mode)
	{
		BWindow::ScreenChanged(frame, mode);
		be_app->PostMessage(kMsgXHostScreenChanged);
	}
};


// #pragma mark - XHost


XHost::XHost()
	:
	BApplication(kSignature),
	fConnection(NULL),
	fServer(-1),
	fReader(-1),
	fDisplayPipe(-1),
	fWindowsLock("x_host windows"),
	fCursor(NULL),
	fClients(this),
	fSerial(0),
	fScaleMilli(1000),
	fScreenWatcher(NULL)
{
}


XHost::~XHost()
{
	be_roster->StopWatching(be_app_messenger);
	fClients.QuitAll();
	if (be_clipboard != NULL)
		be_clipboard->StopWatching(be_app_messenger);
	if (fServer > 0) {
		kill(fServer, SIGTERM);
		waitpid(fServer, NULL, 0);
		// Programs launched from now on must not get a display that is
		// gone (BRoster reads the file, PORTING.md M12 P4).
		if (!fDisplayFile.empty())
			unlink(fDisplayFile.c_str());
	}
	if (fConnection != NULL)
		shutdown(fConnection->Socket(), SHUT_RDWR);
	if (fReader >= 0) {
		status_t result;
		wait_for_thread(fReader, &result);
	}
	delete fConnection;
	delete fCursor;
}


void
XHost::ReadyToRun()
{
	if (_UseRunningServer()) {
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	if (_StartServer() != B_OK) {
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	// the X clients registered as applications leave with their processes
	be_roster->StartWatching(be_app_messenger, B_REQUEST_QUIT);

	fReader = spawn_thread(_ReaderEntry, "x_host reader", B_DISPLAY_PRIORITY,
		this);
	resume_thread(fReader);

	// The native clipboard, for X's CLIPBOARD: what it holds now, and
	// every change.
	be_clipboard->StartWatching(be_app_messenger);
	_SendClipboard();

	// The keymap's options (HOST_HELLO has its layout only); every change
	// comes as B_KEY_MAP_LOADED.
	_SendKeyboardLayout();

	// Screen changes (size, scale) arrive at windows only.
	fScreenWatcher = new ScreenWatcher();
	fScreenWatcher->Hide();
	fScreenWatcher->Show();
}


void
XHost::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_CLIPBOARD_CHANGED:
			_SendClipboard();
			break;
		case kMsgXHostScreenChanged:
			_ScreenChanged();
			break;
		case B_KEY_MAP_LOADED:
			// Keymap preferences switched the keymap: X clients take its
			// layout, as with setxkbmap.
			_SendKeyboardLayout();
			break;
		case B_SOME_APP_QUIT:
		{
			// an X client's process ended: its registration is gone
			team_id team;
			if (message->FindInt32("be:team", &team) == B_OK)
				fClients.AppQuit(team);
			break;
		}
		default:
			BApplication::MessageReceived(message);
			break;
	}
}


bool
XHost::QuitRequested()
{
	if (fScreenWatcher != NULL && fScreenWatcher->Lock()) {
		fScreenWatcher->Quit();
		fScreenWatcher = NULL;
	}
	// The windows only ask yserver to close (XWindow::QuitRequested);
	// x_host itself goes when asked.
	return true;
}


uint64
XHost::NextSerial()
{
	return atomic_add64((int64*)&fSerial, 1) + 1;
}


// An X server is already serving this session: its socket takes
// connections. Use it and start none.
static bool
display_is_live(int display)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s/X%d",
		kSocketDir, display);
	bool live = connect(fd, (sockaddr*)&address, sizeof(address)) == 0;
	close(fd);
	return live;
}


bool
XHost::_UseRunningServer()
{
	const char* display = getenv("DISPLAY");
	if (display != NULL && display[0] == ':') {
		int number = atoi(display + 1);
		if (display_is_live(number)) {
			fprintf(stderr, "x_host: DISPLAY=%s is already served; "
				"using it\n", display);
			_PublishDisplay(display);
			return true;
		}
	}

	DIR* dir = opendir(kSocketDir);
	if (dir == NULL)
		return false;
	bool found = false;
	while (dirent* entry = readdir(dir)) {
		if (entry->d_name[0] != 'X')
			continue;
		char* end = NULL;
		long number = strtol(entry->d_name + 1, &end, 10);
		if (end == entry->d_name + 1 || *end != '\0' || number < 0)
			continue;
		if (display_is_live((int)number)) {
			char name[32];
			snprintf(name, sizeof(name), ":%ld", number);
			fprintf(stderr, "x_host: an X server serves %s; using it\n",
				name);
			_PublishDisplay(name);
			found = true;
			break;
		}
	}
	closedir(dir);
	return found;
}


status_t
XHost::_StartServer()
{
	if (access(kServerPath, X_OK) != 0) {
		fprintf(stderr, "x_host: %s: %s\n", kServerPath, strerror(errno));
		return B_ENTRY_NOT_FOUND;
	}

	int sockets[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sockets) != 0) {
		fprintf(stderr, "x_host: socketpair: %s\n", strerror(errno));
		return errno;
	}
	int displayPipe[2];
	if (pipe2(displayPipe, O_CLOEXEC) != 0) {
		fprintf(stderr, "x_host: pipe: %s\n", strerror(errno));
		close(sockets[0]);
		close(sockets[1]);
		return errno;
	}

	fConnection = new HostConnection(sockets[0]);
	// The hello is read before yserver opens anything: send it first.
	_SendHello();

	pid_t child = fork();
	if (child < 0) {
		fprintf(stderr, "x_host: fork: %s\n", strerror(errno));
		close(sockets[1]);
		close(displayPipe[0]);
		close(displayPipe[1]);
		return errno;
	}
	if (child == 0) {
		// The two descriptors as 3 and 4, without close-on-exec.
		dup2(sockets[1], 3);
		dup2(displayPipe[1], 4);
		// No render node means no GPU: let yserver use the software
		// Vulkan device rather than refuse to start.
		bool renderNode = false;
		if (DIR* dri = opendir("/dev/dri")) {
			while (dirent* entry = readdir(dri)) {
				if (strncmp(entry->d_name, "renderD", 7) == 0)
					renderNode = true;
			}
			closedir(dri);
		}
		if (!renderNode)
			setenv("YSERVER_ALLOW_SOFTWARE_VULKAN", "1", 1);
		execl(kServerPath, "yserver", "--host-fd", "3", "-displayfd", "4",
			"-nolisten", "tcp", (char*)NULL);
		fprintf(stderr, "x_host: exec %s: %s\n", kServerPath,
			strerror(errno));
		_exit(127);
	}

	close(sockets[1]);
	close(displayPipe[1]);
	fServer = child;
	fDisplayPipe = displayPipe[0];
	return B_OK;
}


void
XHost::_SendHello()
{
	host_hello hello = {};
	hello.version = HOST_PROTOCOL_VERSION;
	BScreen screen;
	BRect frame = screen.Frame();
	float scale = std::max(1.0f, screen.DeviceScale());
	atomic_set(&fScaleMilli, (int32)roundf(scale * 1000));
	fScreenFrame = frame;
	// The X root is the screen in its frame buffer's pixels.
	hello.width = (uint16)roundf((frame.IntegerWidth() + 1) * scale);
	hello.height = (uint16)roundf((frame.IntegerHeight() + 1) * scale);
	display_mode mode;
	if (screen.GetMode(&mode) == B_OK && mode.timing.h_total > 0
		&& mode.timing.v_total > 0) {
		hello.refresh_mhz = (uint32)((uint64)mode.timing.pixel_clock
			* 1000000 / ((uint64)mode.timing.h_total * mode.timing.v_total));
	}
	hello.scale_milli = (uint32)fScaleMilli;
	BString layout, variant, options;
	get_current_xkb_layout(layout, variant, options);
	strlcpy(hello.layout, layout.String(), sizeof(hello.layout));
	strlcpy(hello.variant, variant.String(), sizeof(hello.variant));
	fConnection->Send(HOST_HELLO, &hello, sizeof(hello));
}


void
XHost::_ScreenChanged()
{
	if (fConnection == NULL)
		return;
	BScreen screen;
	BRect frame = screen.Frame();
	float scale = std::max(1.0f, screen.DeviceScale());
	int32 scaleMilli = (int32)roundf(scale * 1000);
	if (frame == fScreenFrame && scaleMilli == atomic_get(&fScaleMilli))
		return;
	fScreenFrame = frame;
	atomic_set(&fScaleMilli, scaleMilli);

	host_screen message = {};
	message.width = (uint16)roundf((frame.IntegerWidth() + 1) * scale);
	message.height = (uint16)roundf((frame.IntegerHeight() + 1) * scale);
	display_mode mode;
	if (screen.GetMode(&mode) == B_OK && mode.timing.h_total > 0
		&& mode.timing.v_total > 0) {
		message.refresh_mhz = (uint32)((uint64)mode.timing.pixel_clock
			* 1000000 / ((uint64)mode.timing.h_total * mode.timing.v_total));
	}
	message.scale_milli = (uint32)scaleMilli;
	fConnection->Send(HOST_SCREEN_CHANGED, &message, sizeof(message));

	// The windows keep their size on screen: in X pixels at the new scale.
	BAutolock locker(fWindowsLock);
	for (std::map<uint64, XWindow*>::iterator it = fWindows.begin();
			it != fWindows.end(); it++) {
		it->second->PostMessage(kMsgXWindowResendGeometry);
	}
}


void
XHost::_SendKeyboardLayout()
{
	if (fConnection == NULL)
		return;
	host_keyboard_layout message = {};
	BString layout, variant, options;
	get_current_xkb_layout(layout, variant, options);
	strlcpy(message.layout, layout.String(), sizeof(message.layout));
	strlcpy(message.variant, variant.String(), sizeof(message.variant));
	strlcpy(message.options, options.String(), sizeof(message.options));
	fConnection->Send(HOST_KEYBOARD_LAYOUT, &message, sizeof(message));
}


// The display for the session's programs: in the environment of what
// x_host starts, and in a file the login shells' profile reads
// (data/profile.d/vos-x-display.sh).
void
XHost::_PublishDisplay(const char* display)
{
	setenv("DISPLAY", display, 1);
	const char* runtime = getenv("XDG_RUNTIME_DIR");
	std::string path = runtime != NULL && runtime[0] != '\0'
		? std::string(runtime) : std::string("/tmp");
	path += "/vos-x-display";
	std::string temporary = path + ".new";
	FILE* file = fopen(temporary.c_str(), "w");
	if (file == NULL) {
		fprintf(stderr, "x_host: %s: %s\n", temporary.c_str(),
			strerror(errno));
		return;
	}
	fprintf(file, "%s\n", display);
	fclose(file);
	if (rename(temporary.c_str(), path.c_str()) != 0) {
		fprintf(stderr, "x_host: %s: %s\n", path.c_str(), strerror(errno));
		unlink(temporary.c_str());
		return;
	}
	if (fServer > 0)
		fDisplayFile = path;
}


status_t
XHost::_ReaderEntry(void* data)
{
	((XHost*)data)->_Reader();
	return B_OK;
}


void
XHost::_Reader()
{
	// yserver writes the display number once it listens.
	char number[32] = {};
	ssize_t length = 0;
	while (length < (ssize_t)sizeof(number) - 1) {
		ssize_t n = read(fDisplayPipe, number + length,
			sizeof(number) - 1 - length);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		length += n;
		if (memchr(number, '\n', length) != NULL)
			break;
	}
	close(fDisplayPipe);
	fDisplayPipe = -1;
	if (length > 0) {
		number[strcspn(number, "\n")] = '\0';
		char display[40];
		snprintf(display, sizeof(display), ":%s", number);
		fprintf(stderr, "x_host: yserver serves %s\n", display);
		_PublishDisplay(display);
	}

	uint8* buffer = new uint8[HOST_MAX_PACKET];
	int socket = fConnection->Socket();
	while (true) {
		iovec iov = { buffer, HOST_MAX_PACKET };
		char control[CMSG_SPACE(sizeof(int))];
		msghdr header = {};
		header.msg_iov = &iov;
		header.msg_iovlen = 1;
		header.msg_control = control;
		header.msg_controllen = sizeof(control);
		ssize_t n = recvmsg(socket, &header, MSG_CMSG_CLOEXEC);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			fprintf(stderr, "x_host: yserver closed the connection\n");
			break;
		}
		int fd = -1;
		for (cmsghdr* c = CMSG_FIRSTHDR(&header); c != NULL;
				c = CMSG_NXTHDR(&header, c)) {
			if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
				memcpy(&fd, CMSG_DATA(c), sizeof(int));
		}
		if ((size_t)n < sizeof(host_header)) {
			if (fd >= 0)
				close(fd);
			continue;
		}
		host_header packet;
		memcpy(&packet, buffer, sizeof(packet));
		size_t size = (size_t)n - sizeof(host_header);
		_Handle(packet.type, buffer + sizeof(host_header), size, fd);
	}
	delete[] buffer;

	// yserver is gone: so are its windows.
	PostMessage(B_QUIT_REQUESTED);
}


// A body shorter than its struct is padded with zeros: every field then
// reads as absent.
template<typename T>
static T
body_as(const uint8* body, size_t size)
{
	T value = {};
	memcpy(&value, body, size < sizeof(T) ? size : sizeof(T));
	return value;
}


void
XHost::_Handle(uint16 type, const uint8* body, size_t size, int fd)
{
	switch (type) {
		case SERVER_HELLO:
		{
			server_hello hello = body_as<server_hello>(body, size);
			if (hello.version != HOST_PROTOCOL_VERSION) {
				fprintf(stderr, "x_host: yserver speaks version %u, x_host "
					"%u\n", hello.version, HOST_PROTOCOL_VERSION);
			}
			break;
		}

		case SERVER_MAPPED:
			_Mapped(body, size);
			break;

		case SERVER_UNMAPPED:
		case SERVER_DESTROYED:
			_RemoveWindow(body_as<server_window>(body, size).id);
			break;

		case SERVER_CONFIGURED:
		{
			server_configured configured
				= body_as<server_configured>(body, size);
			if (XWindow* window = _Window(configured.id)) {
				window->ApplyGeometry(configured.geometry, configured.acked);
				window->Unlock();
			}
			break;
		}

		case SERVER_INFO:
		{
			server_info info = body_as<server_info>(body, size);
			size_t titleSize = info.title_size;
			if (sizeof(info) + titleSize > size)
				titleSize = size > sizeof(info) ? size - sizeof(info) : 0;
			std::string title((const char*)body + sizeof(info), titleSize);
			if (XWindow* window = _Window(info.id)) {
				window->ApplyInfo(info, title.c_str());
				window->Unlock();
			}
			break;
		}

		case SERVER_WM_REQUEST:
		{
			server_wm_request request
				= body_as<server_wm_request>(body, size);
			if (XWindow* window = _Window(request.id)) {
				window->ApplyRequest(request);
				window->Unlock();
			}
			break;
		}

		case SERVER_BACKING:
		{
			server_backing backing = body_as<server_backing>(body, size);
			if (fd < 0)
				break;
			if (XWindow* window = _Window(backing.id)) {
				window->SetBacking(backing, fd);
				fd = -1;
				window->Unlock();
			}
			break;
		}

		case SERVER_FRAME:
		{
			server_frame frame = body_as<server_frame>(body, size);
			size_t available = size > sizeof(frame)
				? (size - sizeof(frame)) / sizeof(host_rect) : 0;
			if (frame.damage_count > available)
				frame.damage_count = (uint32)available;
			host_rect* damage = new host_rect[frame.damage_count + 1];
			memcpy(damage, body + sizeof(frame),
				frame.damage_count * sizeof(host_rect));
			if (XWindow* window = _Window(frame.id)) {
				window->ShowFrame(frame, damage);
				window->Unlock();
			} else {
				// No window to show it in: give the slot back anyway.
				host_frame_released release = {};
				release.id = frame.id;
				release.generation = frame.generation;
				release.seq = frame.seq;
				release.slot = frame.slot;
				fConnection->Send(HOST_FRAME_RELEASED, &release,
					sizeof(release));
			}
			delete[] damage;
			break;
		}

		case SERVER_CURSOR:
			_SetCursor(body, size);
			break;

		case SERVER_CLIPBOARD:
			_ReceiveClipboard(body, size, fd);
			fd = -1;
			break;

		case SERVER_RESTACKED:
			_Restacked(body_as<server_restacked>(body, size));
			break;

		case SERVER_POINTER_LOCK:
			// Not supported yet.
			break;

		default:
			break;
	}
	if (fd >= 0)
		close(fd);
}


// The window for `id`, locked; NULL when there is none.
XWindow*
XHost::_Window(uint64 id)
{
	XWindow* window = NULL;
	{
		BAutolock locker(fWindowsLock);
		std::map<uint64, XWindow*>::iterator found = fWindows.find(id);
		if (found != fWindows.end())
			window = found->second;
	}
	if (window == NULL || !window->Lock())
		return NULL;
	return window;
}


void
XHost::_RemoveWindow(uint64 id)
{
	XWindow* window = NULL;
	{
		BAutolock locker(fWindowsLock);
		std::map<uint64, XWindow*>::iterator found = fWindows.find(id);
		if (found == fWindows.end())
			return;
		window = found->second;
		fWindows.erase(found);
	}
	if (window->Lock())
		window->Quit();
}


void
XHost::_Mapped(const uint8* body, size_t size)
{
	server_mapped info = body_as<server_mapped>(body, size);
	if (info.id == 0)
		return;
	size_t titleSize = info.title_size;
	if (sizeof(info) + titleSize > size)
		titleSize = size > sizeof(info) ? size - sizeof(info) : 0;
	std::string title((const char*)body + sizeof(info), titleSize);
	// WM_CLASS: "instance\0class"
	std::string instance;
	std::string className;
	size_t classOffset = sizeof(info) + titleSize;
	if (classOffset < size) {
		size_t classSize = std::min((size_t)info.class_size,
			size - classOffset);
		std::string wmClass((const char*)body + classOffset, classSize);
		size_t nul = wmClass.find('\0');
		instance = wmClass.substr(0, nul);
		if (nul != std::string::npos)
			className = wmClass.substr(nul + 1);
		size_t end = className.find('\0');
		if (end != std::string::npos)
			className.resize(end);
	}

	// A window yserver maps again replaces the old one.
	_RemoveWindow(info.id);

	XWindow* window = new XWindow(this, info, title.c_str());
	{
		BAutolock locker(fWindowsLock);
		fWindows[info.id] = window;
	}

	// The X program as an application of its own (Deskbar, activation).
	team_id clientTeam = fClients.ClientMapped(info.pid, instance.c_str(),
		className.c_str());
	if (clientTeam > 0)
		window->SetClientTeam(clientTeam);

	host_window ready = { info.id };
	fConnection->Send(HOST_WINDOW_READY, &ready, sizeof(ready));

	if (window->Lock()) {
		if (window->WasPlaced())
			window->SendPosition();
		window->Unlock();
	}
}


void
XHost::CloseClientWindows(team_id team)
{
	BAutolock locker(fWindowsLock);
	for (std::map<uint64, XWindow*>::iterator it = fWindows.begin();
			it != fWindows.end(); it++) {
		XWindow* window = it->second;
		// XWindow::QuitRequested() asks the client to close the window
		if (window->ClientTeam() == team && !window->IsPopup())
			window->PostMessage(B_QUIT_REQUESTED);
	}
}


void
XHost::_SetCursor(const uint8* body, size_t size)
{
	server_cursor cursor = body_as<server_cursor>(body, size);
	size_t pixels = (size_t)cursor.width * cursor.height * 4;
	BCursor* next;
	if (cursor.width == 0 || cursor.height == 0
		|| sizeof(cursor) + pixels > size) {
		next = new BCursor(B_CURSOR_ID_NO_CURSOR);
	} else {
		BBitmap bitmap(BRect(0, 0, cursor.width - 1, cursor.height - 1),
			B_RGBA32);
		bitmap.ImportBits(body + sizeof(cursor), (int32)pixels,
			cursor.width * 4, 0, B_RGBA32);
		next = new BCursor(&bitmap, BPoint(cursor.hot_x, cursor.hot_y));
	}

	BCursor* previous = fCursor;
	fCursor = next;

	BAutolock locker(fWindowsLock);
	for (std::map<uint64, XWindow*>::iterator it = fWindows.begin();
			it != fWindows.end(); it++) {
		if (it->second->Lock()) {
			it->second->UpdateCursor();
			it->second->Unlock();
		}
	}
	delete previous;
}


// A client restacked its window (XRaiseWindow, a ConfigureWindow with a
// sibling): `id` now sits directly above `above`. The native window system
// can only put a window directly behind another, so the one below goes
// behind the one above; a lowering to the bottom stays native. Popups float
// above all windows anyway.
void
XHost::_Restacked(const server_restacked& restacked)
{
	if (restacked.acked != 0 || restacked.above == 0)
		return;
	XWindow* window = NULL;
	XWindow* below = NULL;
	{
		BAutolock locker(fWindowsLock);
		std::map<uint64, XWindow*>::iterator found
			= fWindows.find(restacked.id);
		if (found != fWindows.end())
			window = found->second;
		found = fWindows.find(restacked.above);
		if (found != fWindows.end())
			below = found->second;
	}
	// Windows go only from this thread (_RemoveWindow): both stay valid.
	if (window == NULL || below == NULL || window->IsPopup()
		|| below->IsPopup())
		return;
	below->SendBehind(window);
}


// The native clipboard's text to yserver, in a sealed memfd.
void
XHost::_SendClipboard()
{
	if (fConnection == NULL)
		return;
	std::string text;
	if (be_clipboard->Lock()) {
		const void* data = NULL;
		ssize_t length = 0;
		BMessage* clip = be_clipboard->Data();
		if (clip != NULL && clip->FindData("text/plain", B_MIME_TYPE, &data,
				&length) == B_OK && data != NULL && length > 0) {
			text.assign((const char*)data, (size_t)length);
		}
		be_clipboard->Unlock();
	}
	if (text.size() > HOST_MAX_CLIPBOARD)
		text.clear();

	host_clipboard clipboard = {};
	int fd = -1;
	if (!text.empty()) {
		fd = memfd_create("x_host-clipboard", MFD_CLOEXEC | MFD_ALLOW_SEALING);
		if (fd < 0 || write(fd, text.data(), text.size())
				!= (ssize_t)text.size()) {
			fprintf(stderr, "x_host: clipboard memfd: %s\n", strerror(errno));
			if (fd >= 0)
				close(fd);
			return;
		}
		fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE
			| F_SEAL_SEAL);
		clipboard.size = (uint32)text.size();
	}
	fConnection->Send(HOST_CLIPBOARD, &clipboard, sizeof(clipboard), fd);
	if (fd >= 0)
		close(fd);
}


// An X client's CLIPBOARD text, for the native clipboard.
void
XHost::_ReceiveClipboard(const uint8* body, size_t size, int fd)
{
	host_clipboard clipboard = body_as<host_clipboard>(body, size);
	std::string text;
	if (clipboard.size > 0 && clipboard.size <= HOST_MAX_CLIPBOARD
		&& fd >= 0) {
		text.resize(clipboard.size);
		ssize_t read = pread(fd, &text[0], text.size(), 0);
		if (read != (ssize_t)text.size())
			text.clear();
	}
	if (fd >= 0)
		close(fd);
	if (text.empty())
		return;

	if (!be_clipboard->Lock())
		return;
	be_clipboard->Clear();
	if (BMessage* clip = be_clipboard->Data()) {
		clip->AddData("text/plain", B_MIME_TYPE, text.data(),
			(ssize_t)text.size());
		be_clipboard->Commit();
	}
	be_clipboard->Unlock();
}


int
main()
{
	XHost host;
	host.Run();
	return 0;
}
