/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <DesktopEntry.h>

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <set>

#include <Path.h>


namespace BPrivate {


const char* DesktopEntry::kMainGroup = "Desktop Entry";
const char* DesktopEntry::kMimeType = "application/x-desktop";
const char* DesktopEntry::kSignaturePrefix = "application/x-vnd.xdg-";

static const size_t kMaxEntrySize = 1024 * 1024;
static const char* kDefaultDesktop = "vos";
static const char* kDefaultPath
	= "/usr/local/bin:/usr/bin:/bin:/usr/local/sbin:/usr/sbin:/sbin:"
		"/usr/games:/usr/local/games";
static const char* kDesktopSuffix = ".desktop";


struct DesktopEntry::Group {
	BString						name;
	std::vector<BString>		keys;
	std::vector<BString>		values;
};


//	#pragma mark - helpers


/*!	Resolves the escapes of a string value. With \a keepSemicolons the
	"\;" of a list item separator is kept for the list split.
*/
static BString
unescape(const char* value, bool keepSemicolons)
{
	BString result;
	for (const char* p = value; *p != '\0'; p++) {
		if (*p != '\\' || p[1] == '\0') {
			result.Append(*p, 1);
			continue;
		}
		p++;
		switch (*p) {
			case 's':
				result.Append(' ', 1);
				break;
			case 'n':
				result.Append('\n', 1);
				break;
			case 't':
				result.Append('\t', 1);
				break;
			case 'r':
				result.Append('\r', 1);
				break;
			case '\\':
				result.Append(keepSemicolons ? "\\\\" : "\\");
				break;
			case ';':
				result.Append(keepSemicolons ? "\\;" : ";");
				break;
			default:
				// not an escape of the specification: kept as it is
				result.Append('\\', 1);
				result.Append(*p, 1);
				break;
		}
	}
	return result;
}


static BStringList
split_list(const char* rawValue)
{
	BString value = unescape(rawValue, true);
	BStringList list;
	BString item;
	for (const char* p = value.String(); *p != '\0'; p++) {
		if (*p == '\\' && (p[1] == ';' || p[1] == '\\')) {
			item.Append(p[1], 1);
			p++;
		} else if (*p == ';' || *p == ',') {
			// ',' is the deprecated separator of some old entries'
			// OnlyShowIn; none of the lists read here has ',' in an item
			if (!item.IsEmpty())
				list.Add(item);
			item.Truncate(0);
		} else
			item.Append(*p, 1);
	}
	if (!item.IsEmpty())
		list.Add(item);
	return list;
}


// The locale's variants, the most specific first (lang_COUNTRY@MODIFIER,
// lang_COUNTRY, lang@MODIFIER, lang).
static BStringList
locale_variants()
{
	const char* locale = getenv("LC_ALL");
	if (locale == NULL || locale[0] == '\0')
		locale = getenv("LC_MESSAGES");
	if (locale == NULL || locale[0] == '\0')
		locale = getenv("LANG");

	BStringList variants;
	if (locale == NULL || locale[0] == '\0' || strcmp(locale, "C") == 0
		|| strncmp(locale, "C.", 2) == 0 || strcmp(locale, "POSIX") == 0) {
		return variants;
	}

	BString value(locale);
	BString modifier;
	int32 at = value.FindFirst('@');
	if (at >= 0) {
		value.CopyInto(modifier, at + 1, value.Length() - at - 1);
		value.Truncate(at);
	}
	int32 dot = value.FindFirst('.');
	if (dot >= 0)
		value.Truncate(dot);
	BString lang(value);
	BString country;
	int32 underscore = value.FindFirst('_');
	if (underscore >= 0) {
		value.CopyInto(country, underscore + 1,
			value.Length() - underscore - 1);
		lang.Truncate(underscore);
	}

	if (!country.IsEmpty() && !modifier.IsEmpty())
		variants.Add(BString(lang) << '_' << country << '@' << modifier);
	if (!country.IsEmpty())
		variants.Add(BString(lang) << '_' << country);
	if (!modifier.IsEmpty())
		variants.Add(BString(lang) << '@' << modifier);
	if (!lang.IsEmpty())
		variants.Add(lang);
	return variants;
}


static bool
is_executable_file(const char* path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode)
		&& access(path, X_OK) == 0;
}


static BStringList
split_paths(const char* value)
{
	BStringList list;
	BString(value).Split(":", true, list);
	return list;
}


static void
add_directory(BStringList& list, BString directory)
{
	while (directory.Length() > 1 && directory.EndsWith("/"))
		directory.Truncate(directory.Length() - 1);
	// relative entries in XDG_* are invalid and ignored (base dir spec)
	if (!directory.StartsWith("/") || list.HasString(directory))
		return;
	list.Add(directory);
}


// Tries id below directory, with each '-' standing for '/' as well
// (kde-konsole.desktop may be kde/konsole.desktop).
static bool
find_id_below(const BString& directory, const BString& id, BString& _path,
	int depth = 0)
{
	BString path(directory);
	path << '/' << id;
	struct stat st;
	if (stat(path.String(), &st) == 0 && S_ISREG(st.st_mode)) {
		_path = path;
		return true;
	}
	if (depth >= 4)
		return false;

	for (int32 dash = id.FindFirst('-'); dash > 0;
			dash = id.FindFirst('-', dash + 1)) {
		BString subDirectory(directory);
		subDirectory << '/';
		subDirectory.Append(id, dash);
		if (stat(subDirectory.String(), &st) != 0 || !S_ISDIR(st.st_mode))
			continue;
		BString rest;
		id.CopyInto(rest, dash + 1, id.Length() - dash - 1);
		if (find_id_below(subDirectory, rest, _path, depth + 1))
			return true;
	}
	return false;
}


static bool
is_regular_file(const BString& path)
{
	struct stat st;
	return stat(path.String(), &st) == 0 && S_ISREG(st.st_mode);
}


// base + ".svg", else base + ".svgz", when it is a file.
static bool
find_svg(const BString& base, BString& _path)
{
	BString path(base);
	path << ".svg";
	if (is_regular_file(path)) {
		_path = path;
		return true;
	}
	path << 'z';
	if (is_regular_file(path)) {
		_path = path;
		return true;
	}
	return false;
}


// The icon base directories of the Icon Theme Specification, in order.
static BStringList
icon_base_directories()
{
	BStringList directories;
	if (const char* home = getenv("HOME")) {
		if (home[0] == '/')
			add_directory(directories, BString(home) << "/.icons");
	}

	const char* dataHome = getenv("XDG_DATA_HOME");
	if (dataHome != NULL && dataHome[0] == '/')
		add_directory(directories, BString(dataHome) << "/icons");
	else if (const char* home = getenv("HOME")) {
		if (home[0] == '/')
			add_directory(directories, BString(home) << "/.local/share/icons");
	}

	const char* dataDirs = getenv("XDG_DATA_DIRS");
	if (dataDirs == NULL || dataDirs[0] == '\0')
		dataDirs = "/usr/local/share:/usr/share";
	BStringList dirs = split_paths(dataDirs);
	for (int32 i = 0; i < dirs.CountStrings(); i++)
		add_directory(directories, BString(dirs.StringAt(i)) << "/icons");
	add_directory(directories, "/var/lib/flatpak/exports/share/icons");
	return directories;
}


// Looks name up in one theme directory: scalable first, then the largest
// bitmap size. Both layouts in use: <size>/apps and apps/<size>.
static bool
find_in_theme(const BString& theme, const char* name, BString& _svg,
	BString& _png, int32& _pngSize)
{
	static const char* kScalable[] = {
		"scalable/apps", "apps/scalable", "scalable/applications",
		"scalable"
	};
	for (size_t i = 0; i < sizeof(kScalable) / sizeof(kScalable[0]); i++) {
		BString base(theme);
		base << '/' << kScalable[i] << '/' << name;
		if (find_svg(base, _svg))
			return true;
	}

	DIR* dir = opendir(theme.String());
	if (dir == NULL)
		return false;
	while (struct dirent* entry = readdir(dir)) {
		// "48x48", "48x48@2", or "apps" holding "48"
		const char* sizeName = entry->d_name;
		int32 size = atoi(sizeName);
		BStringList candidates;
		if (size > 0) {
			const char* at = strchr(sizeName, '@');
			if (at != NULL)
				size *= atoi(at + 1) > 0 ? atoi(at + 1) : 1;
			candidates.Add(BString(theme) << '/' << sizeName << "/apps/"
				<< name);
		} else if (strcmp(sizeName, "apps") == 0) {
			BString appsDirectory(theme);
			appsDirectory << "/apps";
			DIR* apps = opendir(appsDirectory.String());
			if (apps == NULL)
				continue;
			while (struct dirent* sizeEntry = readdir(apps)) {
				int32 appsSize = atoi(sizeEntry->d_name);
				if (appsSize <= 0)
					continue;
				BString path(appsDirectory);
				path << '/' << sizeEntry->d_name << '/' << name;
				if (find_svg(path, _svg)) {
					closedir(apps);
					closedir(dir);
					return true;
				}
				path << ".png";
				if (appsSize > _pngSize && is_regular_file(path)) {
					_png = path;
					_pngSize = appsSize;
				}
			}
			closedir(apps);
			continue;
		}

		for (int32 i = 0; i < candidates.CountStrings(); i++) {
			if (find_svg(candidates.StringAt(i), _svg)) {
				closedir(dir);
				return true;
			}
			BString png(candidates.StringAt(i));
			png << ".png";
			if (size > _pngSize && is_regular_file(png)) {
				_png = png;
				_pngSize = size;
			}
		}
	}
	closedir(dir);
	return false;
}


//	#pragma mark - DesktopEntry


DesktopEntry::DesktopEntry()
	:
	fStatus(B_NO_INIT)
{
}


DesktopEntry::~DesktopEntry()
{
	Unset();
}


void
DesktopEntry::Unset()
{
	for (size_t i = 0; i < fGroups.size(); i++)
		delete fGroups[i];
	fGroups.clear();
	fPath.Truncate(0);
	fID.Truncate(0);
	fStatus = B_NO_INIT;
}


status_t
DesktopEntry::SetTo(const entry_ref& ref)
{
	BPath path;
	status_t error = path.SetTo(&ref);
	if (error != B_OK) {
		Unset();
		return fStatus = error;
	}
	return SetTo(path.Path());
}


status_t
DesktopEntry::SetTo(const char* path)
{
	Unset();
	if (path == NULL)
		return fStatus = B_BAD_VALUE;

	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY | O_NONBLOCK);
	if (fd < 0)
		return fStatus = errno != 0 ? -errno : B_ENTRY_NOT_FOUND;

	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)
		|| (size_t)st.st_size > kMaxEntrySize) {
		close(fd);
		return fStatus = B_BAD_VALUE;
	}

	BString data;
	char* buffer = data.LockBuffer((int32)st.st_size + 1);
	if (buffer == NULL) {
		close(fd);
		return fStatus = B_NO_MEMORY;
	}
	size_t total = 0;
	while (total < (size_t)st.st_size) {
		ssize_t bytesRead = read(fd, buffer + total, st.st_size - total);
		if (bytesRead < 0 && errno == EINTR)
			continue;
		if (bytesRead <= 0)
			break;
		total += bytesRead;
	}
	close(fd);
	data.UnlockBuffer((int32)total);

	return SetToData(data.String(), data.Length(), path);
}


status_t
DesktopEntry::SetToData(const char* data, size_t size, const char* path)
{
	Unset();
	if (data == NULL)
		return fStatus = B_BAD_VALUE;

	fStatus = _Parse(data, size);
	if (fStatus != B_OK)
		return fStatus;

	if (path != NULL) {
		fPath = path;
		fID = IDForPath(path);
	}
	return fStatus;
}


void
DesktopEntry::SetID(const char* id)
{
	fID = id;
}


status_t
DesktopEntry::_Parse(const char* data, size_t size)
{
	Group* group = NULL;
	const char* end = data + size;
	const char* line = data;
	bool sawMainGroup = false;

	while (line < end) {
		const char* lineEnd = (const char*)memchr(line, '\n', end - line);
		if (lineEnd == NULL)
			lineEnd = end;
		const char* next = lineEnd < end ? lineEnd + 1 : end;
		if (lineEnd > line && lineEnd[-1] == '\r')
			lineEnd--;

		// leading white space is not part of the format, but common
		while (line < lineEnd && (*line == ' ' || *line == '\t'))
			line++;

		if (line == lineEnd || *line == '#') {
			line = next;
			continue;
		}

		if (*line == '[') {
			const char* close = (const char*)memchr(line, ']',
				lineEnd - line);
			if (close == NULL)
				return B_BAD_DATA;
			group = new(std::nothrow) Group;
			if (group == NULL)
				return B_NO_MEMORY;
			group->name.SetTo(line + 1, close - line - 1);
			fGroups.push_back(group);
			if (group->name == kMainGroup)
				sawMainGroup = true;
			line = next;
			continue;
		}

		const char* equals = (const char*)memchr(line, '=', lineEnd - line);
		if (equals == NULL || group == NULL) {
			// a stray line: skipped, as other desktops do
			line = next;
			continue;
		}

		const char* keyEnd = equals;
		while (keyEnd > line && (keyEnd[-1] == ' ' || keyEnd[-1] == '\t'))
			keyEnd--;
		const char* value = equals + 1;
		while (value < lineEnd && (*value == ' ' || *value == '\t'))
			value++;

		BString key(line, keyEnd - line);
		bool duplicate = false;
		for (size_t i = 0; i < group->keys.size(); i++) {
			if (group->keys[i] == key) {
				duplicate = true;
				break;
			}
		}
		if (!key.IsEmpty() && !duplicate) {
			group->keys.push_back(key);
			group->values.push_back(BString(value, lineEnd - value));
		}
		line = next;
	}

	return sawMainGroup ? B_OK : B_BAD_DATA;
}


const DesktopEntry::Group*
DesktopEntry::_FindGroup(const char* name) const
{
	for (size_t i = 0; i < fGroups.size(); i++) {
		if (fGroups[i]->name == name)
			return fGroups[i];
	}
	return NULL;
}


const BString*
DesktopEntry::_FindValue(const char* key, const char* groupName) const
{
	const Group* group = _FindGroup(groupName != NULL ? groupName
		: kMainGroup);
	if (group == NULL)
		return NULL;
	for (size_t i = 0; i < group->keys.size(); i++) {
		if (group->keys[i] == key)
			return &group->values[i];
	}
	return NULL;
}


bool
DesktopEntry::HasGroup(const char* group) const
{
	return _FindGroup(group) != NULL;
}


bool
DesktopEntry::GetString(const char* key, BString& value,
	const char* group) const
{
	const BString* raw = _FindValue(key, group);
	if (raw == NULL)
		return false;
	value = unescape(raw->String(), false);
	return true;
}


BString
DesktopEntry::LocaleString(const char* key, const char* group) const
{
	BStringList variants = locale_variants();
	for (int32 i = 0; i < variants.CountStrings(); i++) {
		BString localized(key);
		localized << '[' << variants.StringAt(i) << ']';
		BString value;
		if (GetString(localized.String(), value, group))
			return value;
	}
	BString value;
	GetString(key, value, group);
	return value;
}


bool
DesktopEntry::GetBool(const char* key, bool defaultValue,
	const char* group) const
{
	const BString* raw = _FindValue(key, group);
	if (raw == NULL)
		return defaultValue;
	if (*raw == "true" || *raw == "1")
		return true;
	if (*raw == "false" || *raw == "0")
		return false;
	return defaultValue;
}


BStringList
DesktopEntry::GetStringList(const char* key, const char* group) const
{
	const BString* raw = _FindValue(key, group);
	if (raw == NULL)
		return BStringList();
	return split_list(raw->String());
}


BString
DesktopEntry::Type() const
{
	BString type;
	GetString("Type", type);
	return type;
}


bool
DesktopEntry::IsApplication() const
{
	return fStatus == B_OK && Type() == "Application";
}


BString
DesktopEntry::Name() const
{
	return LocaleString("Name");
}


BString
DesktopEntry::GenericName() const
{
	return LocaleString("GenericName");
}


BString
DesktopEntry::Comment() const
{
	return LocaleString("Comment");
}


BString
DesktopEntry::Icon() const
{
	// Icon is a localestring since 1.4
	return LocaleString("Icon");
}


bool
DesktopEntry::IsHidden() const
{
	return GetBool("Hidden", false);
}


bool
DesktopEntry::NoDisplay() const
{
	return GetBool("NoDisplay", false);
}


bool
DesktopEntry::Terminal() const
{
	return GetBool("Terminal", false);
}


BString
DesktopEntry::WorkingDirectory() const
{
	BString path;
	GetString("Path", path);
	return path;
}


BString
DesktopEntry::StartupWMClass() const
{
	BString wmClass;
	GetString("StartupWMClass", wmClass);
	return wmClass;
}


bool
DesktopEntry::SingleMainWindow() const
{
	return GetBool("SingleMainWindow", false);
}


BStringList
DesktopEntry::MimeTypes() const
{
	return GetStringList("MimeType");
}


BStringList
DesktopEntry::Categories() const
{
	return GetStringList("Categories");
}


BStringList
DesktopEntry::Actions() const
{
	BStringList actions = GetStringList("Actions");
	BStringList result;
	for (int32 i = 0; i < actions.CountStrings(); i++) {
		BString group("Desktop Action ");
		group << actions.StringAt(i);
		if (HasGroup(group.String()))
			result.Add(actions.StringAt(i));
	}
	return result;
}


BString
DesktopEntry::ActionName(const char* action) const
{
	BString group("Desktop Action ");
	group << action;
	return LocaleString("Name", group.String());
}


bool
DesktopEntry::IsTryExecInstalled() const
{
	BString tryExec;
	if (!GetString("TryExec", tryExec) || tryExec.IsEmpty())
		return true;
	if (tryExec.FindFirst('/') >= 0)
		return is_executable_file(tryExec.String());
	BString path;
	return FindInPath(tryExec.String(), path) == B_OK;
}


bool
DesktopEntry::ShouldShow() const
{
	if (!IsApplication() || IsHidden() || NoDisplay())
		return false;

	const char* current = getenv("XDG_CURRENT_DESKTOP");
	if (current == NULL || current[0] == '\0')
		current = kDefaultDesktop;
	BStringList desktops = split_paths(current);

	BStringList onlyShowIn = GetStringList("OnlyShowIn");
	if (!onlyShowIn.IsEmpty()) {
		bool found = false;
		for (int32 i = 0; !found && i < desktops.CountStrings(); i++)
			found = onlyShowIn.HasString(desktops.StringAt(i));
		if (!found)
			return false;
	}

	BStringList notShowIn = GetStringList("NotShowIn");
	for (int32 i = 0; i < desktops.CountStrings(); i++) {
		if (notShowIn.HasString(desktops.StringAt(i)))
			return false;
	}

	return IsTryExecInstalled();
}


BString
DesktopEntry::Signature() const
{
	return SignatureForID(fID.String());
}


BString
DesktopEntry::_ExecLine(const char* action) const
{
	BString exec;
	if (action != NULL) {
		BString group("Desktop Action ");
		group << action;
		GetString("Exec", exec, group.String());
	} else
		GetString("Exec", exec);
	return exec;
}


bool
DesktopEntry::AcceptsFiles() const
{
	BStringList arguments;
	if (SplitExec(_ExecLine(NULL).String(), arguments) != B_OK)
		return false;
	for (int32 i = 0; i < arguments.CountStrings(); i++) {
		const BString& argument = arguments.StringAt(i);
		if (argument.FindFirst("%f") >= 0 || argument.FindFirst("%F") >= 0
			|| argument.FindFirst("%u") >= 0
			|| argument.FindFirst("%U") >= 0) {
			return true;
		}
	}
	return false;
}


bool
DesktopEntry::AcceptsMultipleFiles() const
{
	BStringList arguments;
	if (SplitExec(_ExecLine(NULL).String(), arguments) != B_OK)
		return false;
	return arguments.HasString("%F") || arguments.HasString("%U");
}


status_t
DesktopEntry::SplitExec(const char* exec, BStringList& _arguments)
{
	_arguments.MakeEmpty();
	if (exec == NULL)
		return B_BAD_VALUE;

	BString argument;
	bool inArgument = false;
	for (const char* p = exec; *p != '\0'; p++) {
		if (*p == ' ' || *p == '\t' || *p == '\n') {
			if (inArgument) {
				_arguments.Add(argument);
				argument.Truncate(0);
				inArgument = false;
			}
			continue;
		}

		inArgument = true;
		if (*p == '\'') {
			// not in the specification, but GLib and KDE take single quotes
			// as the shell does, and entries use them (sh -c '...')
			for (p++; *p != '\''; p++) {
				if (*p == '\0')
					return B_BAD_DATA;
				argument.Append(*p, 1);
			}
			continue;
		}
		if (*p == '"') {
			// a quoted argument (part): \", \`, \$ and \\ are escapes
			for (p++; *p != '"'; p++) {
				if (*p == '\0')
					return B_BAD_DATA;
				if (*p == '\\' && (p[1] == '"' || p[1] == '`' || p[1] == '$'
						|| p[1] == '\\')) {
					p++;
				}
				argument.Append(*p, 1);
			}
			continue;
		}
		argument.Append(*p, 1);
	}
	if (inArgument)
		_arguments.Add(argument);
	return _arguments.IsEmpty() ? B_BAD_DATA : B_OK;
}


status_t
DesktopEntry::BuildCommandLines(const BStringList& files,
	std::vector<BStringList>& _commandLines, const char* action) const
{
	_commandLines.clear();
	if (fStatus != B_OK)
		return fStatus;

	BStringList arguments;
	status_t error = SplitExec(_ExecLine(action).String(), arguments);
	if (error != B_OK)
		return error;

	bool single = false;
	for (int32 i = 0; i < arguments.CountStrings(); i++) {
		const BString& argument = arguments.StringAt(i);
		if (argument != "%F" && argument != "%U"
			&& (argument.FindFirst("%f") >= 0
				|| argument.FindFirst("%u") >= 0)) {
			single = true;
		}
	}
	if (AcceptsMultipleFiles())
		single = false;

	BString name = Name();
	BString icon = Icon();
	int32 invocations = single && files.CountStrings() > 1
		? files.CountStrings() : 1;

	for (int32 invocation = 0; invocation < invocations; invocation++) {
		BString file;
		if (files.CountStrings() > invocation)
			file = files.StringAt(invocation);

		BStringList commandLine;
		for (int32 i = 0; i < arguments.CountStrings(); i++) {
			const BString& argument = arguments.StringAt(i);
			if (argument == "%F" || argument == "%U") {
				for (int32 j = 0; j < files.CountStrings(); j++)
					commandLine.Add(files.StringAt(j));
				continue;
			}
			if (argument == "%f" || argument == "%u") {
				if (!file.IsEmpty())
					commandLine.Add(file);
				continue;
			}
			if (argument == "%i") {
				if (!icon.IsEmpty()) {
					commandLine.Add("--icon");
					commandLine.Add(icon);
				}
				continue;
			}

			// field codes inside an argument
			BString expanded;
			for (const char* p = argument.String(); *p != '\0'; p++) {
				if (*p != '%' || p[1] == '\0') {
					expanded.Append(*p, 1);
					continue;
				}
				p++;
				switch (*p) {
					case '%':
						expanded.Append('%', 1);
						break;
					case 'c':
						expanded << name;
						break;
					case 'k':
						expanded << fPath;
						break;
					case 'f':
					case 'u':
						expanded << file;
						break;
					case 'F':
					case 'U':
						if (files.CountStrings() > 0)
							expanded << files.StringAt(0);
						break;
					default:
						// deprecated (%d %D %n %N %v %m) and unknown codes
						// are removed
						break;
				}
			}
			// an argument that was only a field code with nothing to put in
			// is dropped, not passed empty
			if (!expanded.IsEmpty() || argument.FindFirst('%') < 0)
				commandLine.Add(expanded);
		}

		if (commandLine.IsEmpty())
			return B_BAD_DATA;
		_commandLines.push_back(commandLine);
	}
	return B_OK;
}


status_t
DesktopEntry::FindProgram(BString& _path, const char* action) const
{
	if (fStatus != B_OK)
		return fStatus;

	BStringList arguments;
	status_t error = SplitExec(_ExecLine(action).String(), arguments);
	if (error != B_OK)
		return error;

	const BString& program = arguments.StringAt(0);
	if (program.FindFirst('/') >= 0) {
		if (!is_executable_file(program.String()))
			return B_ENTRY_NOT_FOUND;
		_path = program;
		return B_OK;
	}
	return FindInPath(program.String(), _path);
}


/*static*/ status_t
DesktopEntry::FindIconFile(const char* icon, BString& _path)
{
	if (icon == NULL || icon[0] == '\0')
		return B_BAD_VALUE;

	if (icon[0] == '/') {
		if (!is_regular_file(BString(icon)))
			return B_ENTRY_NOT_FOUND;
		_path = icon;
		return B_OK;
	}
	if (strchr(icon, '/') != NULL || strcmp(icon, "..") == 0)
		return B_BAD_VALUE;

	// "name.png" is invalid, but common: the name without the extension
	BString name(icon);
	if (name.EndsWith(".png") || name.EndsWith(".svg")
		|| name.EndsWith(".xpm")) {
		name.Truncate(name.Length() - 4);
	} else if (name.EndsWith(".svgz"))
		name.Truncate(name.Length() - 5);

	BString svg;
	BString png;
	int32 pngSize = 0;
	BStringList bases = icon_base_directories();

	// hicolor, the fallback theme every application installs into, first
	for (int32 i = 0; i < bases.CountStrings(); i++) {
		BString theme(bases.StringAt(i));
		theme << "/hicolor";
		if (find_in_theme(theme, name.String(), svg, png, pngSize)) {
			_path = svg;
			return B_OK;
		}
	}

	// then the other themes, for icons only they have
	for (int32 i = 0; i < bases.CountStrings(); i++) {
		DIR* dir = opendir(bases.StringAt(i).String());
		if (dir == NULL)
			continue;
		while (struct dirent* entry = readdir(dir)) {
			if (entry->d_name[0] == '.'
				|| strcmp(entry->d_name, "hicolor") == 0) {
				continue;
			}
			BString theme(bases.StringAt(i));
			theme << '/' << entry->d_name;
			if (find_in_theme(theme, name.String(), svg, png, pngSize)) {
				closedir(dir);
				_path = svg;
				return B_OK;
			}
		}
		closedir(dir);

		// icons directly in the base directory
		BString path(bases.StringAt(i));
		path << '/' << name;
		if (find_svg(path, _path))
			return B_OK;
		if (png.IsEmpty()) {
			path = bases.StringAt(i);
			path << '/' << name << ".png";
			if (is_regular_file(path))
				png = path;
		}
	}

	static const char* kPixmaps = "/usr/share/pixmaps/";
	BString pixmap(kPixmaps);
	pixmap << name;
	if (find_svg(pixmap, _path))
		return B_OK;
	if (png.IsEmpty()) {
		pixmap = kPixmaps;
		pixmap << name << ".png";
		if (is_regular_file(pixmap))
			png = pixmap;
	}

	if (png.IsEmpty())
		return B_ENTRY_NOT_FOUND;
	_path = png;
	return B_OK;
}


/*static*/ status_t
DesktopEntry::FindInPath(const char* name, BString& _path)
{
	if (name == NULL || name[0] == '\0' || strchr(name, '/') != NULL)
		return B_BAD_VALUE;

	const char* pathVariable = getenv("PATH");
	if (pathVariable == NULL || pathVariable[0] == '\0')
		pathVariable = kDefaultPath;

	BStringList directories = split_paths(pathVariable);
	// programs started from a session without a login shell's PATH
	BStringList defaults = split_paths(kDefaultPath);
	for (int32 i = 0; i < defaults.CountStrings(); i++) {
		if (!directories.HasString(defaults.StringAt(i)))
			directories.Add(defaults.StringAt(i));
	}

	for (int32 i = 0; i < directories.CountStrings(); i++) {
		BString path(directories.StringAt(i));
		if (!path.StartsWith("/"))
			continue;
		path << '/' << name;
		if (is_executable_file(path.String())) {
			_path = path;
			return B_OK;
		}
	}
	return B_ENTRY_NOT_FOUND;
}


/*static*/ BStringList
DesktopEntry::ApplicationDirectories()
{
	BStringList baseDirectories;

	const char* dataHome = getenv("XDG_DATA_HOME");
	if (dataHome != NULL && dataHome[0] == '/')
		add_directory(baseDirectories, dataHome);
	else if (const char* home = getenv("HOME")) {
		if (home[0] == '/')
			add_directory(baseDirectories, BString(home) << "/.local/share");
	}

	const char* dataDirs = getenv("XDG_DATA_DIRS");
	if (dataDirs == NULL || dataDirs[0] == '\0')
		dataDirs = "/usr/local/share:/usr/share";
	BStringList dirs = split_paths(dataDirs);
	for (int32 i = 0; i < dirs.CountStrings(); i++)
		add_directory(baseDirectories, dirs.StringAt(i));

	// flatpak's exports, which its profile script adds to a login shell's
	// XDG_DATA_DIRS only
	if (const char* home = getenv("HOME")) {
		if (home[0] == '/') {
			add_directory(baseDirectories,
				BString(home) << "/.local/share/flatpak/exports/share");
		}
	}
	add_directory(baseDirectories, "/var/lib/flatpak/exports/share");

	BStringList directories;
	for (int32 i = 0; i < baseDirectories.CountStrings(); i++) {
		BString directory(baseDirectories.StringAt(i));
		directory << "/applications";
		if (!directories.HasString(directory))
			directories.Add(directory);
	}
	return directories;
}


/*static*/ BString
DesktopEntry::IDForPath(const char* path)
{
	if (path == NULL)
		return BString();

	BStringList directories = ApplicationDirectories();
	for (int32 i = 0; i < directories.CountStrings(); i++) {
		BString prefix(directories.StringAt(i));
		prefix << '/';
		if (strncmp(path, prefix.String(), prefix.Length()) == 0
			&& path[prefix.Length()] != '\0') {
			BString id(path + prefix.Length());
			id.ReplaceAll('/', '-');
			return id;
		}
	}

	const char* name = strrchr(path, '/');
	return BString(name != NULL ? name + 1 : path);
}


/*static*/ BString
DesktopEntry::SignatureForID(const char* id)
{
	BString name(id != NULL ? id : "");
	if (name.EndsWith(kDesktopSuffix))
		name.Truncate(name.Length() - strlen(kDesktopSuffix));
	if (name.IsEmpty())
		return BString();

	// the characters a MIME subtype may hold (BMimeType::IsValid())
	BString signature(kSignaturePrefix);
	for (int32 i = 0; i < name.Length(); i++) {
		char c = name[i];
		if ((unsigned char)c <= ' ' || (unsigned char)c >= 0x7f
			|| strchr("()<>@,;:\\\"/[]?=", c) != NULL) {
			c = '-';
		}
		signature.Append((char)tolower((unsigned char)c), 1);
	}
	if (signature.Length() >= B_MIME_TYPE_LENGTH)
		signature.Truncate(B_MIME_TYPE_LENGTH - 1);
	return signature;
}


/*static*/ status_t
DesktopEntry::FindByID(const char* id, DesktopEntry& _entry)
{
	if (id == NULL || id[0] == '\0' || strstr(id, "..") != NULL
		|| strchr(id, '/') != NULL) {
		return B_BAD_VALUE;
	}

	BStringList directories = ApplicationDirectories();
	for (int32 i = 0; i < directories.CountStrings(); i++) {
		BString path;
		if (!find_id_below(directories.StringAt(i), id, path))
			continue;
		status_t error = _entry.SetTo(path.String());
		if (error == B_OK)
			_entry.SetID(id);
		// the first directory with the ID decides, even when the entry
		// there is broken or hidden
		return error;
	}
	return B_ENTRY_NOT_FOUND;
}


//	#pragma mark - client matching (x_host, app_server's Wayland bridge)


// Programs that run other programs: an Exec line naming one says nothing
// about which client it starts.
static const char* kInterpreters[] = {
	"sh", "bash", "dash", "zsh", "env", "python", "python3", "perl", "ruby",
	"node", "java", "flatpak", "bwrap", "snap", NULL
};


static BString
base_name(const BString& path)
{
	int32 slash = path.FindLast('/');
	BString name;
	if (slash >= 0)
		path.CopyInto(name, slash + 1, path.Length() - slash - 1);
	else
		name = path;
	return name;
}


static bool
is_interpreter(const BString& name)
{
	for (int32 i = 0; kInterpreters[i] != NULL; i++) {
		if (name == kInterpreters[i]
			|| (name.StartsWith(kInterpreters[i]) && isdigit(
				name[strlen(kInterpreters[i])]))) {
			return true;
		}
	}
	return false;
}


static bool
same_name(const char* a, const char* b)
{
	return a != NULL && b != NULL && a[0] != '\0' && strcasecmp(a, b) == 0;
}


/*!	How well a desktop entry matches a client: 4 StartupWMClass is its
	window class (instance or class name), 3 its desktop file ID (or that
	ID's last component, for reverse DNS IDs) is, 2 the entry's program is
	the client's, 0 no match.
*/
static int32
match_score(const DesktopEntry& entry, const char* instance,
	const char* className, const BString& program)
{
	BString wmClass = entry.StartupWMClass();
	if (!wmClass.IsEmpty()) {
		if (same_name(wmClass.String(), className)
			|| same_name(wmClass.String(), instance)) {
			return 4;
		}
	}

	BString id(entry.ID());
	if (id.EndsWith(".desktop"))
		id.Truncate(id.Length() - 8);
	BString last(id);
	int32 dot = id.FindLast('.');
	if (dot >= 0)
		id.CopyInto(last, dot + 1, id.Length() - dot - 1);
	if (same_name(id.String(), className) || same_name(id.String(), instance)
		|| same_name(last.String(), className)
		|| same_name(last.String(), instance)) {
		return 3;
	}

	BString programName = base_name(program);
	if (!programName.IsEmpty() && !is_interpreter(programName)) {
		BString entryProgram;
		if (entry.FindProgram(entryProgram) == B_OK) {
			BString entryName = base_name(entryProgram);
			char resolved[PATH_MAX];
			if (realpath(entryProgram.String(), resolved) != NULL)
				entryName = base_name(BString(resolved));
			if (!is_interpreter(entryName) && entryName == programName)
				return 2;
		}
	}
	return 0;
}


static void
collect_entries(const BString& directory, const BString& idPrefix,
	int depth, std::set<BString>& ids, BStringList& paths, BStringList& idList)
{
	DIR* dir = opendir(directory.String());
	if (dir == NULL)
		return;
	while (struct dirent* item = readdir(dir)) {
		if (item->d_name[0] == '.')
			continue;
		BString path(directory);
		path << '/' << item->d_name;
		BString id(idPrefix);
		id << item->d_name;
		struct stat st;
		if (stat(path.String(), &st) != 0)
			continue;
		if (S_ISDIR(st.st_mode)) {
			if (depth < 2) {
				collect_entries(path, BString(id) << '-', depth + 1, ids,
					paths, idList);
			}
			continue;
		}
		if (!DesktopEntry::IsDesktopEntryFile(item->d_name)
			|| ids.find(id) != ids.end()) {
			continue;
		}
		ids.insert(id);
		paths.Add(path);
		idList.Add(id);
	}
	closedir(dir);
}


/*static*/ status_t
DesktopEntry::FindForClient(const char* instance, const char* className,
	const char* program, DesktopEntry& _entry)
{
	BStringList directories = DesktopEntry::ApplicationDirectories();
	std::set<BString> ids;
	BStringList paths;
	BStringList idList;
	for (int32 i = 0; i < directories.CountStrings(); i++)
		collect_entries(directories.StringAt(i), BString(), 0, ids, paths,
			idList);

	int32 bestScore = 0;
	BString bestPath;
	BString bestID;
	for (int32 i = 0; i < paths.CountStrings(); i++) {
		DesktopEntry entry;
		if (entry.SetTo(paths.StringAt(i).String()) != B_OK
			|| !entry.IsApplication() || entry.IsHidden()) {
			continue;
		}
		entry.SetID(idList.StringAt(i).String());
		int32 score = match_score(entry, instance, className,
			BString(program));
		if (score > bestScore) {
			bestScore = score;
			bestPath = paths.StringAt(i);
			bestID = idList.StringAt(i);
		}
	}
	if (bestScore == 0)
		return B_ENTRY_NOT_FOUND;
	status_t error = _entry.SetTo(bestPath.String());
	if (error != B_OK)
		return error;
	_entry.SetID(bestID.String());
	return B_OK;
}


/*static*/ bool
DesktopEntry::IsDesktopEntryFile(const char* path)
{
	if (path == NULL)
		return false;
	size_t length = strlen(path);
	size_t suffixLength = strlen(kDesktopSuffix);
	return length > suffixLength
		&& strcmp(path + length - suffixLength, kDesktopSuffix) == 0;
}


/*static*/ bool
DesktopEntry::IsDesktopEntryFile(const entry_ref& ref)
{
	return ref.name != NULL && IsDesktopEntryFile(ref.name);
}


}	// namespace BPrivate
