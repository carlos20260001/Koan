/*
 * C entry points for as-system-palette: app_server's system color map.
 *
 * Distributed under the terms of the MIT License.
 */

#include "SystemPalette.h"


extern "C" {

void as_initialize_color_map() { InitializeColorMap(); }
const color_map* as_system_color_map() { return SystemColorMap(); }

}	// extern "C"
