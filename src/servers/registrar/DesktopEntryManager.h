/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DESKTOP_ENTRY_MANAGER_H
#define DESKTOP_ENTRY_MANAGER_H


#include <vector>

#include <Handler.h>
#include <Node.h>
#include <OS.h>
#include <String.h>


class BMessageRunner;

namespace BPrivate {
namespace Storage {
namespace Mime {
	class Database;
}
}
}


/*!	Keeps one application signature in the MIME database for each
	freedesktop.org application entry (.desktop file) of the session:
	application/x-vnd.xdg-<desktop file ID>, with the entry's name, comment,
	file types (supporting apps), icon and the .desktop file as app hint, so
	that BRoster can launch it and Tracker, Deskbar and FileTypes treat it
	like any other application.

	The entries are read on a thread of their own; the changes are applied
	in the MIME manager's looper, which owns the database. Types whose
	entries are unchanged are not touched; types of entries that are gone
	are deleted. The applications directories are node monitored.
*/
class DesktopEntryManager : public BHandler {
public:
								DesktopEntryManager(
									BPrivate::Storage::Mime::Database*
										database);
	virtual						~DesktopEntryManager();

	// Called once the handler is in the MIME manager's looper.
			void				Start();

	virtual	void				MessageReceived(BMessage* message);

private:
	static	status_t			_ScanThreadEntry(void* data);
			void				_Scan(BMessage& result);
			void				_StartScan();
			void				_ScheduleScan(bigtime_t delay);
			void				_Apply(const BMessage& result);
			void				_ApplyEntry(const BMessage& entry);
			void				_Watch(const BMessage& result);
			bool				_IsRelevant(const BMessage* message) const;

private:
			BPrivate::Storage::Mime::Database* fDatabase;
			thread_id			fScanThread;
			bool				fRescan;
			int32				fIconRetries;
			BMessageRunner*		fScanRunner;
			std::vector<node_ref> fWatched;
			// parents of applications directories that do not exist yet,
			// with the name of the child they wait for
			std::vector<node_ref> fParents;
			std::vector<BString> fParentChildNames;
};


#endif	// DESKTOP_ENTRY_MANAGER_H
