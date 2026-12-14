/*
 * Copyright 2026 the Vividus virtualis authors
 * SPDX-License-Identifier: MIT
 *
 * The rig's mesa.library: shared between mesa_library.c and the generated mesa_stubs.c.
 */
#ifndef MESA_LIBRARY_H
#define MESA_LIBRARY_H

#include <exec/exec.h>
#include <exec/interfaces.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <mesa/mesa_defs.h>

/* OpenGL ES 1 type the interface uses; not in desktop GL headers */
typedef int GLclampx;

struct Window;
struct BitMap;

/* Every GL call and lifecycle call runs under one library lock, with the calling task's
 * context made current first (Mesa keeps one current context, in plain globals here). */
void mesa_enter(void);
void mesa_leave(void);

struct mesa_proc {
   const char *name;
   void *entry;
};

extern const char *const mesa_gl_names[];
extern void *mesa_gl_entry[];
extern const struct mesa_proc mesa_procs[];
extern const unsigned mesa_proc_count;
extern const APTR mesa_main_vectors[];

uint32 mesa_iface_Obtain(struct Interface *Self);
uint32 mesa_iface_Release(struct Interface *Self);

#endif
