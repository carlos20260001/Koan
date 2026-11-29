/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SYSTEM_AREA_MEMFD_H
#define _SYSTEM_AREA_MEMFD_H


#include <OS.h>


#ifdef __cplusplus
extern "C" {
#endif

/*!	The memfd behind \a area, an area this team created or cloned; -1 when
	it has none. The descriptor stays the area's: do not close it. Areas'
	memfds allow seals, so a creator can seal one against resizing (for
	udmabuf, say). */
int __vos_area_memfd(area_id area);

#ifdef __cplusplus
}
#endif


#endif	/* _SYSTEM_AREA_MEMFD_H */
