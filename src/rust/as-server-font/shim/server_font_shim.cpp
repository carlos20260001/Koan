/*
 * C entry points for as-server-font: app_server's ServerFont, one function
 * per member function used.
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <string.h>

#include "FontStyle.h"
#include "ServerFont.h"


extern "C" {

ServerFont*
as_server_font_new(FontStyle* style, float size)
{
	return new(std::nothrow) ServerFont(*style, size);
}

ServerFont*
as_server_font_clone(const ServerFont* other)
{
	return new(std::nothrow) ServerFont(*other);
}

void as_server_font_delete(ServerFont* f) { delete f; }
float as_server_font_size(const ServerFont* f) { return f->Size(); }
void as_server_font_set_size(ServerFont* f, float size) { f->SetSize(size); }
float as_server_font_rotation(const ServerFont* f) { return f->Rotation(); }
void as_server_font_set_rotation(ServerFont* f, float value) { f->SetRotation(value); }
float as_server_font_shear(const ServerFont* f) { return f->Shear(); }
void as_server_font_set_shear(ServerFont* f, float value) { f->SetShear(value); }
uint32 as_server_font_flags(const ServerFont* f) { return f->Flags(); }
void as_server_font_set_flags(ServerFont* f, uint32 value) { f->SetFlags(value); }
uint16 as_server_font_face(const ServerFont* f) { return f->Face(); }
status_t as_server_font_set_face(ServerFont* f, uint16 face) { return f->SetFace(face); }
const char* as_server_font_family(const ServerFont* f) { return f->Family(); }
const char* as_server_font_style(const ServerFont* f) { return f->Style(); }

float
as_server_font_string_width(const ServerFont* f, const char* string,
	int32 length)
{
	return f->StringWidth(string, length);
}

void
as_server_font_height(const ServerFont* f, font_height* height)
{
	f->GetHeight(*height);
}

/*!	BoundingBox(), written to \a _box: BRect's copy constructor makes
	the C++ ABI return it through hidden memory, not as a C struct.
*/
void
as_server_font_bounding_box(ServerFont* f, BRect* _box)
{
	*_box = f->BoundingBox();
}

/*!	GetEscapements() of \a count characters of \a string (UTF-8, \a length
	bytes): one advance per character, in em units.
*/
status_t
as_server_font_escapements(const ServerFont* f, const char* string,
	int32 length, int32 count, BPoint* escapements)
{
	escapement_delta delta = {0, 0};
	return f->GetEscapements(string, length, count, delta, escapements, NULL);
}

}	// extern "C"
