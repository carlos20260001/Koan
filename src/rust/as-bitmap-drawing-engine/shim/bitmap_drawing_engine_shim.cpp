/*
 * C entry points for as-bitmap-drawing-engine: app_server's
 * BitmapDrawingEngine, a DrawingEngine that draws into a bitmap of its own
 * (what app_server uses for off-screen windows and drawing to BBitmaps).
 *
 * Distributed under the terms of the MIT License.
 */

#include <new>
#include <string.h>

#include "BitmapDrawingEngine.h"
#include "ServerBitmap.h"


extern "C" {

BitmapDrawingEngine*
as_bitmap_drawing_engine_new(int32 colorSpace)
{
	return new(std::nothrow) BitmapDrawingEngine((color_space)colorSpace);
}

void as_bitmap_drawing_engine_delete(BitmapDrawingEngine* e) { delete e; }

/*!	The engine as the DrawingEngine it is, for as-drawing-engine. */
DrawingEngine*
as_bitmap_drawing_engine_engine(BitmapDrawingEngine* e)
{
	return e;
}

status_t
as_bitmap_drawing_engine_set_size(BitmapDrawingEngine* e, int32 width,
	int32 height)
{
	return e->SetSize(width, height);
}

/*!	ExportToBitmap(): the top-left \a width x \a height pixels in
	\a colorSpace, copied into \a out (\a outSize bytes, rows of
	*\a _bytesPerRow bytes).
*/
status_t
as_bitmap_drawing_engine_export(BitmapDrawingEngine* e, int32 width,
	int32 height, int32 colorSpace, uint8* out, size_t outSize,
	int32* _bytesPerRow)
{
	UtilityBitmap* bitmap = e->ExportToBitmap(width, height,
		(color_space)colorSpace);
	if (bitmap == NULL)
		return B_NO_MEMORY;
	status_t status = B_OK;
	*_bytesPerRow = bitmap->BytesPerRow();
	if ((size_t)bitmap->BitsLength() > outSize)
		status = B_BUFFER_OVERFLOW;
	else
		memcpy(out, bitmap->Bits(), bitmap->BitsLength());
	bitmap->ReleaseReference();
	return status;
}

}	// extern "C"
