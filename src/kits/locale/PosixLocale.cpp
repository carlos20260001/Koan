/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <PosixLocale.h>

#include <ctype.h>
#include <locale.h>
#include <string.h>

#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Path.h>
#include <String.h>


namespace BPrivate {


namespace {


// A language's usual country, for languages the Locale preferences name
// without one. The catalogs shipped are those of these languages.
const struct {
	const char*	language;
	const char*	locale;
} kDefaultLocales[] = {
	{ "be", "be_BY" }, { "ca", "ca_ES" }, { "cs", "cs_CZ" },
	{ "da", "da_DK" }, { "de", "de_DE" }, { "el", "el_GR" },
	{ "en", "en_US" }, { "eo", "eo" }, { "es", "es_ES" },
	{ "fi", "fi_FI" }, { "fr", "fr_FR" }, { "fur", "fur_IT" },
	{ "hr", "hr_HR" }, { "hu", "hu_HU" }, { "id", "id_ID" },
	{ "it", "it_IT" }, { "ja", "ja_JP" }, { "ko", "ko_KR" },
	{ "lt", "lt_LT" }, { "nb", "nb_NO" }, { "nl", "nl_NL" },
	{ "pl", "pl_PL" }, { "pt", "pt_PT" }, { "ro", "ro_RO" },
	{ "ru", "ru_RU" }, { "sk", "sk_SK" }, { "sv", "sv_SE" },
	{ "th", "th_TH" }, { "tr", "tr_TR" }, { "uk", "uk_UA" },
	{ "zh_Hans", "zh_CN" }, { "zh_Hant", "zh_TW" },
};


bool
locale_installed(const BString& name)
{
	if (name.IsEmpty())
		return false;
	locale_t locale = newlocale(LC_ALL_MASK, name.String(), (locale_t)0);
	if (locale == (locale_t)0)
		return false;
	freelocale(locale);
	return true;
}


/*!	The usual locale of a bare language ("es" -> "es_ES"); unknown ones
	get their own code as the country ("xx" -> "xx_XX").
*/
BString
default_locale(const BString& language)
{
	for (size_t i = 0; i < sizeof(kDefaultLocales) / sizeof(kDefaultLocales[0]);
			i++) {
		if (language == kDefaultLocales[i].language)
			return kDefaultLocales[i].locale;
	}
	BString country(language);
	country.ToUpper();
	return BString(language) << '_' << country;
}


/*!	The glibc locale name ("es_ES") of an ICU language or locale ID ("es",
	"pt_BR", "zh_Hans", "sr_Latn_RS", "de_DE@collation=phonebook"): keywords
	are dropped, Chinese scripts become their usual countries, other script
	subtags are dropped, and a bare language gets its usual country.
*/
BString
glibc_name(const char* id)
{
	BString name(id);
	int32 at = name.FindFirst('@');
	if (at >= 0)
		name.Truncate(at);
	name.ReplaceAll('-', '_');

	// zh_Hans, zh_Hant: in the table
	for (size_t i = 0; i < sizeof(kDefaultLocales) / sizeof(kDefaultLocales[0]);
			i++) {
		if (name == kDefaultLocales[i].language)
			return kDefaultLocales[i].locale;
	}

	BString language(name);
	BString rest;
	int32 underscore = name.FindFirst('_');
	if (underscore >= 0) {
		name.CopyInto(language, 0, underscore);
		name.CopyInto(rest, underscore + 1, name.Length() - underscore - 1);
	}
	// a script subtag: four letters, the first upper case
	if (rest.Length() >= 4 && isupper(rest[0]) && islower(rest[1])
		&& (rest.Length() == 4 || rest[4] == '_')) {
		rest.Remove(0, rest.Length() == 4 ? 4 : 5);
	}
	if (rest.IsEmpty())
		return default_locale(language);
	return language << '_' << rest;
}


/*!	The installed UTF-8 locale for \a id, else for its language: "es_MX"
	gives es_MX.UTF-8 when it is generated, else es_ES.UTF-8. Empty when
	neither is.
*/
BString
installed_locale(const char* id)
{
	BString name = glibc_name(id);
	BString utf8(name);
	utf8 << ".UTF-8";
	if (locale_installed(utf8))
		return utf8;
	// UTF-8 by default, named without the codeset (eo, fur_IT)
	if (locale_installed(name))
		return name;

	int32 underscore = name.FindFirst('_');
	if (underscore > 0) {
		BString language;
		name.CopyInto(language, 0, underscore);
		BString fallback = glibc_name(language.String());
		if (fallback != name) {
			BString fallbackUTF8(fallback);
			fallbackUTF8 << ".UTF-8";
			if (locale_installed(fallbackUTF8))
				return fallbackUTF8;
			if (locale_installed(fallback))
				return fallback;
		}
	}
	return BString();
}


}	// namespace


bool
is_posix_locale_variable(const char* entry)
{
	return strncmp(entry, "LANG=", 5) == 0
		|| strncmp(entry, "LANGUAGE=", 9) == 0
		|| strncmp(entry, "LC_", 3) == 0;
}


status_t
get_posix_locale_environment(BStringList& _entries)
{
	_entries.MakeEmpty();

	BPath path;
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (status == B_OK)
		status = path.Append("Locale settings");
	BFile file;
	if (status == B_OK)
		status = file.SetTo(path.Path(), B_READ_ONLY);
	BMessage settings;
	if (status == B_OK)
		status = settings.Unflatten(&file);
	if (status != B_OK)
		return B_ENTRY_NOT_FOUND;

	// LANGUAGE: every preferred language, in order; LC_MESSAGES: the first
	// one with an installed locale.
	BString languages;
	BString messages;
	const char* language;
	for (int32 i = 0; settings.FindString("language", i, &language) == B_OK;
			i++) {
		// gettext's names: "es", "pt_BR", "zh_CN" (it tries "pt_BR", then
		// "pt")
		BString gettextName = strchr(language, '_') != NULL
			? glibc_name(language) : BString(language);
		if (!languages.IsEmpty())
			languages << ':';
		languages << gettextName;
		if (messages.IsEmpty())
			messages = installed_locale(language);
	}

	// LANG: the formatting conventions, else the first language's locale.
	BString lang;
	const char* conventions;
	if (settings.FindString("conventions", &conventions) == B_OK)
		lang = installed_locale(conventions);
	if (lang.IsEmpty())
		lang = messages;

	if (!lang.IsEmpty()) {
		_entries.Add(BString("LANG=") << lang);
		// Set as well, not left to LANG: login shells' SetupEnvironment
		// gives the unset ones defaults of its own.
		static const char* const kFormatCategories[] = {
			"LC_CTYPE", "LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY",
		};
		for (size_t i = 0; i < sizeof(kFormatCategories)
				/ sizeof(kFormatCategories[0]); i++) {
			_entries.Add(BString(kFormatCategories[i]) << '=' << lang);
		}
	}
	if (!messages.IsEmpty())
		_entries.Add(BString("LC_MESSAGES=") << messages);
	if (!languages.IsEmpty())
		_entries.Add(BString("LANGUAGE=") << languages);
	return B_OK;
}


}	// namespace BPrivate
