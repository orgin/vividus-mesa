# Copyright 2026 the vividus.library authors. SPDX-License-Identifier: MIT
#
# virgl winsys for AmigaOS 4 (vividus.library). A sketch modelled on ../drm/meson.build:
# the AmigaOS build of mesa.library is kas1e's, so how this is hooked in is his choice.
# Needs the vividus.library SDK headers (libraries/, interfaces/, proto/vividus.h) and
# graphics.library (WritePixelArray) at run time.

libvirglamigaos = static_library(
  'virglamigaos',
  'virgl_amigaos_winsys.c',
  include_directories : [inc_gallium, inc_include, inc_src, inc_gallium_aux,
                         inc_gallium_drivers, inc_virtio],
  dependencies : [dep_libvirglcommon, idep_mesautil, idep_nir_headers],
  gnu_symbol_visibility : 'hidden',
)
