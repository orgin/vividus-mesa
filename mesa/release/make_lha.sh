#!/bin/bash
# mesa/release/make_lha.sh: packs the release archive Vividus-Mesa.lha (in dist/, or $OUT_DIR)
# from the test mesa.library build (mesa/rig/build_rig.sh, $MESA_RIG) and the files in
# mesa/release/. $LHA names the lha program (default: lha).
#
# Layout:
#   Vividus-Mesa/                  drawer (+ icon)
#     Install (+ icon)               AmigaOS Installation Utility script
#     Vividus-Mesa.guide (+ icon)    AmigaGuide manual
#     LICENSE (+ icon)               MIT: the Vividus parts
#     Libs/mesa.library              $MESA_RIG/dist
#     Tests/vgltri, vgltex, vglread  $MESA_RIG/dist/client (mesa.library clients)
#     Licences/Mesa.txt, clib4.txt, OpenLibm.txt, zlib.txt   what mesa.library contains
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
LHA="${LHA:-lha}"
MESA_RIG="${MESA_RIG:-$ROOT/build/mesa-rig}"
OUT_DIR="${OUT_DIR:-$ROOT/dist}"
mkdir -p "$OUT_DIR" && OUT_DIR="$(cd "$OUT_DIR" && pwd)"   # absolute: lha runs in the stage folder
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT

mesa="$MESA_RIG/dist/mesa.library"
tests="vgltri vgltex vglread"
for f in "$mesa" "$ROOT/LICENSE"; do
	[ -f "$f" ] || { echo "missing: $f (mesa/rig/build_rig.sh builds mesa.library)" >&2; exit 1; }
done
for t in $tests; do
	[ -f "$MESA_RIG/dist/client/$t" ] || { echo "missing: $MESA_RIG/dist/client/$t" >&2; exit 1; }
done
# the rig's library (its id string), not some other mesa.library (not grep -q: under pipefail
# it ends the pipe early and the status hides the match)
strings "$mesa" | grep 'mesa\.library 1\.[0-9]* (.*) virgl test rig' > /dev/null ||
	{ echo "$mesa is not the rig's mesa.library" >&2; exit 1; }

D="$STAGE/Vividus-Mesa"
mkdir -p "$D/Libs" "$D/Tests" "$D/Licences"
cp "$mesa" "$D/Libs/"
for t in $tests; do cp "$MESA_RIG/dist/client/$t" "$D/Tests/"; done
cp "$HERE/Install" "$D/"
# Amiga text: ISO-8859-1, LF line ends
iconv -f UTF-8 -t ISO-8859-1 "$HERE/Vividus-Mesa.guide" > "$D/Vividus-Mesa.guide"
iconv -f UTF-8 -t ISO-8859-1 "$ROOT/LICENSE" > "$D/LICENSE"
for l in Mesa clib4 OpenLibm zlib; do
	iconv -f UTF-8 -t ISO-8859-1 "$HERE/licences/$l.txt" > "$D/Licences/$l.txt"
	cp "$HERE/icons/text.info" "$D/Licences/$l.txt.info"
done
cp "$HERE/icons/Vividus-Mesa.info" "$STAGE/"
cp "$HERE/icons/Install.info" "$HERE/icons/LICENSE.info" "$D/"
cp "$HERE/icons/Guide.info" "$D/Vividus-Mesa.guide.info"
for d in Libs Tests Licences; do
	cp "$HERE/icons/$d.info" "$D/"
done

mkdir -p "$OUT_DIR"
out="$OUT_DIR/Vividus-Mesa.lha"
rm -f "$out"
(cd "$STAGE" && "$LHA" aq2o5 "$out" Vividus-Mesa.info Vividus-Mesa)
"$LHA" l "$out"
strings "$mesa" | grep -m1 'mesa.library 1\.' || true
echo "-> $out"
