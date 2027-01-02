# vividus-mesa

The Mesa side of [**Vividus virtualis**](https://github.com/orgin/vividus-virtualis): OpenGL for
AmigaOS 4 running in QEMU, drawn by the host computer's graphics card through QEMU's virtio-gpu with
virgl. This repository has Mesa's virgl driver on AmigaOS, on top of **vividus.library** (in the
vividus-virtualis repository).

The built `mesa.library` is released as **`Vividus-Mesa.lha`** on the
[releases page](https://github.com/orgin/vividus-mesa/releases). It is a test build, made from
`mesa/rig/`, and the only released `mesa.library` that works with Vividus: kas1e's has no virgl
driver and is not compatible with it. The pieces here are meant to go into a `mesa.library`.

## Installing

You need:
- AmigaOS 4.1 Final Edition, with the latest updates from Hyperion installed, in QEMU with
  `-device virtio-gpu-gl-pci` and a display with OpenGL (for example `-display sdl,gl=on`);
- Vividus: `Vividus.lha` from
  [vividus-virtualis](https://github.com/orgin/vividus-virtualis/releases). Its `vividus.library` is
  the driver underneath. Its README has the QEMU options;
- clib4.library 2.5 or newer in `LIBS:` (`development/library/misc/clib4.lha` on
  [OS4Depot](https://os4depot.net), or [clib4's releases](https://github.com/AmigaLabs/clib4/releases)).

Then, in AmigaOS:
1. Unpack `Vividus-Mesa.lha`, open its **Vividus-Mesa** drawer, double-click **Install** and choose
   **Install**. It keeps the `mesa.library` you have as `LIBS:mesa.library.kas1e` (unless that one is
   an earlier Vividus-Mesa), and asks whether OpenGL should draw in 32 bits on 16-bit screens.
2. In a Shell in that drawer, run `Tests/vgltri`. It draws a triangle, checks it pixel by pixel and
   ends with `PASSED`.

It works only on QEMU with Vividus. On a real graphics card, keep kas1e's `mesa.library`:
**Go back** in the same installer restores the one it kept. `Vividus-Mesa.guide` in the archive has
the settings, the shader cache, the known limits and troubleshooting.

Two limits to know first: on an 8-bit screen an OpenGL window needs Vividus 1.4 and shows its
picture in the screen's 256 colours (with older versions it stays grey; a 16- or 32-bit screen looks
better), and there is no multisampling.

The `main` branch holds the newest release and takes only fixes and documentation; work for the next
version goes to `develop`.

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
- `mesa/release/`: what the release archive adds to the build (the installer, `Vividus-Mesa.guide`,
  the licences, the icons), and `make_lha.sh`, which packs it.
- `library/include/`: vividus.library's SDK headers (`libraries/`, `interfaces/`,
  `proto/vividus.h`), copied from the vividus-virtualis repository, which they build against.

## Building the test mesa.library

    mesa/rig/build_rig.sh

It needs Docker (it builds in an AmigaOS 4 cross-compiler image), git, curl, `lha` (lhasa) and
`sha256sum` (on macOS, `shasum`).
- The first run fetches Mesa 26.1.5 and kas1e's `mesa.library` SDK (headers,
  `interfaces/mesa.xml`, `libGL.a`), applies `mesa/patches` and `mesa/rig/patches`, and builds.
  Later runs rebuild only what changed.
- The results land in `build/mesa-rig/dist` (`$MESA_RIG` moves the work directory):
  `mesa.library`, `static/` (the test programs with Mesa linked in) and `client/` (the same
  programs as `mesa.library` clients).
- `mesa/release/make_lha.sh` packs the build as `dist/Vividus-Mesa.lha`. It needs an `lha` that can
  create archives (lhasa only unpacks them); `LHA=` names another one.

## Licence

MIT: see `LICENSE`. The winsys and the Mesa patches are MIT, like Mesa. vividus.library's SDK
headers carry the same terms in `library/LICENSE`.

The `mesa.library` and the test programs built by `mesa/rig/build_rig.sh` contain Mesa, under
Mesa's own licences (mostly MIT, some parts under other permissive licences: Mesa's
`docs/license.rst`), and the libraries they link (clib4, zlib, the GCC runtime). Pass those
notices on with any copy of them.
