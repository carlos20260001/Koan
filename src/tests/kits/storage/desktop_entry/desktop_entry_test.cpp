/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

// BPrivate::DesktopEntry: parsing, localized keys, lists, Exec quoting and
// field codes, desktop file IDs and signatures, visibility rules, and the
// lookups in the applications directories.


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <DesktopEntry.h>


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
set_data(DesktopEntry& entry, const char* data, const char* path = NULL)
{
	return entry.SetToData(data, strlen(data), path) == B_OK;
}


static bool
write_file(const BString& path, const char* text)
{
	FILE* file = fopen(path.String(), "w");
	if (file == NULL)
		return false;
	bool ok = fputs(text, file) >= 0;
	return fclose(file) == 0 && ok;
}


static BString
join(const BStringList& list)
{
	BString result;
	for (int32 i = 0; i < list.CountStrings(); i++) {
		if (i > 0)
			result << '|';
		result << list.StringAt(i);
	}
	return result;
}


static void
test_parse()
{
	DesktopEntry entry;
	CHECK(set_data(entry,
		"# comment\n"
		"[Desktop Entry]\r\n"
		"Type=Application\n"
		"Name = Text Editor\n"
		"Name[de]=Texteditor\n"
		"Name[de_CH]=Texteditor (CH)\n"
		"Name[sr@latin]=Uređivač\n"
		"Comment=Edit\\stext\\nfiles\n"
		"Icon=org.example.Editor\n"
		"MimeType=text/plain;text/x-c\\;weird;;\n"
		"Categories=Utility;TextEditor;\n"
		"Terminal=false\n"
		"NoDisplay=true\n"
		"SingleMainWindow=true\n"
		"Name=Duplicate\n"
		"Actions=new-window;missing;\n"
		"\n"
		"[Desktop Action new-window]\n"
		"Name=New Window\n"
		"Exec=editor --new-window\n"));
	CHECK(entry.IsApplication());
	CHECK(entry.Type() == "Application");
	CHECK(entry.Comment() == "Edit text\nfiles");
	CHECK(entry.Icon() == "org.example.Editor");
	CHECK(join(entry.MimeTypes()) == "text/plain|text/x-c;weird");
	CHECK(join(entry.Categories()) == "Utility|TextEditor");
	CHECK(!entry.Terminal());
	CHECK(entry.NoDisplay());
	CHECK(entry.SingleMainWindow());
	CHECK(!entry.IsHidden());
	// the first of duplicate keys counts
	setenv("LANG", "C", 1);
	unsetenv("LC_ALL");
	unsetenv("LC_MESSAGES");
	CHECK(entry.Name() == "Text Editor");
	CHECK(join(entry.Actions()) == "new-window");
	CHECK(entry.ActionName("new-window") == "New Window");

	setenv("LANG", "de_CH.UTF-8", 1);
	CHECK(entry.Name() == "Texteditor (CH)");
	setenv("LANG", "de_AT.UTF-8", 1);
	CHECK(entry.Name() == "Texteditor");
	setenv("LANG", "sr_RS.UTF-8@latin", 1);
	CHECK(entry.Name() == "Uređivač");
	setenv("LC_MESSAGES", "de_DE.UTF-8", 1);
	CHECK(entry.Name() == "Texteditor");
	setenv("LC_ALL", "fr_FR.UTF-8", 1);
	CHECK(entry.Name() == "Text Editor");
	unsetenv("LC_ALL");
	unsetenv("LC_MESSAGES");
	setenv("LANG", "C", 1);

	// no main group, no entry
	DesktopEntry other;
	CHECK(!set_data(other, "[Something]\nType=Application\n"));
	CHECK(set_data(other, "[Desktop Entry]\nType=Link\nName=x\n"));
	CHECK(!other.IsApplication());
}


static void
test_exec()
{
	BStringList arguments;
	CHECK(DesktopEntry::SplitExec(
		"\"/opt/My App/run\" --title \"a \\\"b\\\" \\$c \\\\d\" %F",
		arguments) == B_OK);
	CHECK(join(arguments) == "/opt/My App/run|--title|a \"b\" $c \\d|%F");
	CHECK(DesktopEntry::SplitExec("app \"unterminated", arguments) != B_OK);
	// single quotes, as GLib and KDE take them
	CHECK(DesktopEntry::SplitExec(
		"sh -c 'fortune && echo \"$x\"' x'y z'", arguments) == B_OK);
	CHECK(join(arguments) == "sh|-c|fortune && echo \"$x\"|xy z");
	CHECK(DesktopEntry::SplitExec("sh -c 'open", arguments) != B_OK);

	DesktopEntry entry;
	CHECK(set_data(entry,
		"[Desktop Entry]\nType=Application\nName=Viewer\nIcon=viewer\n"
		"Exec=viewer %i --name=%c --entry %k %U --percent=100%% %d\n",
		"/tmp/viewer.desktop"));
	CHECK(entry.AcceptsFiles());
	CHECK(entry.AcceptsMultipleFiles());

	BStringList files;
	files.Add("/home/a b/one.png");
	files.Add("/tmp/two.png");
	std::vector<BStringList> lines;
	CHECK(entry.BuildCommandLines(files, lines) == B_OK);
	CHECK(lines.size() == 1);
	if (lines.size() == 1) {
		CHECK(join(lines[0]) == "viewer|--icon|viewer|--name=Viewer|--entry|"
			"/tmp/viewer.desktop|/home/a b/one.png|/tmp/two.png|"
			"--percent=100%");
	}

	// one file per launch with %f
	DesktopEntry single;
	CHECK(set_data(single,
		"[Desktop Entry]\nType=Application\nName=S\nExec=single --open=%f\n"));
	CHECK(single.AcceptsFiles());
	CHECK(!single.AcceptsMultipleFiles());
	CHECK(single.BuildCommandLines(files, lines) == B_OK);
	CHECK(lines.size() == 2);
	if (lines.size() == 2) {
		CHECK(join(lines[0]) == "single|--open=/home/a b/one.png");
		CHECK(join(lines[1]) == "single|--open=/tmp/two.png");
	}

	// no files: field codes go away; an argument that was only a field code
	// is dropped, one with more keeps the rest (as GLib does)
	CHECK(single.BuildCommandLines(BStringList(), lines) == B_OK);
	CHECK(lines.size() == 1 && join(lines[0]) == "single|--open=");

	// no field codes: files are not passed
	DesktopEntry plain;
	CHECK(set_data(plain,
		"[Desktop Entry]\nType=Application\nName=P\nExec=plain -x\n"));
	CHECK(!plain.AcceptsFiles());
	CHECK(plain.BuildCommandLines(files, lines) == B_OK);
	CHECK(lines.size() == 1 && join(lines[0]) == "plain|-x");

	// actions
	DesktopEntry actions;
	CHECK(set_data(actions,
		"[Desktop Entry]\nType=Application\nName=A\nExec=a\nActions=n;\n"
		"[Desktop Action n]\nName=N\nExec=a --new %u\n"));
	CHECK(actions.BuildCommandLines(BStringList(), lines, "n") == B_OK);
	CHECK(lines.size() == 1 && join(lines[0]) == "a|--new");

	// the program in PATH
	BString program;
	DesktopEntry shell;
	CHECK(set_data(shell,
		"[Desktop Entry]\nType=Application\nName=Sh\nExec=sh -c true\n"));
	CHECK(shell.FindProgram(program) == B_OK);
	CHECK(program.EndsWith("/sh"));
	DesktopEntry missing;
	CHECK(set_data(missing, "[Desktop Entry]\nType=Application\nName=M\n"
		"Exec=no-such-program-here\n"));
	CHECK(missing.FindProgram(program) != B_OK);
}


static void
test_visibility()
{
	setenv("XDG_CURRENT_DESKTOP", "vos", 1);
	DesktopEntry entry;
	CHECK(set_data(entry,
		"[Desktop Entry]\nType=Application\nName=V\nExec=sh\n"));
	CHECK(entry.ShouldShow());

	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nOnlyShowIn=GNOME;KDE;\n"));
	CHECK(!entry.ShouldShow());
	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nOnlyShowIn=GNOME;vos;\n"));
	CHECK(entry.ShouldShow());
	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nNotShowIn=vos;\n"));
	CHECK(!entry.ShouldShow());
	setenv("XDG_CURRENT_DESKTOP", "X-Other:vos", 1);
	CHECK(!entry.ShouldShow());
	setenv("XDG_CURRENT_DESKTOP", "vos", 1);

	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nHidden=true\n"));
	CHECK(!entry.ShouldShow());
	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nNoDisplay=true\n"));
	CHECK(!entry.ShouldShow());
	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nTryExec=no-such-program-here\n"));
	CHECK(!entry.ShouldShow());
	CHECK(set_data(entry, "[Desktop Entry]\nType=Application\nName=V\n"
		"Exec=sh\nTryExec=sh\n"));
	CHECK(entry.ShouldShow());
}


static void
test_directories(const char* root)
{
	BString dataHome(root);
	dataHome << "/home";
	BString dataDir(root);
	dataDir << "/share";
	setenv("XDG_DATA_HOME", dataHome.String(), 1);
	setenv("XDG_DATA_DIRS", (BString(dataDir) << ":relative/ignored")
		.String(), 1);

	BStringList directories = DesktopEntry::ApplicationDirectories();
	CHECK(directories.CountStrings() >= 2);
	CHECK(directories.StringAt(0) == BString(dataHome) << "/applications");
	CHECK(directories.StringAt(1) == BString(dataDir) << "/applications");
	CHECK(!directories.HasString("relative/ignored/applications"));

	BString applications(dataDir);
	applications << "/applications";
	BString kde(applications);
	kde << "/kde";
	CHECK(mkdir(dataHome.String(), 0755) == 0);
	CHECK(mkdir((BString(dataHome) << "/applications").String(), 0755) == 0);
	CHECK(mkdir(dataDir.String(), 0755) == 0);
	CHECK(mkdir(applications.String(), 0755) == 0);
	CHECK(mkdir(kde.String(), 0755) == 0);

	const char* systemEntry = "[Desktop Entry]\nType=Application\n"
		"Name=System\nExec=sh\n";
	const char* userEntry = "[Desktop Entry]\nType=Application\n"
		"Name=User\nExec=sh\n";
	BString systemPath(applications);
	systemPath << "/org.example.App.desktop";
	BString userPath(dataHome);
	userPath << "/applications/org.example.App.desktop";
	BString kdePath(kde);
	kdePath << "/konsole.desktop";
	CHECK(write_file(systemPath, systemEntry));
	CHECK(write_file(userPath, userEntry));
	CHECK(write_file(kdePath, systemEntry));

	CHECK(DesktopEntry::IDForPath(kdePath.String()) == "kde-konsole.desktop");
	CHECK(DesktopEntry::IDForPath("/elsewhere/foo.desktop") == "foo.desktop");

	// the user's directory takes precedence
	DesktopEntry entry;
	CHECK(DesktopEntry::FindByID("org.example.App.desktop", entry) == B_OK);
	CHECK(entry.Name() == "User");
	CHECK(entry.ID() == "org.example.App.desktop");
	CHECK(entry.Signature() == "application/x-vnd.xdg-org.example.app");

	// a '-' in an ID can stand for a subdirectory
	CHECK(DesktopEntry::FindByID("kde-konsole.desktop", entry) == B_OK);
	CHECK(entry.Path() == kdePath);
	CHECK(DesktopEntry::FindByID("../x.desktop", entry) != B_OK);

	CHECK(DesktopEntry::SignatureForID("Weird Name (1).desktop")
		== "application/x-vnd.xdg-weird-name--1-");
	CHECK(DesktopEntry::IsDesktopEntryFile("a.desktop"));
	CHECK(!DesktopEntry::IsDesktopEntryFile(".desktop"));
	CHECK(!DesktopEntry::IsDesktopEntryFile("a.desktop~"));

	unlink(systemPath.String());
	unlink(userPath.String());
	unlink(kdePath.String());
	rmdir(kde.String());
	rmdir(applications.String());
	rmdir((BString(dataHome) << "/applications").String());
	rmdir(dataHome.String());
	rmdir(dataDir.String());
}


static void
test_icons(const char* root)
{
	BString icons(root);
	icons << "/icons";
	setenv("XDG_DATA_DIRS", root, 1);
	setenv("XDG_DATA_HOME", (BString(root) << "/nohome").String(), 1);
	setenv("HOME", (BString(root) << "/nohome").String(), 1);

	BString png48(icons);
	png48 << "/hicolor/48x48/apps";
	BString png256(icons);
	png256 << "/hicolor/256x256/apps";
	BString scalable(icons);
	scalable << "/hicolor/scalable/apps";
	BString breeze(icons);
	breeze << "/breeze/apps/48";
	const char* directories[] = {
		"/icons", "/icons/hicolor", "/icons/hicolor/48x48",
		"/icons/hicolor/48x48/apps", "/icons/hicolor/256x256",
		"/icons/hicolor/256x256/apps", "/icons/hicolor/scalable",
		"/icons/hicolor/scalable/apps", "/icons/breeze", "/icons/breeze/apps",
		"/icons/breeze/apps/48"
	};
	for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); i++)
		CHECK(mkdir((BString(root) << directories[i]).String(), 0755) == 0);

	BString pngSmall(png48);
	pngSmall << "/bitmap.png";
	BString pngLarge(png256);
	pngLarge << "/bitmap.png";
	BString svg(scalable);
	svg << "/both.svg";
	BString bothPng(png48);
	bothPng << "/both.png";
	BString themed(breeze);
	themed << "/themed.svg";
	BString zipped(scalable);
	zipped << "/zipped.svgz";
	CHECK(write_file(pngSmall, "png"));
	CHECK(write_file(pngLarge, "png"));
	CHECK(write_file(svg, "<svg/>"));
	CHECK(write_file(bothPng, "png"));
	CHECK(write_file(themed, "<svg/>"));
	CHECK(write_file(zipped, "gz"));

	BString path;
	CHECK(DesktopEntry::FindIconFile("both", path) == B_OK);
	CHECK(path == svg);
	CHECK(DesktopEntry::FindIconFile("bitmap", path) == B_OK);
	CHECK(path == pngLarge);
	CHECK(DesktopEntry::FindIconFile("bitmap.png", path) == B_OK);
	CHECK(path == pngLarge);
	CHECK(DesktopEntry::FindIconFile("themed", path) == B_OK);
	CHECK(path == themed);
	CHECK(DesktopEntry::FindIconFile(svg.String(), path) == B_OK);
	CHECK(path == svg);
	CHECK(DesktopEntry::FindIconFile("zipped", path) == B_OK);
	CHECK(path == zipped);
	CHECK(DesktopEntry::FindIconFile("missing-icon-name", path) != B_OK);
	CHECK(DesktopEntry::FindIconFile("../escape", path) != B_OK);

	unlink(pngSmall.String());
	unlink(pngLarge.String());
	unlink(svg.String());
	unlink(bothPng.String());
	unlink(themed.String());
	unlink(zipped.String());
	for (int i = sizeof(directories) / sizeof(directories[0]) - 1; i >= 0; i--)
		rmdir((BString(root) << directories[i]).String());
}


int
main()
{
	char root[] = "/tmp/desktop_entry_test.XXXXXX";
	if (mkdtemp(root) == NULL) {
		perror("mkdtemp");
		return 1;
	}

	test_parse();
	test_exec();
	test_visibility();
	test_directories(root);
	test_icons(root);

	rmdir(root);

	if (sFailures != 0) {
		fprintf(stderr, "desktop_entry_test: %d failure(s)\n", sFailures);
		return 1;
	}
	printf("desktop_entry_test: all passed\n");
	return 0;
}
