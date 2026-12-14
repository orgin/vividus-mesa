# vividus-mesa

The Mesa side of **Vividus virtualis**: OpenGL for AmigaOS 4 running in QEMU, drawn by the host
computer's graphics card through QEMU's virtio-gpu with virgl. This repository has Mesa's virgl
driver on AmigaOS, on top of **vividus.library** (in the vividus-virtualis repository).

No released `mesa.library` has this yet: kas1e's `mesa.library` has no virgl driver and is not
compatible with Vividus. The pieces here are meant to go into a `mesa.library`. The test
mesa.library in `mesa/rig/` is the only one so far that works with Vividus.

## What is here

- `mesa/src/gallium/winsys/virgl/amigaos/`: the virgl winsys for AmigaOS over vividus.library.
- `mesa/patches/`: fixes for Mesa 26.1.5's virgl driver on big-endian PowerPC, where AmigaOS
  runs. The host reads virgl commands and resource contents in little-endian order. The patches
  apply with `git am` on the `mesa-26.1.5` tag.
- `mesa/README.md`: the winsys and each patch in detail.
- `mesa/rig/`: a test `mesa.library` and test programs.
  - The library is Mesa 26.1.5 with only the virgl driver, the winsys and an AmigaOS frontend.
    It has the interface of kas1e's `mesa.library` (generated from his `interfaces/mesa.xml`),
    so programs built for his library run on it unchanged.
  - The GL test programs (`vgltri`, `vglread`, `vgltex`) have Mesa linked in.
  - `mesa/rig/README.md` describes the build, the library and the tests.
- `library/include/`: vividus.library's SDK headers (`libraries/`, `interfaces/`,
  `proto/vividus.h`), copied from the vividus-virtualis repository, which they build against.

## Building the test mesa.library

    mesa/rig/build_rig.sh

It needs Docker (it builds in an AmigaOS 4 cross-compiler image), git, curl, `lha` (lhasa) and
`sha256sum`.
- The first run fetches Mesa 26.1.5 and kas1e's `mesa.library` SDK (headers,
  `interfaces/mesa.xml`, `libGL.a`), applies `mesa/patches` and `mesa/rig/patches`, and builds.
  Later runs rebuild only what changed.
- The results land in `build/mesa-rig/dist` (`$MESA_RIG` moves the work directory):
  `mesa.library`, `static/` (the test programs with Mesa linked in) and `client/` (the same
  programs as `mesa.library` clients).

## Running

You need:
- AmigaOS 4.1 on QEMU's AmigaOne with `-device virtio-gpu-gl-pci`;
- vividus.library, in `LIBS:` or in the Kickstart;
- clib4.library 2.5 or newer.

The vividus-virtualis repository has the library, its test program (vividustest), the graphics
card driver (vividus.chip) and the QEMU options.

## Licence

MIT: see `LICENSE`. The winsys and the Mesa patches are MIT, like Mesa. vividus.library's SDK
headers carry the same terms in `library/LICENSE`.

The `mesa.library` and the test programs built by `mesa/rig/build_rig.sh` contain Mesa, under
Mesa's own licences (mostly MIT, some parts under other permissive licences: Mesa's
`docs/license.rst`), and the libraries they link (clib4, zlib, the GCC runtime). Pass those
notices on with any copy of them.
