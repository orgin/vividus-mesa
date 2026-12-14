#!/bin/sh
# Links the rig's mesa.library from the Mesa build (run inside the build image, from the
# work directory: /work). Usage: link_library.sh <mesa.xml> <out dir>
set -e
XML=$1
OUT=$2
L=/vgpu/mesa/rig/library
B=/work/build-os4
mkdir -p "$OUT/crt"
python3 "$L/gen_stubs.py" "$XML" "$OUT/mesa_stubs.c"
CFLAGS="-mcrt=clib4 -O2 -Wall -include /work/os4compat.h -I$L -I/work/mesa-26.1.5/src/gallium/frontends/amigaos
 -I/work/mesa-26.1.5/include -I/work/kas1e/mesa/SDK/include/include_h -I/vgpu/library/include"
ppc-amigaos-gcc $CFLAGS -c -o "$OUT/crt/crtbegin.o" "$L/crt/crtbegin.c"
ppc-amigaos-gcc $CFLAGS -c -o "$OUT/crt/crtend.o" "$L/crt/crtend.c"
ppc-amigaos-gcc $CFLAGS -c -o "$OUT/mesa_library.o" "$L/mesa_library.c"
ppc-amigaos-gcc $CFLAGS -Wno-unused-function -c -o "$OUT/mesa_stubs.o" "$OUT/mesa_stubs.c"
WRAP=""
for f in malloc free calloc realloc memalign aligned_alloc posix_memalign strdup strndup \
         asprintf vasprintf atexit; do
   WRAP="$WRAP -Wl,--wrap=$f"
done
ppc-amigaos-g++ -mcrt=clib4 -nostartfiles -o "$OUT/mesa.library.debug" \
   "$OUT/crt/crtbegin.o" "$OUT/mesa_library.o" "$OUT/mesa_stubs.o" \
   -Wl,--start-group \
   $B/src/gallium/frontends/amigaos/libstamigaos.a \
   $B/src/gallium/winsys/virgl/amigaos/libvirglamigaos.a \
   $B/src/gallium/winsys/virgl/common/libvirglcommon.a \
   $B/src/gallium/drivers/virgl/libvirgl.a \
   $B/src/mesa/libmesa.a \
   $B/src/mesa/glapi/shared-glapi/libglapi.a \
   $B/src/gallium/auxiliary/libgallium.a \
   $B/src/gallium/auxiliary/libgalliumvl_stub.a \
   $B/src/compiler/glsl/libglsl.a \
   $B/src/compiler/glsl/glcpp/libglcpp.a \
   $B/src/compiler/spirv/libvtn.a \
   $B/src/compiler/nir/libnir.a \
   $B/src/compiler/libcompiler.a \
   $B/src/util/libxmlconfig.a \
   $B/src/util/libmesa_util.a \
   $B/src/util/libmesa_util_simd.a \
   $B/src/util/blake3/libblake3.a \
   $B/src/c11/impl/libmesa_util_c11.a \
   -Wl,--end-group \
   $WRAP -Wl,-u,pthread_mutexattr_init,-u,pthread_mutexattr_settype,-u,pthread_mutexattr_destroy \
   -athread=native -lpthread -lz -latomic -lm \
   "$OUT/crt/crtend.o"
ppc-amigaos-strip --strip-all -R .comment -o "$OUT/mesa.library" "$OUT/mesa.library.debug"
ls -l "$OUT/mesa.library"
