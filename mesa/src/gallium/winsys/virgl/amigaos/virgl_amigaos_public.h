/*
 * Copyright 2026 the vividus.library authors. MIT licence (see virgl_amigaos_winsys.h).
 */
#ifndef VIRGL_AMIGAOS_PUBLIC_H
#define VIRGL_AMIGAOS_PUBLIC_H

#include <stdint.h>

struct pipe_screen;
struct pipe_screen_config;
struct RastPort;

/*
 * The drawable a frontend passes as winsys_drawable_handle to pipe_screen::flush_frontbuffer
 * (MesaSwapBuffers): the RastPort to show the colour buffer in and where. The colour buffer
 * should be created in the format of the RastPort's bitmap (see
 * virgl_amigaos_format_for_pixf) so that it goes from the host straight into video memory;
 * other formats work through a slower CPU path.
 */
struct virgl_amigaos_drawable {
   struct RastPort *rp;
   int32_t x, y;           /* top left of the drawable in the RastPort */
};

/*
 * Opens vividus.library, a session and a virgl context, and creates the virgl screen.
 * NULL when there is no virtio-gpu with 3D (the caller then tries its other backends).
 */
struct pipe_screen *
virgl_amigaos_screen_create(const struct pipe_screen_config *config);

/*
 * The pipe format with the same bytes in memory as an AmigaOS pixel format (PIXF_*), for the
 * colour buffer of a window on that screen. PIPE_FORMAT_NONE if there is none.
 */
uint32_t
virgl_amigaos_format_for_pixf(uint32_t pixf);

#endif
