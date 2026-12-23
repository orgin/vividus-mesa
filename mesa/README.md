# virgl for mesa.library

The Mesa side of the virtio-gpu driver for AmigaOS 4 on QEMU, against **Mesa 26.1.5** (the
version of `mesa.library` 1.2). It goes with `vividus.library` (in the vividus-virtualis
repository; its SDK headers are in `../library/include`). The winsys and the patches have run
inside Mesa 26.1.5 on the guest, in the test setup in `rig/` (Mesa built with them for AmigaOS 4,
clib4). `rig/` also builds them into the `mesa.library` that Vividus-Mesa releases. Building them
into kas1e's `mesa.library` is up to its owner.

## The pieces

| Path | What | State |
|---|---|---|
| `src/gallium/winsys/virgl/amigaos/` | The virgl winsys over `vividus.library`: `virgl_amigaos_winsys.c/.h`, `virgl_amigaos_public.h`, a `meson.build` sketch | Runs inside Mesa on the guest: GLES and desktop GL contexts at the level the host's OpenGL allows |
| `patches/0001..0015` | Big-endian fixes to the virgl gallium driver, and (0007) BGRA vertex arrays through `u_vbuf` (`git am` on the `mesa-26.1.5` tag) | Tested inside Mesa on the guest |

### Winsys

Modelled line by line on Mesa's Linux winsys (`../drm/virgl_drm_winsys.c`); each ioctl there is
a library method here (table in the file header). Differences:

- Resources: `CreateResource` allocates the backing, attaches it and attaches the resource to
  the context; `MapResource` returns the backing (always mapped).
- Fences: the library's 64-bit fence ids (`Submit` returns one, `WaitFence` waits);
  `supports_fences` is 0 because there are no fence file descriptors.
- Not used or not available: blob resources / coherent mappings (`supports_coherent` 0; the
  library has blob resources since 1.9, for vividus.chip), sharing resources between processes
  (flink, dma-buf), fence fds.
- Byte order: the winsys writes the resource handles it emits into the stream little-endian
  (`emit_res`) and swaps the capability set after `GetCaps` (its fields are 32-bit, except
  the renderer name, which is bytes and is swapped back).
- Presentation: `flush_frontbuffer` (what `MesaSwapBuffers` reaches through
  `pipe_screen::flush_frontbuffer`) takes a `struct virgl_amigaos_drawable` (RastPort + x, y) as
  `winsys_drawable_handle` and calls the library's `PresentToRastPort` (with library 1.3 or newer
  `PresentToRastPortAsync`, which returns once the copy is queued): the host reads the colour
  buffer straight into a bitmap in video memory, which is blitted to the RastPort (no CPU copy).
  Where vividus.chip shares the board's memory with the host (`blob=true`), the library has the host
  GPU write the frame into a composited window's off-screen bitmap instead.
  This needs the colour buffer in the RastPort's pixel format; `virgl_amigaos_format_for_pixf()`
  gives it (R5G6B5PC -> B5G6R5_UNORM, B8G8R8A8, A8R8G8B8, R8G8B8A8). Any other format (24-bit,
  and A8B8G8R8, which virglrenderer cannot render to in its core profile context) falls back to
  a readback into the backing plus `WritePixelArray`.

Entry point: `virgl_amigaos_screen_create(config)`, NULL when there is no virtio-gpu with 3D,
so the caller can try RadeonSI next.

### Big-endian patches

| Patch | Fixes |
|---|---|
| 0001 | `virgl_encoder_write_dword/qword` store little-endian; new `virgl_encoder_write_raw_dword` for data already in host order. This alone covers almost every command (handles, enums, floats, boxes, transfers). Shader text and strings (`write_block`) are bytes and need nothing (checked on the host with hand-written TGSI). |
| 0002 | `virgl_endian.h`: the unit to swap for a pipe format (channel size of array formats, block size of packed ones, none for 8-bit channels and compressed formats) and a box conversion. No-op on little-endian. |
| 0003 | Constant buffers (were a raw `memcpy` of 32-bit values) written word by word; `CLEAR_TEXTURE`'s texel converted with 0002 and copied raw. |
| 0004 | Host-written `virgl_host_query_state` and `virgl_memory_info` read as little-endian. |
| 0005 | Resource contents (textures, buffers, indices) in the host's byte order; see below. |
| 0006 | Performance: a read-only map of a buffer the GPU never wrote returns a copy in the CPU's order, without waiting for the GPU and without swapping the guest copy in place and back (`u_vbuf` does this on every draw that converts vertex data). |
| 0007 | `st` and `u_vbuf`: `EXT_vertex_array_bgra` when the driver cannot fetch BGRA vertex data but `u_vbuf` converts every draw anyway (virgl on big-endian CPUs). Without it desktop GL stops at 3.1, core and compatibility. Touches `state_tracker/st_extensions.c` and `util/u_vbuf.c`, not virgl. New 2026-11-24. |
| 0008 | The index widening of 0005 reads current contents: 8- and 16-bit indices from a buffer whose guest copy is stale (a write through a staging buffer, a copy, a GPU write) are read back through a `PIPE_MAP_READ` map; indices past the buffer's end are not read; 32-bit indices are bound as they are; indirect draws with 8/16-bit indices go through `util_draw_indirect`. New 2026-11-30. |
| 0009 | A buffer map widened to whole words keeps the bytes around the range: it no longer discards its range (those bytes came from a staging buffer that never held them), and a widened write-only map with explicit flushes swaps its whole box. New 2026-11-30. |
| 0010 | Query results read through a buffer map (older hosts) are in the CPU's order: 0004 swapped them once more. New 2026-11-30. |
| 0011 | `virgl_clear_depth_stencil`: the depth double's low word first (on big-endian a `memcpy` sent the high word first: 1.0 arrived as ~5e-315). New 2026-12-13. |
| 0012 | The index widening of 0005/0008 maps the primitive-restart index to 0xFFFFFFFF (GLES hosts restart only at the all-ones 32-bit index), and reads an aligned 16-bit index with one word load. New 2026-12-13. |
| 0013 | Buffers the host reads byte-wise: buffer sampler views and images only in whole-word formats where `st` asks (its own PBO texels), and buffer copies that are not whole words on the CPU (a whole odd-sized buffer with the width rounded up). A program's own 8/16-bit texture or image buffer stays a known limit. New 2026-12-13. |
| 0014 | Performance: a map with `PIPE_MAP_DISCARD_RANGE` no longer swaps the old contents in first, and `glBufferSubData` of whole words is merged into a queued transfer again. New 2026-12-13. |
| 0015 | The guest storage of a buffer is rounded up to whole 32-bit words, as the buffer on the host is. Without it the upload of a whole buffer whose size is not a multiple of 4 (an odd number of 16-bit indices, for example) reached past the storage: virglrenderer refused it (`IOV data size exceeds resource capacity`) and ignored the context's later commands, so the window stayed black. New 2026-12-24. |

## Resource contents (patch 0005)

The host reads and writes the guest copy of a resource (backing or staging memory) as
little-endian data in the resource's format. Patch 0005 keeps that memory in host order,
except while the CPU has a region mapped, when it is in CPU order:

- `virgl_resource_transfer_map` swaps the mapped region to CPU order when its contents
  matter (reads; buffers unless the whole resource is discarded); `virgl_buffer_transfer_unmap`
  and `virgl_texture_transfer_unmap` swap it back before anything goes to the host.
- Textures swap per texel unit (`virgl_format_swap_unit`, patch 0002): nothing for 8-bit
  channels, 2 bytes for RGB565, 4 for 32-bit packed formats and depth/stencil, and so on.
- Buffers have no format, so they swap 32-bit words. They are mapped in whole words and
  created on the host rounded up to 4 bytes, and so is the guest storage behind them (0015); the
  transfer queue's "extend buffer" shortcut is off. Only vertex formats whose words come out
  right are reported (32-bit channels or one 32-bit packed value), so `u_vbuf` converts the rest
  (for example `GLubyte` colours), and vertex input alignment is 4 bytes.
- 8- and 16-bit indices are widened to 32-bit indices in `virgl_draw_vbo` (from the buffer's
  guest copy, undoing the word swap, or from user memory), so the host never reads them.
  Uniform buffers are 32-bit words already.

Tested inside Mesa on the guest: RGBA8 and RGB565 textures and sub-image updates, 16-bit
indices from buffers (also at offsets), 8-bit indices from memory, 8-bit vertex colours,
`glBufferSubData` at odd offsets, whole buffers of 33, 13, 6 and 3 bytes, transform
feedback read back by the CPU (also from an unaligned offset), `GL_DOUBLE` and `GL_SHORT`
client arrays, readback of RGB565 and 32-bit colour buffers. Not covered yet: texture buffer
objects with 8- or 16-bit formats.
Streaming uploads (`u_upload_mgr`'s write-only maps with explicit flushes) only swap the
flushed ranges. `mesa.library`'s own
RadeonSI swapping may suggest a better scheme; this one is self-contained in the virgl
driver.

## Test setup

- QEMU with `-device virtio-gpu-gl-pci` and a GL display (`-display egl-headless`, or
  `sdl,gl=on` with a window). The AmigaOS display is the sm501 or vividus.chip's screen.
- `vividus.library` in LIBS:, `vividustest` to check the device and the library
  (`vividustest caps|clear|tri|tex|stress|present`).
- Known QEMU trap: a guest-side device reset can deadlock QEMU (seen up to 11.2-rc1; the code in
  11.2.0 is the same). The library avoids it: it takes a live device over with a queue reset.
