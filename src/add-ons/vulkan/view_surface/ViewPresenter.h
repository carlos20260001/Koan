/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VIEW_PRESENTER_H
#define VIEW_PRESENTER_H

/*
 * The half of the view surface that touches the BView, in its own library
 * (libvos_view_present.so). The layer opens it only when a program makes a
 * surface on a view, so a Vulkan program that is not a BeAPI program never
 * loads libbe through the layer.
 *
 * Frames go through two bitmaps: the one on screen is the view's view
 * bitmap (BView::SetViewBitmap), which app_server redraws by itself when
 * the view is exposed; the other is written. Calls on the view lock its
 * window with a short timeout, as the window's thread may be waiting for
 * the thread that presents.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vos_view_presenter vos_view_presenter;

/* A presenter for the BView `view`; NULL when it is not in a window. */
vos_view_presenter*	vos_view_presenter_create(void* view);
/* Clears the view bitmap; the view stays as it was otherwise. */
void				vos_view_presenter_destroy(vos_view_presenter* presenter);

/* The view's size in pixels: 0, or 1 when its window is too busy to say. */
int					vos_view_presenter_size(vos_view_presenter* presenter,
						uint32_t* width, uint32_t* height);

/* The screen's refresh interval in microseconds. */
uint64_t			vos_view_presenter_refresh_interval(
						vos_view_presenter* presenter);

/* Memory for the next frame, `width` x `height` pixels of B, G, R, A, rows
   `*stride` bytes apart, never the bitmap on screen; NULL when it cannot
   be made. */
void*				vos_view_presenter_begin(vos_view_presenter* presenter,
						uint32_t width, uint32_t height, uint32_t* stride);

/* Show the frame written since vos_view_presenter_begin(), scaled to the
   view. A window too busy to take it drops the frame. */
void				vos_view_presenter_show(vos_view_presenter* presenter);

#ifdef __cplusplus
}
#endif

#endif	/* VIEW_PRESENTER_H */
