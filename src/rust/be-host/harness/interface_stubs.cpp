/*
 * BBitmap, which app_server uses only to convert from or to color spaces
 * other than 32 bits a pixel (BitmapHWInterface, DrawingEngine). The host
 * tests draw in 32 bits; anything else aborts here.
 *
 * Distributed under the terms of the MIT License.
 */

#include <stdio.h>
#include <stdlib.h>

#include <Bitmap.h>
#include <GraphicsDefs.h>

#define STUB() \
	do { \
		fprintf(stderr, "be-host: %s is a stub\n", __PRETTY_FUNCTION__); \
		abort(); \
	} while (false)


BBitmap::BBitmap(BRect, uint32, color_space, int32, screen_id) { STUB(); }

status_t
BBitmap::ImportBits(const void*, int32, int32, int32, color_space)
{
	STUB();
}

status_t BBitmap::InitCheck() const { STUB(); }

BBitmap::~BBitmap() {}
void* BBitmap::Bits() const { STUB(); }
size_t BBitmap::BitsLength() const { STUB(); }
BRect BBitmap::Bounds() const { STUB(); }
int32 BBitmap::BytesPerRow() const { STUB(); }
color_space BBitmap::ColorSpace() const { STUB(); }

status_t
BBitmap::ImportBits(const void*, int32, int32, color_space, BPoint, BPoint,
	BSize)
{
	STUB();
}


#include <IconUtils.h>

status_t
BIconUtils::GetVectorIcon(const uint8*, size_t, BBitmap*)
{
	STUB();
}

// The rest of BBitmap's virtuals, so that its vtable is emitted here
// (beside ~BBitmap(), its key function).
status_t BBitmap::Archive(BMessage*, bool) const { STUB(); }
void BBitmap::AddChild(BView*) { STUB(); }
bool BBitmap::RemoveChild(BView*) { STUB(); }
status_t BBitmap::Perform(perform_code, void*) { STUB(); }
void BBitmap::_ReservedBitmap1() { STUB(); }
void BBitmap::_ReservedBitmap2() { STUB(); }
void BBitmap::_ReservedBitmap3() { STUB(); }


// From libbe's Bitmap.cpp, which is left out with BBitmap (it needs a
// connection to app_server): the bytes-per-row arithmetic app_server's
// ServerBitmap and libbe's ColorConversion use.
namespace BPrivate {

static inline int32
get_raw_bytes_per_row(color_space colorSpace, int32 width)
{
	int32 bpr = 0;
	switch (colorSpace) {
		// supported
		case B_RGBA64: case B_RGBA64_BIG:
			bpr = 8 * width;
			break;
		case B_RGB48: case B_RGB48_BIG:
			bpr = 6 * width;
			break;
		case B_RGB32: case B_RGBA32:
		case B_RGB32_BIG: case B_RGBA32_BIG:
		case B_RGB30: case B_RGB30_BIG:
		case B_UVL32: case B_UVLA32:
		case B_LAB32: case B_LABA32:
		case B_HSI32: case B_HSIA32:
		case B_HSV32: case B_HSVA32:
		case B_HLS32: case B_HLSA32:
		case B_CMY32: case B_CMYA32: case B_CMYK32:
			bpr = 4 * width;
			break;
		case B_RGB24: case B_RGB24_BIG:
		case B_UVL24: case B_LAB24: case B_HSI24:
		case B_HSV24: case B_HLS24: case B_CMY24:
			bpr = 3 * width;
			break;
		case B_RGB16:		case B_RGB15:		case B_RGBA15:
		case B_RGB16_BIG:	case B_RGB15_BIG:	case B_RGBA15_BIG:
			bpr = 2 * width;
			break;
		case B_CMAP8: case B_GRAY8:
			bpr = width;
			break;
		case B_GRAY1:
			bpr = (width + 7) / 8;
			break;
		case B_YCbCr422: case B_YUV422:
			bpr = (width + 3) / 4 * 8;
			break;
		case B_YCbCr411: case B_YUV411:
			bpr = (width + 3) / 4 * 6;
			break;
		case B_YCbCr444: case B_YUV444:
			bpr = (width + 3) / 4 * 12;
			break;
		case B_YCbCr420: case B_YUV420:
			bpr = (width + 3) / 4 * 6;
			break;
		case B_YUV9:
			bpr = (width + 15) / 16 * 18;
			break;
		// unsupported
		case B_NO_COLOR_SPACE:
		case B_YUV12:
			break;
	}
	return bpr;
}



/*!	\brief Returns the number of bytes per row needed to store the bitmap
		   data (including any padding) given a color space and a row width.
	\param colorSpace The color space.
	\param width The width.
	\return The number of bytes per row needed to store data for a row, or
			0, if the color space is not supported.
*/
int32
get_bytes_per_row(color_space colorSpace, int32 width)
{
	int32 bpr = get_raw_bytes_per_row(colorSpace, width);
	// align to int32
	bpr = (bpr + 3) & 0x7ffffffc;
	return bpr;
}

}	// namespace BPrivate


// BScreen, which libbe's system_colors() asks for the color map: it needs a
// connection to app_server. Only 8-bit color conversions get there.
#include <Screen.h>

BScreen::BScreen(screen_id) { STUB(); }
BScreen::~BScreen() {}
const color_map* BScreen::ColorMap() { STUB(); }
