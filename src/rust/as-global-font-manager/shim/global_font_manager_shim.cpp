/*
 * C entry points for as-global-font-manager: app_server's GlobalFontManager,
 * the system font manager behind gFontManager.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>

#include "FontFamily.h"
#include "FontStyle.h"
#include "GlobalFontManager.h"
#include "ServerFont.h"


extern "C" {

/*!	What AppServer's constructor does: creates the manager (which finds
	the font directories and the default fonts), makes it gFontManager and
	runs its looper (which then scans the directories). Returns the
	manager's InitCheck(); on failure nothing is installed.
*/
status_t
as_global_font_manager_start()
{
	if (gFontManager != NULL)
		return B_OK;

	GlobalFontManager* manager = new(std::nothrow) GlobalFontManager;
	if (manager == NULL)
		return B_NO_MEMORY;
	status_t status = manager->InitCheck();
	if (status != B_OK) {
		delete manager;
		return status;
	}
	gFontManager = manager;
	gFontManager->Run();
	return B_OK;
}

/*!	What AppServer's destructor does: quits the manager's looper. */
void
as_global_font_manager_stop()
{
	if (gFontManager == NULL)
		return;
	gFontManager->Lock();
	gFontManager->Quit();
	gFontManager = NULL;
}

bool as_global_font_manager_running() { return gFontManager != NULL; }

/*!	A copy of a default font: 0 plain, 1 bold, 2 fixed. */
ServerFont*
as_global_font_manager_default_font(int32 which)
{
	const ServerFont* font = NULL;
	switch (which) {
		case 0: font = gFontManager->DefaultPlainFont(); break;
		case 1: font = gFontManager->DefaultBoldFont(); break;
		case 2: font = gFontManager->DefaultFixedFont(); break;
	}
	if (font == NULL)
		return NULL;
	return new(std::nothrow) ServerFont(*font);
}

/*!	A font of family and style names at \a size, or NULL. */
ServerFont*
as_global_font_manager_font(const char* family, const char* style,
	float size)
{
	if (!gFontManager->Lock())
		return NULL;
	ServerFont* font = NULL;
	FontStyle* fontStyle = gFontManager->GetStyle(family, style);
	if (fontStyle != NULL)
		font = new(std::nothrow) ServerFont(*fontStyle, size);
	gFontManager->Unlock();
	return font;
}

int32
as_global_font_manager_count_families()
{
	if (!gFontManager->Lock())
		return 0;
	int32 count = gFontManager->CountFamilies();
	gFontManager->Unlock();
	return count;
}

/*!	The name of family \a index and of its style \a styleIndex (or NULL for
	the family alone), copied into \a buffer of \a size bytes. Returns the
	family's style count, or -1 if there is no such family.
*/
int32
as_global_font_manager_family(int32 index, int32 styleIndex, char* family,
	char* style, size_t size)
{
	if (!gFontManager->Lock())
		return -1;
	int32 count = -1;
	FontFamily* fontFamily = gFontManager->FamilyAt(index);
	if (fontFamily != NULL) {
		count = fontFamily->CountStyles();
		strlcpy(family, fontFamily->Name(), size);
		style[0] = '\0';
		if (styleIndex >= 0) {
			FontStyle* fontStyle = fontFamily->StyleAt(styleIndex);
			if (fontStyle != NULL)
				strlcpy(style, fontStyle->Name(), size);
		}
	}
	gFontManager->Unlock();
	return count;
}

void
as_global_font_manager_save_recent_mappings()
{
	gFontManager->SaveRecentFontMappings();
}

}	// extern "C"
