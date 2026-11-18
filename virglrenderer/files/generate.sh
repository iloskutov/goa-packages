#!/bin/sh
#
# \brief  Produce the generated sources of libepoxy and virglrenderer on the host
# \author Ivan Loskutov
# \date   2026-11-18
#
# Both generate part of their sources with Python at build time (epoxy its
# dispatch tables from the Khronos registry, virglrenderer the format table of
# gallium), Goa's build has no meson, so the import runs meson on the host and
# takes the files of <list>.
#
# Host packages: meson, ninja, python, and libepoxy (virglrenderer's meson
# setup looks for it, only the generated files are taken).
#
# usage: generate.sh <epoxy-archive> <virgl-archive> <list> <dst-dir>
#
#   <list>     lines '<epoxy|virgl> <file of the build tree>'
#   <dst-dir>  receives src/lib/<epoxy|virgl>/<file>
#
# SPDX-License-Identifier: MIT
#

set -e

EPOXY_ARCHIVE=$1
VIRGL_ARCHIVE=$2
LIST=$3
DST=$4

WORK=$(pwd)

mkdir -p "$WORK/epoxy-host" "$WORK/virgl-host"
tar xf "$EPOXY_ARCHIVE" -C "$WORK/epoxy-host" --strip-components=1
tar xf "$VIRGL_ARCHIVE" -C "$WORK/virgl-host" --strip-components=1

meson setup "$WORK/build-epoxy" "$WORK/epoxy-host" \
      -Dglx=no -Degl=yes -Dx11=false -Dtests=false -Ddocs=false > /dev/null
meson setup "$WORK/build-virgl" "$WORK/virgl-host" \
      -Dplatforms=auto -Dtests=false > /dev/null

ninja --quiet -C "$WORK/build-epoxy" $(sed -n 's/^epoxy //p' "$LIST")
ninja --quiet -C "$WORK/build-virgl" $(sed -n 's/^virgl //p' "$LIST" | grep -v virgl-version.h)

while read -r lib file; do
	mkdir -p "$DST/$lib/$(dirname "$file")"
	cp "$WORK/build-$lib/$file" "$DST/$lib/$file"
done < "$LIST"
