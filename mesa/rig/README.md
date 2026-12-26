# GL test rig

A test setup: Mesa 26.1.5 with the virgl driver, the AmigaOS winsys and an AmigaOS
frontend, built two ways:

- linked **statically** into GL test programs;
- as a **`mesa.library`** with the interface of kas1e's `mesa.library` SDK (same vector order,
  generated from his `interfaces/mesa.xml`), so programs built for his library, such as his
  glmark2, FixedGL and Shadertoy builds, run on virgl unchanged.

It exists to run the winsys and the big-endian patches inside a real Mesa on the guest, with
real GL programs, so that they are tested before they go into a mesa.library. Its `mesa.library` is
what Vividus-Mesa releases (`Vividus-Mesa.lha`): a **test build**, for QEMU with Vividus only.
kas1e's released `mesa.library` has no virgl driver and is not compatible with Vividus.

## What is in it

| Path | What |
|---|---|
| `build_rig.sh` | Fetches Mesa 26.1.5, applies all of `../patches` and then `patches` (again whenever the patch files change: a tree with uncommitted changes stops it instead), fetches kas1e's `mesa.library` SDK (headers, `interfaces/mesa.xml`, `libGL.a`) from his release, configures and builds in Docker |
| `patches/0001` | Mesa's util code built for AmigaOS 4 with clib4 (OS detection, AltiVec from exec.library, no `open_memstream`, ...) |
| `patches/0002` | Builds the AmigaOS winsys instead of the drm and vtest winsys |
| `patches/0003` | `frontends/amigaos`: the lifecycle calls of `mesa.library`'s SDK (`MesaCreateWindowDrawable`, `MesaCreateContext`, `MesaMakeCurrent`, `MesaSwapBuffers`, `MesaGetProcAddress`, ...) over the state tracker, modelled on the Haiku frontend; `targets/amigaos`: the test programs |
| `patches/0004` | `util/simple_mtx` on AmigaOS as an atomic word (the `mtx_t` fallback went through clib4's `pthread_once` on every lock) |
| `patches/0005` | `tgsi_dump`: the text dump formats its tokens without `vsnprintf` (one call per token; slow in clib4). Not AmigaOS-specific |
| `patches/0006` | Test rig only: per-frame counters (`ENV:MESA_RIG_STATS`) and the `ENV:MESA_RIG_NO_ERROR` switch |
| `patches/0007` | The shader disk cache on AmigaOS (see "The library") |
| `patches/0008` | Test rig only: the allocator's counts in the `MESA_RIG_STATS` output |
| `patches/0009` | Winsys: asynchronous present (`PresentToRastPortAsync`) when `vividus.library` is 1.3 or newer; the same change is in `../src` |
| `patches/0010` | Winsys: the host's feature flags (`caps.v1.bset`, 1-bit bitfields) read in big-endian bit order; before, every flag read its mirror (timer queries, occlusion queries and tessellation missing, colour clamping and stipple wrongly present). Same change in `../src` |
| `patches/0011` | `vgltex`: a GL 3.3 compatibility context (7c) and a `GL_BGRA` colour array (9c); prints the GL 3.3 extensions that are missing |
| `patches/0012` | Frontend: the nearest drawable format instead of refusing (status 5); the library's requests in the debug log; no A8B8G8R8 colour buffers (same change in `../src`) |
| `patches/0013` | The library's new names (`vividus.library`, Vividus virtualis) |
| `patches/0014` | Frontend: a resized window gets textures of its new size (the framebuffer state is made dirty when the size changed, not only the drawable's stamp) |
| `patches/0015` | Frontend: the present cut to the window's inner size as it is at the present (the frame drawn before a shrink no longer covers the new borders) |
| `patches/0016` | Shader cache (patch 0007): the program's drawer named in full when the cache is made (`PROGDIR:` is each caller's own, and one screen then served every program), and the size count starts at what is on disk (the size limit never applied across runs) |
| `patches/0017` | Winsys: the debug log says why resource flags reach the host |
| `patches/0018` | Winsys: the shared session is marked as the library's own (vividus.library 1.29 reclaims sessions of crashed programs, not this one) |
| `patches/0019` | `vgltex`: whole buffers of 33, 13, 6 and 3 bytes, filled, drawn from and filled again while in use (11; see `../patches/0015`) |
| `patches/0020` | Frontend: a screen, and with it a context on the host, for each program (see "Each program on its own") |
| `patches/0021` | Shader cache (patch 0007): its index in memory is freed with the screen (2 MB stayed behind each time the last GL program ended) |
| `library/` | The library: `mesa_library.c` (resident, start-up, allocator, lock), `gen_stubs.py` (the interface's 1301 GL methods from `mesa.xml`), `crt/` (constructor list ends), `link_library.sh` |
| `cross-os4.ini`, `os4compat.h`, `Dockerfile` | Meson cross file, a forced include (`uint`, `ushort`), the build image (walkero's os4-gcc15 plus Python's mako, PyYAML and packaging) |

The frontend uses the types and tags of `mesa/mesa_defs.h` from kas1e's SDK, so a program
written against `mesa.library` uses the same calls here (statically linked instead of
through `IMesa`).

## Building

```
mesa/rig/build_rig.sh
```

The work directory is `$MESA_RIG` (default `build/mesa-rig` in the repository); the stripped
programs land in `$MESA_RIG/dist` (each about 22 MB: all of Mesa is inside). Copy them to the
guest; they need `vividus.library` (the vividus-virtualis repository).
`MESA_RIG_OPT` replaces the optimisation flags (default `-O2`), e.g. `"-O3 -mcpu=750"`.

## The library

- **C runtime:** clib4. clib4 finds its per-process data through the calling process; programs
  that are not clib4 programs (kas1e's are newlib) get its shared fallback data, so the library
  works for both. Memory goes through the library's own allocator (`--wrap=malloc` and
  friends, exec memory owned by the library), so Mesa's global state does not belong to
  whichever program called first; foreign pointers are freed through clib4.
- **Threads:** one library lock around every call. Thread-local storage is compiled out
  (`os4compat.h`): Mesa's current context is a plain global, and before each call the calling
  task's context (from its `MesaMakeCurrent`) is made current again if another task ran last.
- **`MesaGetProcAddress`** returns the library's raw wrappers (lock, bind, call), sorted by
  name; programs call them directly.
- **Each program on its own** (1.106): when the host refuses one command, virglrenderer ignores
  everything the same context sends afterwards. All programs used to share one context, so one
  refused command froze every running GL program, and new ones drew wrongly until the last had
  ended. Now the frontend makes a Gallium screen, and with it a context on the host, at a
  program's first drawable and closes it with its last drawable or context. A program that ends
  without cleaning up leaves its screen behind; from eight screens on, or when the host has no
  room for another context, those of ended programs are closed. The library tells who is calling
  (`mesa_owner_*` in `mesa_library.c`; the commands of a Shell run in one process and are told
  apart by `cli_Module`). What remains: a program that crashes inside a GL call keeps the
  library's lock, so every GL program waits; when a program ended without closing the library and
  the next command in the same Shell is loaded at the same address, the two share a screen;
  threads that each made a drawable have a screen each, and a drawable that two of them draw
  into in turn loses its picture at every turn; screens nobody closed stay behind when the
  library is expunged.
- **Constructors:** `crt/crtbegin.c` and `crt/crtend.c` bracket `.ctors` (the linker script
  puts files named so first and last); `.init_array` runs too.
- Version 1.106, id string `mesa.library 1.106 (25.12.2026) virgl test rig` (1.106: patches 0020 and 0021, a screen for each program and the cache's index freed; 1.105: `../patches/0015` and patch 0019, buffers whose size is not a multiple of 4; 1.104: `../patches/0011..0014`, patches 0017 and 0018, the shared session marked as the library's (vividus.library 1.29 reclaims sessions of crashed programs), and `mesa_enter` takes the calling task from the lock instead of `FindTask`; 1.103: `../patches/0008..0010`, patch 0016, and in `library/mesa_library.c` a task's binding is dropped when the task has ended (a new task at its address got its dead context) and `calloc` checks its multiplication; 1.102: patch 0015, the present cut to the window; 1.101: patch 0014, resized windows; 1.100: patches 0012 and 0013; 1.98: `../patches/0007`, patches 0010 and 0011: desktop GL compatibility contexts at the host's level instead of 3.1; 1.97: patch 0009).
  Expunged only when nobody has it open (`Avail FLUSH`), without tearing down Mesa (its memory stays behind);
  the library lock (a system semaphore) and the libraries it opened are freed.
- Needs `vividus.library` (1.3 or newer for the asynchronous present).
- `ENV:MESA_RIG_STATS=1`: every 2 seconds, per frame, to the debug buffer
  (`DumpDebugBuffer`): frame rate, draws, `u_vbuf` conversions, index widening, waits,
  fence waits and who waited, readbacks, swapped bytes, submits, and the time spent inside
  the library, in busy checks, widening and swapping. Read again every 2 seconds, so it can
  be switched on while a program runs.
- **Shader disk cache** (`patches/0007`, as in kas1e's mesa.library 1.2): compiled shaders
  are kept in `PROGDIR:mesa_shader_cache` (Mesa's `MESA_SHADER_CACHE_DIR`,
  `MESA_SHADER_CACHE_DISABLE`, `MESA_SHADER_CACHE_MAX_SIZE` work; `RAM:` style paths are
  fine). The library's build stamp is part of the key, so another build never reuses old
  entries. On AmigaOS the index lives in memory (clib4 cannot map a file shared, so the size
  for eviction is counted per program), entries are written at once without Mesa's writer
  thread, and without `flock` (see "What it found").
- **Memory:** blocks of up to 1 KB (16-byte alignment) come from free lists per 16-byte size
  class, carved from 64 KB chunks; larger or more aligned blocks get their own
  `AllocVecTags`. The lists are guarded by the library lock (a caller inside a GL call holds
  it already). Chunks are never given back. `ENV:MESA_RIG_SLOW_ALLOC=1` at library load:
  every block from `AllocVecTags` as before 1.95. `MESA_RIG_STATS` adds a line with the
  allocations per frame (`patches/0008`).
- **`atexit`** is wrapped: Mesa's clean-up handlers are kept and never run (see "What it
  found").
- `ENV:MESA_RIG_NO_ERROR=1`: contexts without GL error checking (`KHR_no_error`).
- `ENV:MESA_RIG_RGB8=1`: 32-bit colour buffers on any screen; on a 16-bit screen the host GPU
  converts each frame into the screen's format when it is presented (a blit). glmark2's
  validation needs it on a 16-bit screen, whose RGB565 rounding exceeds its 1% tolerance.

## Test programs

| Program | Checks |
|---|---|
| `vgltri [frames]` | GLES 2 context, shaders, a vertex buffer: one triangle, checked pixel by pixel with `glReadPixels`, then frames presented for the frame rate |
| `vglread` | Clears to known colours and prints the raw bytes `glReadPixels` returns |
| `vgltex` | Byte order of resource contents: RGBA8 and RGB565 textures, `glTexSubImage2D`, `GLushort` indices from a buffer (also at an offset), `GLubyte` indices from memory, `GLubyte` colours from a VBO, `glBufferSubData` at odd offsets, and a desktop GL context drawing with `glBegin`/`glEnd` |

`vgltex` also checks (8) transform feedback read back by the CPU, at an unaligned map range
too, (9) `GL_DOUBLE` and `GL_SHORT` vertex arrays, and (11) whole buffers of 33, 13, 6 and 3 bytes.
If (11) fails, the host ignores everything the library sends after it: reboot before other GL
programs.

Beyond these, the rig runs kas1e's builds of glmark2 (including `--validate`), FixedGL and the
Shadertoy examples unchanged, as `mesa.library` clients.

## Performance

TCG emulates the G3, so every guest instruction counts, while the host GPU is mostly idle.
Profiles come from stack samples of the guest, counters from `MESA_RIG_STATS`.

| Change | Why |
|---|---|
| TGSI text dump without `vsnprintf` (`patches/0005`) | virgl sends every shader as TGSI text, and `vsnprintf` is slow in clib4: scenes with many shaders start far sooner |
| `simple_mtx` as an atomic word (`patches/0004`) | clib4's pthread mutexes cost a library call each: fewer calls per draw |
| Read-only buffer maps without waiting (`../patches/0006`) | `u_vbuf` reads static vertex buffers on every draw |
| Free lists for small blocks | `AllocVecTags`/`FreeVec` are slow under emulation |
| Shader disk cache (`patches/0007`) | without it, every start compiles all shaders again |

`-O3 -mcpu=750` made no measurable difference, so `-O2` stays.

**Presenting:** each swap copies the frame out of the host GPU into a bitmap in video memory
(`TRANSFER_FROM_HOST_3D`) and blits it into the window. With vividus.library 1.3 or newer the
swap returns once that is queued. On a vividus.chip screen without compositing (a full-screen
program's own screen, for example) the library presents straight into the screen instead. In a
composited window, when vividus.chip shares the board's memory with the host (`blob=true`), the
host GPU writes the frame into the window's own bitmap, and the compositor draws it.

What is left is mostly outside the library:
- SDL3's `OS4_Mesa_SwapWindow` calls `glFinish` before `MesaSwapBuffers`, which waits for the
  host every frame; reported to SDL.
- `glBufferData` on every frame creates and destroys host resources.


## What it found

Things the rig showed that a compile alone could not:

- Mesa's AltiVec probe runs an AltiVec instruction and catches SIGILL. AmigaOS has no
  SIGILL, so on a G3 the program crashed. The rig asks exec.library (`GCIT_VectorUnit`).
- clib4's pthread functions are weak references in Mesa's C11 threads and were not pulled
  from `libpthread.a`; the link forces them in.
- The capability set's renderer name was swapped with the 32-bit fields
  (`grivN( lIDIVeG ...`). It is bytes; fixed in the winsys.
- Resource contents: `../patches/0005`. On a 16-bit screen
  the colour buffer is RGB565, whose 16-bit texels read back byte-swapped before it.
- Streaming uploads (`u_upload_mgr`: write-only maps with explicit flushes, up to 1 MB) were
  swapped whole at map and unmap; only the flushed ranges need it.
- **The reload crash** (fifth load, ramlib DSI inside SetPatch): clib4's pthread start-up
  (`__pthread_init_func`, linked into the library and run with its constructors) takes three
  signals from the loading task, ramlib, on every load and never frees them. After four loads
  ramlib had none left, clib4 could not make its message port and called `OpenDevice` with a
  NULL request, which SetPatch's `OpenDevice` patch wrote through. Since 1.96 `libInit` frees
  the signals the constructors took.
- **`Avail FLUSH` unloads nothing** on the QEMU AmigaOne, not even unused system libraries,
  right after a boot too. `libflush` (in the vividus-virtualis repository, `tools/libflush`)
  unloads named libraries with `RemLibrary`. The expunge must not close clib4 (it runs in the
  caller under Forbid: from a newlib program clib4's close waited forever, from a clib4
  program it took that program's stdio away), so the library opens clib4 once and keeps it,
  with the lock, in a public semaphore across reloads. The code and data stay loaded after an
  expunge, until a reboot: clib4's start-up leaves an exit hook in clib4's shared data and an
  open timer request pointing into it.
- **The second client crashed** (DSI in `_mesa_format_matches_format_and_type`) once the
  first had exited: Mesa registers clean-up handlers with `atexit()`, and clib4 attached them
  to the calling program, so the first client's exit freed globals (format tables, ...) the
  still-loaded library went on using. `atexit` is wrapped since 1.93.
- clib4 keeps a lock on the directory of every `flock`ed file and loses it when the file is
  renamed while locked (Mesa's cache writes `x.tmp`, locks it, renames it): every cache
  directory stayed "in use" until a reboot. The cache does without `flock` since 1.94.
- Mesa's cache writer thread, started inside the library, was gone after the client's CTRL-C,
  and the client's exit then waited for it forever (`util_queue_finish`). Entries are written
  at once since 1.92.
- glmark2 crashed in Intuition after Seascape was stopped with CTRL-C: Seascape exits without
  closing its window and frees the title. Close Shadertoy programs with the close gadget.

Open:
- Static VBOs with formats `u_vbuf` converts are read back and swapped on every draw; a
  converted copy could be kept until the buffer changes.
- Texture buffer objects with 8- or 16-bit formats would be swapped in 32-bit words.
