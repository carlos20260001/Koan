/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// A virtual directory definition with "mount Applications <dir>...": the
// subdirectory lists its own entries and the mounted applications
// directories' entries meant for menus, as Deskbar's Applications menu does.


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <set>
#include <string>

#include <Entry.h>
#include <File.h>
#include <NodeInfo.h>
#include <String.h>

#include "Model.h"
#include "VirtualDirectoryEntryList.h"


using namespace BPrivate;


// Tracker's kVirtualDirectoryMimeType; headers/private/storage has a
// MimeTypes.h of its own that shadows Tracker's
static const char* kVirtualDirectoryType
	= "application/x-vnd.vos-virtual-directory";


static int sFailures = 0;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
				__LINE__, #condition); \
			sFailures++; \
		} \
	} while (false)


static bool
write_file(const BString& path, const char* text)
{
	FILE* file = fopen(path.String(), "w");
	if (file == NULL)
		return false;
	bool ok = fputs(text, file) >= 0;
	return fclose(file) == 0 && ok;
}


static std::set<std::string>
list(Model* model, entry_ref* _applications = NULL)
{
	std::set<std::string> names;
	VirtualDirectoryEntryList entries(model);
	if (entries.InitCheck() != B_OK)
		return names;
	entry_ref ref;
	while (entries.GetNextRef(&ref) == B_OK) {
		names.insert(ref.name);
		if (_applications != NULL && strcmp(ref.name, "Applications") == 0)
			*_applications = ref;
	}
	return names;
}


int
main()
{
	const char* home = getenv("HOME");
	if (home == NULL) {
		fprintf(stderr, "no HOME\n");
		return 1;
	}
	// attributes are needed (the definition's type): not /tmp
	BString root(home);
	root << "/virtual_directory_mount_test.XXXXXX";
	char* rootPath = mkdtemp(root.LockBuffer(root.Length()));
	root.UnlockBuffer();
	if (rootPath == NULL) {
		perror("mkdtemp");
		return 1;
	}

	BString menu(root), menuApps(root), xdgUser(root), xdgSystem(root);
	menu << "/menu";
	menuApps << "/menu/Applications";
	xdgUser << "/user-applications";
	xdgSystem << "/system-applications";
	CHECK(mkdir(menu.String(), 0755) == 0);
	CHECK(mkdir(menuApps.String(), 0755) == 0);
	CHECK(mkdir(xdgUser.String(), 0755) == 0);
	CHECK(mkdir(xdgSystem.String(), 0755) == 0);
	CHECK(mkdir((BString(xdgSystem) << "/subdir").String(), 0755) == 0);

	// the applications directories are the ones DesktopEntry knows
	setenv("XDG_DATA_HOME", "/nonexistent-data-home", 1);
	BString dataDirs;
	dataDirs << root << "/user-data:" << root << "/system-data";
	setenv("XDG_DATA_DIRS", dataDirs.String(), 1);
	setenv("XDG_CURRENT_DESKTOP", "vos", 1);
	BString userData(root), systemData(root);
	userData << "/user-data";
	systemData << "/system-data";
	CHECK(mkdir(userData.String(), 0755) == 0);
	CHECK(mkdir(systemData.String(), 0755) == 0);
	CHECK(rename(xdgUser.String(), (BString(userData) << "/applications")
		.String()) == 0);
	CHECK(rename(xdgSystem.String(), (BString(systemData) << "/applications")
		.String()) == 0);
	xdgUser = BString(userData) << "/applications";
	xdgSystem = BString(systemData) << "/applications";

	const char* shown = "[Desktop Entry]\nType=Application\nName=Shown\n"
		"Exec=sh\n";
	CHECK(write_file(BString(menuApps) << "/Native", "native"));
	CHECK(write_file(BString(xdgSystem) << "/shown.desktop", shown));
	CHECK(write_file(BString(xdgSystem) << "/nodisplay.desktop",
		"[Desktop Entry]\nType=Application\nName=N\nExec=sh\n"
		"NoDisplay=true\n"));
	CHECK(write_file(BString(xdgSystem) << "/other-desktop.desktop",
		"[Desktop Entry]\nType=Application\nName=O\nExec=sh\n"
		"OnlyShowIn=GNOME;\n"));
	CHECK(write_file(BString(xdgSystem) << "/masked.desktop", shown));
	CHECK(write_file(BString(xdgSystem) << "/mimeinfo.cache", "x"));
	// the user's Hidden=true masks the system entry of the same ID
	CHECK(write_file(BString(xdgUser) << "/masked.desktop",
		"[Desktop Entry]\nType=Application\nName=M\nExec=sh\nHidden=true\n"));
	CHECK(write_file(BString(xdgUser) << "/user.desktop", shown));

	BString definition(root);
	definition << "/menu_entries";
	BString content;
	content << "directory \"" << menu << "\"\n"
		<< "mount \"Applications\" \"" << xdgUser << "\" \"" << xdgSystem
		<< "\"\n";
	CHECK(write_file(definition, content.String()));
	BFile file(definition.String(), B_READ_WRITE);
	CHECK(BNodeInfo(&file).SetType(kVirtualDirectoryType) == B_OK);
	file.Unset();

	BEntry entry(definition.String());
	Model rootModel(&entry, true);
	CHECK(rootModel.InitCheck() == B_OK);
	CHECK(rootModel.IsVirtualDirectory());

	entry_ref applicationsRef;
	std::set<std::string> top = list(&rootModel, &applicationsRef);
	CHECK(top.count("Applications") == 1);
	CHECK(top.size() == 1);

	Model applications(&applicationsRef, true);
	CHECK(applications.InitCheck() == B_OK);
	std::set<std::string> names = list(&applications);
	for (std::set<std::string>::iterator it = names.begin();
			it != names.end(); it++) {
		printf("Applications: %s\n", it->c_str());
	}
	CHECK(names.count("Native") == 1);
	CHECK(names.count("shown.desktop") == 1);
	CHECK(names.count("user.desktop") == 1);
	CHECK(names.count("nodisplay.desktop") == 0);
	CHECK(names.count("other-desktop.desktop") == 0);
	CHECK(names.count("masked.desktop") == 0);
	CHECK(names.count("mimeinfo.cache") == 0);
	CHECK(names.count("subdir") == 0);
	CHECK(names.size() == 3);

	BString command("rm -rf '");
	command << root << "'";
	system(command.String());

	if (sFailures != 0) {
		fprintf(stderr, "virtual_directory_mount_test: %d failure(s)\n",
			sFailures);
		return 1;
	}
	printf("virtual_directory_mount_test: all passed\n");
	return 0;
}
