/*
 * C entry points for as-app-font-manager: app_server's AppFontManager, the
 * per-application font manager, which loads fonts from files or memory.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>

#include <ft2build.h>
#include FT_FREETYPE_H

#include "AppFontManager.h"
#include "FontStyle.h"


extern FT_Library gFreeTypeLibrary;


extern "C" {

/*!	What app_server's startup does for FreeType (GlobalFontManager's
	constructor): the library every font manager opens faces with.
*/
status_t
as_font_init_freetype()
{
	if (gFreeTypeLibrary != NULL)
		return B_OK;
	return FT_Init_FreeType(&gFreeTypeLibrary) == 0 ? B_OK : B_ERROR;
}

AppFontManager*
as_app_font_manager_new()
{
	return new(std::nothrow) AppFontManager();
}

void as_app_font_manager_delete(AppFontManager* m) { delete m; }

status_t
as_app_font_manager_add_file(AppFontManager* m, const char* path, uint16 index,
	uint16 instance, uint16* _family, uint16* _style)
{
	if (!m->Lock())
		return B_ERROR;
	status_t status = m->AddUserFontFromFile(path, index, instance, *_family,
		*_style);
	m->Unlock();
	return status;
}

status_t
as_app_font_manager_add_memory(AppFontManager* m, const uint8* data,
	size_t size, uint16 index, uint16 instance, uint16* _family,
	uint16* _style)
{
	if (!m->Lock())
		return B_ERROR;
	status_t status = m->AddUserFontFromMemory(data, size, index, instance,
		*_family, *_style);
	m->Unlock();
	return status;
}

/*!	The FontStyle the manager keeps for (family, style), or NULL. */
FontStyle*
as_app_font_manager_style(AppFontManager* m, uint16 family, uint16 style)
{
	if (!m->Lock())
		return NULL;
	FontStyle* result = m->GetStyle(family, style);
	m->Unlock();
	return result;
}

}	// extern "C"
