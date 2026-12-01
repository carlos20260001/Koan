/*
 * C entry points for be-interface-defs: libbe's default UI colors.
 *
 * Distributed under the terms of the MIT License.
 */

#include <InterfaceDefs.h>

#include <DefaultColors.h>
#include <ServerReadOnlyMemory.h>


extern "C" {

/*!	BPrivate::kDefaultColors: kColorWhichCount colors, in
	server_read_only_memory's order.
*/
const rgb_color* be_default_colors() { return BPrivate::kDefaultColors; }
int32 be_color_which_count() { return kColorWhichCount; }

}	// extern "C"
