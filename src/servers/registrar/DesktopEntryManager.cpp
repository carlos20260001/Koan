/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "DesktopEntryManager.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <set>

#include <Bitmap.h>
#include <Entry.h>
#include <IconUtils.h>
#include <Message.h>
#include <MessageRunner.h>
#include <MimeType.h>
#include <Messenger.h>
#include <NodeMonitor.h>
#include <String.h>
#include <StringList.h>
#include <TranslationUtils.h>

#include <DesktopEntry.h>
#include <mime/Database.h>
#include <mime/DatabaseLocation.h>

#include "Debug.h"


using BPrivate::Storage::Mime::Database;


namespace {

enum {
	kMsgScan			= 'xdgS',
	kMsgScanResult		= 'xdgR',
};

// Waited for after a change in an applications directory: a package
// installs many files at once.
const bigtime_t kRescanDelay = 1500000;
// Bitmap icons need app_server's palette, which the registrar may start
// without: retried this often, this far apart.
const int32 kMaxIconRetries = 20;
const bigtime_t kIconRetryDelay = 15000000;
const int32 kMaxEntries = 4096;
const int kMaxDepth = 3;

// Written with each type: when it still matches, the type is left alone.
const char* kStampAttribute = "META:XDG_STAMP";
const char* kStampVersion = "1";


struct ScanFile {
	BString	id;
	BString	path;
};


void
collect_files(const BString& directory, const BString& idPrefix, int depth,
	std::vector<ScanFile>& files, std::set<BString>& ids)
{
	DIR* dir = opendir(directory.String());
	if (dir == NULL)
		return;

	while (struct dirent* entry = readdir(dir)) {
		if (entry->d_name[0] == '.' || (int32)files.size() >= kMaxEntries)
			continue;

		BString path(directory);
		path << '/' << entry->d_name;
		struct stat st;
		if (stat(path.String(), &st) != 0)
			continue;

		BString id(idPrefix);
		id << entry->d_name;
		if (S_ISDIR(st.st_mode)) {
			if (depth < kMaxDepth) {
				collect_files(path, BString(id) << '-', depth + 1, files,
					ids);
			}
			continue;
		}
		if (!S_ISREG(st.st_mode)
			|| !DesktopEntry::IsDesktopEntryFile(entry->d_name)) {
			continue;
		}

		// the first directory with an ID decides (XDG precedence)
		if (ids.find(id) != ids.end())
			continue;
		ids.insert(id);

		ScanFile file;
		file.id = id;
		file.path = path;
		files.push_back(file);
	}
	closedir(dir);
}


BString
modification_stamp(const char* path)
{
	struct stat st;
	BString stamp;
	if (stat(path, &st) == 0) {
		stamp.SetToFormat("%lld.%09ld", (long long)st.st_mtim.tv_sec,
			(long)st.st_mtim.tv_nsec);
	}
	return stamp;
}


BString
file_url(const char* path)
{
	BString url("file://");
	for (const unsigned char* p = (const unsigned char*)path; *p != '\0';
			p++) {
		if (*p == '%' || *p <= ' ' || *p >= 0x7f)
			url << BString().SetToFormat("%%%02X", *p);
		else
			url.Append((char)*p, 1);
	}
	return url;
}


// Area-averages an RGBA32 bitmap down (or up) to size x size, weighting
// the colours by alpha.
BBitmap*
scale_icon(const BBitmap* source, int32 size)
{
	BBitmap* result = new(std::nothrow) BBitmap(
		BRect(0, 0, size - 1, size - 1), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	if (result == NULL || result->InitCheck() != B_OK) {
		delete result;
		return NULL;
	}

	const int32 sourceWidth = source->Bounds().IntegerWidth() + 1;
	const int32 sourceHeight = source->Bounds().IntegerHeight() + 1;
	// keep the aspect ratio, centred
	const double scale = std::min((double)size / sourceWidth,
		(double)size / sourceHeight);
	const double offsetX = (size - sourceWidth * scale) / 2.0;
	const double offsetY = (size - sourceHeight * scale) / 2.0;

	const uint8* sourceBits = (const uint8*)source->Bits();
	const int32 sourceBPR = source->BytesPerRow();
	uint8* bits = (uint8*)result->Bits();
	const int32 bpr = result->BytesPerRow();

	for (int32 y = 0; y < size; y++) {
		for (int32 x = 0; x < size; x++) {
			int32 x0 = (int32)((x - offsetX) / scale);
			int32 x1 = (int32)((x + 1 - offsetX) / scale);
			int32 y0 = (int32)((y - offsetY) / scale);
			int32 y1 = (int32)((y + 1 - offsetY) / scale);
			x0 = std::max<int32>(x0, 0);
			y0 = std::max<int32>(y0, 0);
			x1 = std::min<int32>(std::max(x1, x0 + 1), sourceWidth);
			y1 = std::min<int32>(std::max(y1, y0 + 1), sourceHeight);

			uint64 sum[4] = { 0, 0, 0, 0 };
			uint32 count = 0;
			for (int32 sy = y0; sy < y1; sy++) {
				const uint8* row = sourceBits + sy * sourceBPR;
				for (int32 sx = x0; sx < x1; sx++) {
					const uint8* pixel = row + sx * 4;
					sum[0] += pixel[0] * pixel[3];
					sum[1] += pixel[1] * pixel[3];
					sum[2] += pixel[2] * pixel[3];
					sum[3] += pixel[3];
					count++;
				}
			}

			uint8* pixel = bits + y * bpr + x * 4;
			bool inside = x >= offsetX && x < size - offsetX
				&& y >= offsetY && y < size - offsetY;
			if (count == 0 || sum[3] == 0 || !inside) {
				memset(pixel, 0, 4);
				continue;
			}
			pixel[0] = (uint8)(sum[0] / sum[3]);
			pixel[1] = (uint8)(sum[1] / sum[3]);
			pixel[2] = (uint8)(sum[2] / sum[3]);
			pixel[3] = (uint8)(sum[3] / count);
		}
	}
	return result;
}


// A bitmap icon file (PNG, XPM, ...) as the B_CMAP8 large and mini icons
// the database keeps for bitmap icons.
status_t
add_bitmap_icons(const char* path, BMessage& entry)
{
	BBitmap* decoded = BTranslationUtils::GetBitmapFile(path);
	if (decoded == NULL)
		return B_BAD_DATA;

	BBitmap rgba(decoded->Bounds(), B_BITMAP_NO_SERVER_LINK, B_RGBA32);
	bool ok = rgba.InitCheck() == B_OK
		&& rgba.ImportBits(decoded) == B_OK;
	delete decoded;
	if (!ok)
		return B_NO_MEMORY;

	static const struct {
		int32		size;
		const char*	field;
	} kSizes[] = {
		{ 32, "icon:large" },
		{ 16, "icon:mini" }
	};
	for (size_t i = 0; i < sizeof(kSizes) / sizeof(kSizes[0]); i++) {
		BBitmap* scaled = scale_icon(&rgba, kSizes[i].size);
		if (scaled == NULL)
			return B_NO_MEMORY;
		BBitmap cmap8(scaled->Bounds(), B_BITMAP_NO_SERVER_LINK, B_CMAP8);
		status_t error = cmap8.InitCheck();
		if (error == B_OK) {
			// B_NO_INIT until app_server, which has the palette, runs
			error = BIconUtils::ConvertToCMAP8(scaled, &cmap8);
		}
		if (error == B_OK) {
			error = entry.AddData(kSizes[i].field, B_RAW_TYPE, cmap8.Bits(),
				cmap8.BitsLength());
		}
		delete scaled;
		if (error != B_OK)
			return error;
	}
	return B_OK;
}


BString
truncated(BString text)
{
	// short and long descriptions are limited like MIME types
	if (text.Length() >= B_MIME_TYPE_LENGTH) {
		text.TruncateChars(B_MIME_TYPE_LENGTH / 4);
		text << "…";
	}
	return text;
}

}	// namespace


DesktopEntryManager::DesktopEntryManager(Database* database)
	:
	BHandler("desktop entries"),
	fDatabase(database),
	fScanThread(-1),
	fRescan(false),
	fIconRetries(0),
	fScanRunner(NULL)
{
}


DesktopEntryManager::~DesktopEntryManager()
{
	delete fScanRunner;
	stop_watching(this);
	if (fScanThread >= 0) {
		status_t result;
		wait_for_thread(fScanThread, &result);
	}
}


void
DesktopEntryManager::Start()
{
	_StartScan();
}


void
DesktopEntryManager::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgScan:
			delete fScanRunner;
			fScanRunner = NULL;
			_StartScan();
			break;

		case kMsgScanResult:
		{
			status_t result;
			if (fScanThread >= 0)
				wait_for_thread(fScanThread, &result);
			fScanThread = -1;
			BMessage* scan = NULL;
			if (message->FindPointer("result", (void**)&scan) == B_OK
				&& scan != NULL) {
				_Apply(*scan);
				_Watch(*scan);
				if (scan->GetBool("retry", false)
					&& fIconRetries < kMaxIconRetries) {
					fIconRetries++;
					_ScheduleScan(kIconRetryDelay);
				}
				delete scan;
			}
			if (fRescan) {
				fRescan = false;
				_ScheduleScan(kRescanDelay);
			}
			break;
		}

		case B_NODE_MONITOR:
			if (_IsRelevant(message))
				_ScheduleScan(kRescanDelay);
			break;

		default:
			BHandler::MessageReceived(message);
			break;
	}
}


void
DesktopEntryManager::_StartScan()
{
	if (fScanThread >= 0) {
		fRescan = true;
		return;
	}

	fScanThread = spawn_thread(&_ScanThreadEntry, "desktop entry scan",
		B_LOW_PRIORITY, this);
	if (fScanThread < 0 || resume_thread(fScanThread) != B_OK) {
		ERROR("DesktopEntryManager: no scan thread: %s\n",
			strerror(fScanThread));
		fScanThread = -1;
	}
}


void
DesktopEntryManager::_ScheduleScan(bigtime_t delay)
{
	if (fScanRunner != NULL)
		return;

	BMessage message(kMsgScan);
	fScanRunner = new(std::nothrow) BMessageRunner(BMessenger(this),
		&message, delay, 1);
	if (fScanRunner != NULL && fScanRunner->InitCheck() != B_OK) {
		delete fScanRunner;
		fScanRunner = NULL;
		_StartScan();
	}
}


/*static*/ status_t
DesktopEntryManager::_ScanThreadEntry(void* data)
{
	DesktopEntryManager* manager = (DesktopEntryManager*)data;
	// The result can be large (bitmap icons): it is handed over by pointer,
	// not through the port.
	BMessage* result = new(std::nothrow) BMessage(kMsgScanResult);
	if (result != NULL)
		manager->_Scan(*result);
	BMessage notification(kMsgScanResult);
	notification.AddPointer("result", result);
	if (BMessenger(manager).SendMessage(&notification) != B_OK)
		delete result;
	return B_OK;
}


/*!	Runs on the scan thread: reads the entries and their icons, touches
	nothing in the database.
*/
void
DesktopEntryManager::_Scan(BMessage& result)
{
	BStringList directories = DesktopEntry::ApplicationDirectories();
	std::vector<ScanFile> files;
	std::set<BString> ids;
	for (int32 i = 0; i < directories.CountStrings(); i++) {
		const BString& directory = directories.StringAt(i);
		struct stat st;
		if (stat(directory.String(), &st) != 0 || !S_ISDIR(st.st_mode))
			continue;
		result.AddString("directory", directory);
		collect_files(directory, BString(), 0, files, ids);
	}

	const char* locale = getenv("LC_ALL");
	if (locale == NULL || locale[0] == '\0')
		locale = getenv("LC_MESSAGES");
	if (locale == NULL || locale[0] == '\0')
		locale = getenv("LANG");

	for (size_t i = 0; i < files.size(); i++) {
		DesktopEntry desktopEntry;
		if (desktopEntry.SetTo(files[i].path.String()) != B_OK)
			continue;
		desktopEntry.SetID(files[i].id.String());

		// Hidden=true deletes the entry, also those of lower directories
		// with the same ID, which collect_files() already left out.
		BString program;
		if (!desktopEntry.IsApplication() || desktopEntry.IsHidden()
			|| !desktopEntry.IsTryExecInstalled()
			|| desktopEntry.FindProgram(program) != B_OK) {
			continue;
		}

		BString signature = desktopEntry.Signature();
		BString name = desktopEntry.Name();
		if (signature.IsEmpty() || name.IsEmpty())
			continue;

		BMessage entry;
		entry.AddString("signature", signature);
		entry.AddString("path", files[i].path);
		entry.AddString("name", truncated(name));
		BString comment = desktopEntry.Comment();
		if (comment.IsEmpty())
			comment = desktopEntry.GenericName();
		if (!comment.IsEmpty())
			entry.AddString("comment", truncated(comment));

		BStringList types = desktopEntry.MimeTypes();
		for (int32 j = 0; j < types.CountStrings(); j++) {
			if (types.StringAt(j).Length() < B_MIME_TYPE_LENGTH
				&& BMimeType::IsValid(types.StringAt(j).String())) {
				entry.AddString("types", types.StringAt(j));
			}
		}

		BString iconPath;
		BString iconStamp;
		BString icon = desktopEntry.Icon();
		if (!icon.IsEmpty()
			&& DesktopEntry::FindIconFile(icon.String(), iconPath) == B_OK) {
			iconStamp = modification_stamp(iconPath.String());
			if (iconPath.EndsWith(".svg") || iconPath.EndsWith(".svgz")) {
				// rendered from the file, at any size
				entry.AddString("icon:vector", file_url(iconPath.String()));
			} else {
				status_t error = add_bitmap_icons(iconPath.String(), entry);
				if (error != B_OK) {
					entry.RemoveName("icon:large");
					entry.RemoveName("icon:mini");
					// no palette yet: the next scan tries again
					if (error == B_NO_INIT)
						result.SetBool("retry", true);
					iconPath.Truncate(0);
				}
			}
		}

		BString stamp(kStampVersion);
		stamp << '|' << files[i].path << '|'
			<< modification_stamp(files[i].path.String()) << '|' << iconPath
			<< '|' << iconStamp << '|' << (locale != NULL ? locale : "");
		entry.AddString("stamp", stamp);

		result.AddMessage("entry", &entry);
	}
}


void
DesktopEntryManager::_Apply(const BMessage& result)
{
	std::set<BString> current;
	BMessage entry;
	for (int32 i = 0; result.FindMessage("entry", i, &entry) == B_OK; i++) {
		current.insert(entry.GetString("signature", ""));
		_ApplyEntry(entry);
	}

	// the types of entries that are gone
	BMessage installed;
	if (fDatabase->GetInstalledTypes("application", &installed) != B_OK)
		return;
	size_t prefixLength = strlen(DesktopEntry::kSignaturePrefix);
	const char* type;
	for (int32 i = 0; installed.FindString("types", i, &type) == B_OK; i++) {
		if (strncasecmp(type, DesktopEntry::kSignaturePrefix, prefixLength)
				!= 0) {
			continue;
		}
		BString signature(type);
		signature.ToLower();
		if (current.find(signature) != current.end())
			continue;
		status_t error = fDatabase->Delete(signature.String());
		if (error != B_OK) {
			ERROR("DesktopEntryManager: deleting %s: %s\n",
				signature.String(), strerror(error));
		}
	}
}


void
DesktopEntryManager::_ApplyEntry(const BMessage& entry)
{
	const char* signature = entry.GetString("signature", NULL);
	const char* stamp = entry.GetString("stamp", NULL);
	const char* path = entry.GetString("path", NULL);
	if (signature == NULL || stamp == NULL || path == NULL)
		return;

	BPrivate::Storage::Mime::DatabaseLocation* location
		= fDatabase->Location();
	BString oldStamp;
	if (location->IsInstalled(signature)
		&& location->ReadStringAttribute(signature, kStampAttribute, oldStamp)
			== B_OK
		&& oldStamp == stamp) {
		return;
	}

	status_t error = B_OK;
	if (!location->IsInstalled(signature))
		error = fDatabase->Install(signature);
	if (error != B_OK) {
		ERROR("DesktopEntryManager: installing %s: %s\n", signature,
			strerror(error));
		return;
	}

	fDatabase->SetShortDescription(signature, entry.GetString("name", ""));
	const char* comment = entry.GetString("comment", NULL);
	if (comment != NULL)
		fDatabase->SetLongDescription(signature, comment);
	else
		fDatabase->DeleteLongDescription(signature);

	entry_ref ref;
	if (get_ref_for_path(path, &ref) == B_OK)
		fDatabase->SetAppHint(signature, &ref);

	BMessage types;
	const char* fileType;
	for (int32 i = 0; entry.FindString("types", i, &fileType) == B_OK; i++)
		types.AddString("types", fileType);
	if (types.IsEmpty())
		fDatabase->DeleteSupportedTypes(signature, true);
	else
		fDatabase->SetSupportedTypes(signature, &types, true);

	const char* vectorIcon = entry.GetString("icon:vector", NULL);
	const void* large = NULL;
	const void* mini = NULL;
	ssize_t largeSize = 0;
	ssize_t miniSize = 0;
	entry.FindData("icon:large", B_RAW_TYPE, &large, &largeSize);
	entry.FindData("icon:mini", B_RAW_TYPE, &mini, &miniSize);

	if (vectorIcon != NULL)
		fDatabase->SetIcon(signature, vectorIcon, strlen(vectorIcon));
	else
		fDatabase->DeleteIcon(signature);
	if (large != NULL && mini != NULL) {
		fDatabase->SetIcon(signature, large, largeSize, B_LARGE_ICON);
		fDatabase->SetIcon(signature, mini, miniSize, B_MINI_ICON);
	} else {
		fDatabase->DeleteIcon(signature, B_LARGE_ICON);
		fDatabase->DeleteIcon(signature, B_MINI_ICON);
	}

	bool didCreate = false;
	location->WriteAttribute(signature, kStampAttribute, stamp,
		strlen(stamp) + 1, B_STRING_TYPE, &didCreate);
}


void
DesktopEntryManager::_Watch(const BMessage& result)
{
	std::vector<node_ref> previous(fWatched);
	stop_watching(this);
	fWatched.clear();

	const char* directory;
	for (int32 i = 0; result.FindString("directory", i, &directory) == B_OK;
			i++) {
		BEntry entry(directory);
		node_ref nodeRef;
		if (entry.GetNodeRef(&nodeRef) != B_OK)
			continue;
		if (watch_node(&nodeRef, B_WATCH_DIRECTORY, this) == B_OK)
			fWatched.push_back(nodeRef);
	}

	// A directory watched from now on (one that appeared): entries made
	// between the scan and the watch would be missed, so it is read again.
	for (size_t i = 0; i < fWatched.size(); i++) {
		bool known = false;
		for (size_t j = 0; j < previous.size() && !known; j++)
			known = previous[j] == fWatched[i];
		if (!known && !previous.empty()) {
			_ScheduleScan(kRescanDelay);
			break;
		}
	}

	// A directory that does not exist yet ($XDG_DATA_HOME/applications,
	// flatpak's exports): its nearest existing parent tells when the next
	// component appears.
	fParents.clear();
	fParentChildNames.clear();
	BStringList directories = DesktopEntry::ApplicationDirectories();
	for (int32 i = 0; i < directories.CountStrings(); i++) {
		BString path(directories.StringAt(i));
		struct stat st;
		if (stat(path.String(), &st) == 0)
			continue;
		while (path.Length() > 1) {
			int32 slash = path.FindLast('/');
			if (slash < 0)
				break;
			BString child;
			path.CopyInto(child, slash + 1, path.Length() - slash - 1);
			path.Truncate(slash > 0 ? slash : 1);
			if (stat(path.String(), &st) != 0 || !S_ISDIR(st.st_mode))
				continue;

			// libroot's device IDs, not stat()'s
			node_ref nodeRef;
			if (BEntry(path.String()).GetNodeRef(&nodeRef) != B_OK)
				break;
			bool watched = false;
			for (size_t j = 0; j < fWatched.size(); j++)
				watched |= fWatched[j] == nodeRef;
			for (size_t j = 0; j < fParents.size(); j++)
				watched |= fParents[j] == nodeRef;
			if (!watched
				&& watch_node(&nodeRef, B_WATCH_DIRECTORY, this) == B_OK) {
				fParents.push_back(nodeRef);
				fParentChildNames.push_back(child);
			}
			break;
		}
	}
}


/*!	Changes in an applications directory are; in a parent watched for a
	directory to appear only those of that directory's name.
*/
bool
DesktopEntryManager::_IsRelevant(const BMessage* message) const
{
	int32 device;
	if (message->FindInt32("device", &device) != B_OK)
		return true;

	const char* name = message->GetString("name", NULL);
	static const char* kDirectoryFields[] = {
		"directory", "from directory", "to directory"
	};
	bool parentOnly = false;
	for (size_t field = 0; field < 3; field++) {
		int64 directory;
		if (message->FindInt64(kDirectoryFields[field], &directory) != B_OK)
			continue;
		node_ref nodeRef(device, directory);
		for (size_t i = 0; i < fWatched.size(); i++) {
			if (fWatched[i] == nodeRef)
				return true;
		}
		for (size_t i = 0; i < fParents.size(); i++) {
			if (fParents[i] != nodeRef)
				continue;
			if (name != NULL && fParentChildNames[i] == name)
				return true;
			parentOnly = true;
		}
	}
	return !parentOnly;
}
