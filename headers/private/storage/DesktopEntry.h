/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _DESKTOP_ENTRY_H
#define _DESKTOP_ENTRY_H


#include <vector>

#include <Entry.h>
#include <String.h>
#include <StringList.h>


namespace BPrivate {


/*!	A freedesktop.org desktop entry (Desktop Entry Specification 1.5):
	the .desktop files foreign programs install in the "applications"
	directories of the XDG data directories.

	Each application entry is an application of its own here: its signature
	is derived from its desktop file ID, the registrar installs that
	signature in the MIME database (name, icon, file types, app hint = the
	.desktop file) and BRoster launches the entry's Exec line.
*/
class DesktopEntry {
public:
	static	const char*			kMainGroup;		// "Desktop Entry"
	static	const char*			kMimeType;		// "application/x-desktop"
	static	const char*			kSignaturePrefix;
									// "application/x-vnd.xdg-"
	// In a BRoster::Launch() message list: run the [Desktop Action] named
	// by its "action" string instead of the entry's Exec line.
	static	const uint32		kLaunchActionMessage = 'xdgA';

								DesktopEntry();
								~DesktopEntry();

			status_t			SetTo(const char* path);
			status_t			SetTo(const entry_ref& ref);
			status_t			SetToData(const char* data, size_t size,
									const char* path = NULL);
			void				Unset();
			status_t			InitCheck() const	{ return fStatus; }

			const BString&		Path() const		{ return fPath; }
			// The desktop file ID: the path below an applications
			// directory with '/' replaced by '-', or the file name for an
			// entry outside of them.
			const BString&		ID() const			{ return fID; }
			void				SetID(const char* id);

	// Raw access; values have their escapes resolved.
			bool				HasGroup(const char* group) const;
			bool				GetString(const char* key, BString& value,
									const char* group = kMainGroup) const;
			// The value for the current locale (LC_ALL, LC_MESSAGES, LANG).
			BString				LocaleString(const char* key,
									const char* group = kMainGroup) const;
			bool				GetBool(const char* key, bool defaultValue,
									const char* group = kMainGroup) const;
			BStringList			GetStringList(const char* key,
									const char* group = kMainGroup) const;

	// The keys of the specification.
			BString				Type() const;
			bool				IsApplication() const;
			BString				Name() const;		// localized
			BString				GenericName() const;
			BString				Comment() const;
			BString				Icon() const;
			bool				IsHidden() const;
									// Hidden=true: the entry is deleted
			bool				NoDisplay() const;
			bool				Terminal() const;
			BString				WorkingDirectory() const;	// Path=
			BString				StartupWMClass() const;
			bool				SingleMainWindow() const;
			BStringList			MimeTypes() const;
			BStringList			Categories() const;
			BStringList			Actions() const;
			BString				ActionName(const char* action) const;

			// Whether TryExec names an installed program (true without
			// TryExec).
			bool				IsTryExecInstalled() const;
			// Whether the entry is to be shown in the session's menus:
			// an application, not hidden, not NoDisplay, shown in
			// XDG_CURRENT_DESKTOP, with its TryExec installed.
			bool				ShouldShow() const;

			// application/x-vnd.xdg-<desktop file ID without ".desktop">
			BString				Signature() const;

	// Exec
			bool				AcceptsFiles() const;	// %f %F %u %U
			bool				AcceptsMultipleFiles() const;	// %F %U

			// The command lines that open files: one, or one per file when
			// Exec takes a single file (%f, %u). argv[0] is the program as
			// Exec names it. action is an [Desktop Action] name or NULL.
			status_t			BuildCommandLines(const BStringList& files,
									std::vector<BStringList>& _commandLines,
									const char* action = NULL) const;

			// The program the Exec line runs, looked up in PATH.
			status_t			FindProgram(BString& _path,
									const char* action = NULL) const;

	// The applications directories, the one taking precedence first:
	// $XDG_DATA_HOME/applications, then $XDG_DATA_DIRS' and the flatpak
	// exports'.
	static	BStringList			ApplicationDirectories();

	static	BString				IDForPath(const char* path);
	static	BString				SignatureForID(const char* id);
	// Finds the entry the ID names in the applications directories.
	static	status_t			FindByID(const char* id,
									DesktopEntry& _entry);
	// The application entry of a running client's windows, by how well it
	// matches: StartupWMClass is the client's window class (an X client's
	// WM_CLASS class or instance, a Wayland client's app_id), then the
	// desktop file ID (or its last reverse-DNS component) is, then the
	// entry's Exec program is the client's executable. Of equally good
	// ones the first in XDG order; hidden and non-application entries are
	// skipped. B_ENTRY_NOT_FOUND when none matches.
	static	status_t			FindForClient(const char* instance,
									const char* className,
									const char* program,
									DesktopEntry& _entry);
	// Whether the file is a desktop entry by its name (".desktop").
	static	bool				IsDesktopEntryFile(const entry_ref& ref);
	static	bool				IsDesktopEntryFile(const char* path);

	// The file of an Icon= value: the path itself when absolute, else the
	// icon looked up in the icon themes (hicolor first, then the others) and
	// /usr/share/pixmaps. A scalable SVG wins over bitmaps; of the bitmaps,
	// the largest PNG.
	static	status_t			FindIconFile(const char* icon,
									BString& _path);

	// Looks an executable up in PATH (with a default PATH when unset).
	static	status_t			FindInPath(const char* name, BString& _path);

	// Splits an Exec value into arguments (quoting rules of the
	// specification); field codes are kept.
	static	status_t			SplitExec(const char* exec,
									BStringList& _arguments);

private:
			struct Group;

			const Group*		_FindGroup(const char* name) const;
			const BString*		_FindValue(const char* key,
									const char* group) const;
			status_t			_Parse(const char* data, size_t size);
			BString				_ExecLine(const char* action) const;

private:
			status_t			fStatus;
			BString				fPath;
			BString				fID;
			std::vector<Group*>	fGroups;
};


}	// namespace BPrivate


using BPrivate::DesktopEntry;


#endif	// _DESKTOP_ENTRY_H
