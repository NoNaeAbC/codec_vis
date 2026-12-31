#!/bin/bash
set -euo pipefail
PREFIX=${CODEC_VIS_PREFIX:-/opt/codec-vis}
SOURCES=${CODEC_VIS_SOURCES:-/opt/codec-vis-sources}
export PKG_CONFIG_PATH="$PREFIX/lib/pkgconfig:$PREFIX/lib/x86_64-linux-gnu/pkgconfig"
mkdir -p build dist
# The shallow x265 checkout lacks tags and may omit its .pc file. The
# distribution's x265 metadata omits the NUMA dependency of our archive.
packages='SvtJpegxs x265 numa libjpeg libraw libheif libvvenc libvvdec uvg266 xeve xevd oapv SvtAv1Enc libva libva-drm svtav2 libde265 dav1d dav2d charls libpng libjxl libjxl_cms libjxl_threads libopenjp2 x264 libavcodec libavutil kvazaar libwebp vpx SvtVp9Enc rav1e gstreamer-codecparsers-1.0 libdrm vulkan wayland-client harfbuzz freetype2 fontconfig sdbus-c++ xkbcommon libjxr'
# This is a whitespace-separated fixed package list, not caller-provided code.
# shellcheck disable=SC2086
python3 scripts/static_link_flags.py $packages > build/static-link.flags
flags=$(cat build/static-link.flags)
# shellcheck disable=SC2086
cflags=$(pkg-config --cflags $packages)
make -j "${JOBS:-2}" codec_vis_gui build/test_codec_roundtrips build/test_additional_encoders test_vaapi_hevc_geometry \
  CXXFLAGS='-std=c++2c -O2 -g0 -DNDEBUG -Wall -Wextra -Wpedantic' \
  LOCAL_RUNPATH= GUI_LIBS= CODEC_LIBS="$flags" CODEC_CFLAGS="$cflags" LDFLAGS="-Wl,--exclude-libs,ALL"
install -m755 codec_vis_gui dist/codec_vis-linux-x86_64
strip --strip-unneeded dist/codec_vis-linux-x86_64
readelf -d dist/codec_vis-linux-x86_64 > dist/elf-dependencies.txt
readelf --version-info dist/codec_vis-linux-x86_64 > dist/elf-symbol-versions.txt
python3 - <<'PY'
import re
from pathlib import Path
text=Path('dist/elf-dependencies.txt').read_text()
allowed={'libvulkan.so.1','libva.so.2','libva-drm.so.2','libdrm.so.2',
         'libc.so.6','libm.so.6','libmvec.so.1','libdl.so.2','libpthread.so.0','librt.so.1','ld-linux-x86-64.so.2'}
needed=set(re.findall(r'\(NEEDED\).*\[([^]]+)\]',text))
if needed-allowed: raise SystemExit('Unexpected dynamic dependencies: '+', '.join(sorted(needed-allowed)))
if 'RPATH' in text or 'RUNPATH' in text: raise SystemExit('Release must not contain an RPATH/RUNPATH')
print('Dynamic dependency audit passed:',', '.join(sorted(needed)))
PY
(cd dist; sha256sum codec_vis-linux-x86_64 > SHA256SUMS)
{
  printf '%s\n' "${GITHUB_SHA:-$(git rev-parse HEAD)}"
  g++ --version
  printf '\nOpenAPV license\n'
  cat "$SOURCES/openapv/LICENSE"
  pacman -Q
  python3 - <<'PY'
import re
from pathlib import Path
versions = set(re.findall(r'\bGLIBC_(\d+(?:\.\d+)+)\b', Path('dist/elf-symbol-versions.txt').read_text()))
required = max(tuple(map(int, v.split('.'))) for v in versions)
# Check the binary itself. The build host version alone does not set the ABI floor.
if required < (2, 44):
    raise SystemExit('Release must require glibc 2.44 or later (Debian 13 ships 2.41)')
print('Required glibc symbol version:', '.'.join(map(str, required)))
PY
  for repo in "$SOURCES"/*; do
    if [[ -d "$repo/.git" ]]; then printf '%s ' "$(basename "$repo")"; git -C "$repo" rev-parse HEAD; fi
  done
} > dist/build-info.txt
