#!/bin/sh
# Builds the GL test rig: Mesa 26.1.5 with virgl, the AmigaOS winsys and the AmigaOS
# frontend, as a mesa.library with the interface of kas1e's SDK and linked statically into
# GL test programs, for AmigaOS 4 (clib4).
#
#   build_rig.sh            set up (first time) and build
#   build_rig.sh --wipe     configure again from scratch
#
# Work directory: $MESA_RIG (default build/mesa-rig in the repository). Needs docker; uses walkero's
# os4-gcc15 image plus Python's mako (Dockerfile here). Results in $MESA_RIG/dist:
# mesa.library, static/ (test programs with Mesa linked in), client/ (the same programs as
# mesa.library clients).
set -e
RIG=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$RIG/../.." && pwd)
W=${MESA_RIG:-$REPO/build/mesa-rig}
MESA=mesa-26.1.5
mkdir -p "$W"

docker image inspect mesa-os4-build >/dev/null 2>&1 ||
   docker build -q -t mesa-os4-build "$RIG" >/dev/null

# The tree is Mesa's release plus the patches (../patches, then patches/), each a commit. When
# the patch files change, the tree is made again from the release (a tree with uncommitted
# changes is left alone: build_rig.sh stops instead).
# (sha256sum on Linux, shasum -a 256 on macOS: an empty stamp would hide patch changes)
sha256() { if command -v sha256sum >/dev/null 2>&1; then sha256sum; else shasum -a 256; fi; }
series_sum() { cat "$REPO"/mesa/patches/*.patch "$RIG"/patches/*.patch | sha256 | cut -d' ' -f1; }
apply_series() {
   (cd "$W/$MESA" &&
    { git am --abort 2>/dev/null || true; } &&
    git checkout -q -f -B rig "$(git rev-list --max-parents=0 HEAD)" &&
    git -c user.name=rig -c user.email=rig@noreply.invalid am -q "$REPO"/mesa/patches/*.patch \
       "$RIG"/patches/*.patch) ||
      { echo "the patches do not apply to $MESA: see $W/$MESA (git am --show-current-patch)"; exit 1; }
   series_sum > "$W/$MESA/.git/rig-series"
}
if [ ! -d "$W/$MESA/.git" ]; then
   echo "== fetching $MESA"
   (cd "$W" && curl -sLO https://archive.mesa3d.org/$MESA.tar.xz &&
    [ "$(sha256 < $MESA.tar.xz | cut -d' ' -f1)" = 79e421c7ce18cd9e790b8375920325779f10798630bf30e0b22f1a21c8617122 ] &&
    tar xf $MESA.tar.xz) || { echo "$MESA.tar.xz: download failed or wrong checksum"; exit 1; }
   (cd "$W/$MESA" && git init -q && git add -A &&
    git -c user.name=rig -c user.email=rig@noreply.invalid commit -qm "$MESA")
   apply_series
elif [ "$(cat "$W/$MESA/.git/rig-series" 2>/dev/null)" != "$(series_sum)" ]; then
   if [ -n "$(git -C "$W/$MESA" status --porcelain --untracked-files=no)" ]; then
      echo "the patches changed, but $W/$MESA has uncommitted changes: commit or drop them first"
      exit 1
   fi
   echo "== the patches changed: applying them to $MESA again"
   apply_series
fi

# mesa.library's SDK header (mesa/mesa_defs.h, MIT) from kas1e's release
if [ ! -f "$W/kas1e/mesa/SDK/include/include_h/mesa/mesa_defs.h" ]; then
   echo "== fetching kas1e's mesa.library SDK"
   mkdir -p "$W/kas1e"
   # (no checksum: the archive changes with kas1e's releases; only its SDK is used (headers, interfaces/mesa.xml, libGL.a),
   # and the build stops below when that is missing)
   curl -sL -o "$W/kas1e/mesa.lha" https://os4depot.net/share/development/library/graphics/mesa.lha
   (cd "$W/kas1e" && lha xqf mesa.lha 'mesa/SDK/*')
   [ -f "$W/kas1e/mesa/SDK/include/include_h/mesa/mesa_defs.h" ] ||
      { echo "kas1e's mesa.lha has no mesa/SDK/include/include_h/mesa/mesa_defs.h"; exit 1; }
fi

cp "$RIG/cross-os4.ini" "$RIG/os4compat.h" "$W/"
# MESA_RIG_OPT replaces the optimisation flags (default -O2), e.g. "-O3 -mcpu=750"
if [ -n "${MESA_RIG_OPT:-}" ]; then
   opt=$(printf "'%s', " $MESA_RIG_OPT)
   sed "s/'-O2', /${opt}/g" "$W/cross-os4.ini" > "$W/cross-os4.ini.new" && mv "$W/cross-os4.ini.new" "$W/cross-os4.ini"
fi
run() {
   docker run --rm -u "$(id -u):$(id -g)" -v "$W:/work" -v "$REPO:/vgpu:ro" \
      -w /work/$MESA mesa-os4-build "$@" < /dev/null
}
if [ ! -f "$W/build-os4/build.ninja" ] || [ "$1" = "--wipe" ]; then
   echo "== configuring"
   run meson setup /work/build-os4 --cross-file /work/cross-os4.ini --wipe \
      -Dplatforms= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dllvm=disabled \
      -Dgallium-drivers=virgl -Dvulkan-drivers= -Dopengl=true -Dgles1=disabled \
      -Dgles2=enabled -Dshared-glapi=enabled -Dvideo-codecs= -Dzstd=disabled \
      -Dexpat=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dlmsensors=disabled \
      -Dbuild-tests=false -Dtools= -Dshader-cache=enabled -Dzlib=enabled -Dbuildtype=release \
      -Ddefault_library=static > "$W/configure.log"
fi
echo "== building (log: $W/build.log)"
# MESA_RIG_JOBS limits the parallel compiles (default 4; a full -j of Mesa needs a lot of RAM)
run ninja -j "${MESA_RIG_JOBS:-4}" -C /work/build-os4 > "$W/build.log" 2>&1 || { tail -30 "$W/build.log"; exit 1; }
mkdir -p "$W/dist/static" "$W/dist/client"
for t in vgltri vglread vgltex; do
   run ppc-amigaos-strip -o /work/dist/static/$t /work/build-os4/src/gallium/targets/amigaos/$t
done

echo "== linking mesa.library"
K=/work/kas1e/mesa/SDK
run sh /vgpu/mesa/rig/library/link_library.sh $K/include/interfaces/mesa.xml /work/lib > "$W/library.log" 2>&1 ||
   { tail -30 "$W/library.log"; exit 1; }
cp "$W/lib/mesa.library" "$W/dist/"

echo "== library clients (newlib, kas1e's libGL.a)"
for t in vgltri vglread vgltex; do
   run ppc-amigaos-gcc -mcrt=newlib -O2 -Wall -DMESA_LIBRARY_CLIENT -I$K/include/include_h \
      -I$K/local/common/include -o /work/dist/client/$t \
      /work/$MESA/src/gallium/targets/amigaos/$t.c $K/local/common/lib/libGL.a -lauto
done
ls -lR "$W/dist"
