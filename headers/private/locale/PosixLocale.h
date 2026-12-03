/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _POSIX_LOCALE_H
#define _POSIX_LOCALE_H


#include <StringList.h>


namespace BPrivate {


// The POSIX locale environment of the Locale preferences, for Linux programs:
// "LANG=<conventions>.UTF-8" (number, date, sorting... formats; also as
// LC_CTYPE, LC_NUMERIC, LC_TIME, LC_COLLATE and LC_MONETARY),
// "LC_MESSAGES=<first language>.UTF-8" and "LANGUAGE=<languages>" (gettext's
// list, most preferred first). Only locales installed on the system are named;
// a language without one is left out of LC_MESSAGES but stays in LANGUAGE.
// Read from the settings file on every call, so a change in the preferences
// reaches the next program started. B_ENTRY_NOT_FOUND without settings.
status_t			get_posix_locale_environment(BStringList& _entries);

// Whether an environment entry ("NAME=value") is one the above replaces:
// LANG, LANGUAGE and every LC_ variable (LC_ALL included).
bool				is_posix_locale_variable(const char* entry);


}	// namespace BPrivate


#endif	// _POSIX_LOCALE_H
