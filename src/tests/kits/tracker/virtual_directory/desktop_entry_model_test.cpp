/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// Tracker's Model of a freedesktop.org desktop entry: named by Name=, typed
// without a type attribute, a drop target for the files its Exec line and
// MimeType= take.


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <Entry.h>
#include <File.h>
#include <NodeInfo.h>
#include <String.h>

#include <DesktopEntry.h>

#include "IconCache.h"
#include "Model.h"


using namespace BPrivate;


static int sFailures = 0;

#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
				__LINE__, #condition); \
			sFailures++; \
		} \
	} while (false)


static BString sRoot;


static BString
make_file(const char* name, const char* text, const char* type = NULL)
{
	BString path(sRoot);
	path << '/' << name;
	FILE* file = fopen(path.String(), "w");
	if (file != NULL) {
		fputs(text, file);
		fclose(file);
	}
	if (type != NULL) {
		BFile node(path.String(), B_READ_WRITE);
		BNodeInfo(&node).SetType(type);
	}
	return path;
}


int
main()
{
	const char* home = getenv("HOME");
	if (home == NULL)
		return 1;
	// attributes are needed: not /tmp
	sRoot = home;
	sRoot << "/desktop_entry_model_test.XXXXXX";
	char* root = mkdtemp(sRoot.LockBuffer(sRoot.Length()));
	sRoot.UnlockBuffer();
	if (root == NULL) {
		perror("mkdtemp");
		return 1;
	}
	setenv("LANG", "C", 1);
	// Models tell the icon cache when they go, as in Tracker
	IconCache::sIconCache = new IconCache();

	BString viewer = make_file("org.example.Viewer.desktop",
		"[Desktop Entry]\nType=Application\nName=Image Viewer\n"
		"Exec=sh -c true %F\nMimeType=image/png;text/*;\n");
	BString any = make_file("any.desktop",
		"[Desktop Entry]\nType=Application\nName=Any\nExec=sh -c true %u\n");
	BString noFiles = make_file("nofiles.desktop",
		"[Desktop Entry]\nType=Application\nName=No Files\n"
		"Exec=sh -c true\nMimeType=image/png;\n");
	BString link = make_file("link.desktop",
		"[Desktop Entry]\nType=Link\nName=Link\nURL=https://example.com\n");
	BString png = make_file("picture.png", "png", "image/png");
	BString text = make_file("notes.txt", "text", "text/plain");
	BString audio = make_file("sound.ogg", "ogg", "audio/ogg");

	BEntry viewerEntry(viewer.String());
	Model viewerModel(&viewerEntry, true);
	CHECK(viewerModel.InitCheck() == B_OK);
	CHECK(viewerModel.IsDesktopEntry());
	CHECK(strcmp(viewerModel.MimeType(), DesktopEntry::kMimeType) == 0);
	CHECK(strcmp(viewerModel.Name(), "Image Viewer") == 0);

	BEntry pngEntry(png.String()), textEntry(text.String()),
		audioEntry(audio.String());
	Model pngModel(&pngEntry, true), textModel(&textEntry, true),
		audioModel(&audioEntry, true);

	CHECK(viewerModel.IsDropTarget(&pngModel, true));
	CHECK(viewerModel.IsDropTarget(&textModel, true));
		// text/* is the supertype text
	CHECK(!viewerModel.IsDropTarget(&audioModel, true));

	BEntry anyEntry(any.String());
	Model anyModel(&anyEntry, true);
	CHECK(anyModel.IsDropTarget(&audioModel, true));
		// takes files, names no types: any file

	BEntry noFilesEntry(noFiles.String());
	Model noFilesModel(&noFilesEntry, true);
	CHECK(!noFilesModel.IsDropTarget(&pngModel, true));
		// no field code: no drops

	BEntry linkEntry(link.String());
	Model linkModel(&linkEntry, true);
	CHECK(!linkModel.IsDropTarget(&pngModel, true));
	CHECK(strcmp(linkModel.Name(), "link.desktop") == 0);

	BString command("rm -rf '");
	command << sRoot << "'";
	system(command.String());

	if (sFailures != 0) {
		fprintf(stderr, "desktop_entry_model_test: %d failure(s)\n",
			sFailures);
		return 1;
	}
	printf("desktop_entry_model_test: all passed\n");
	return 0;
}
