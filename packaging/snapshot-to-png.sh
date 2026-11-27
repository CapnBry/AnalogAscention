#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# A screenshot of the receiver as the display shows it, made on a PC from the two files its debug hooks write on the
# box (README.md, "Screenshots"): the picture buffer (/tmp/analogascention-snap.nv12: u32 width, u32 height, NV12)
# and the menu layer (/tmp/analogascention-osd.argb: u32 width, u32 height, ARGB8888 premultiplied). The picture is
# scaled to the largest centred 4:3 rectangle of the menu layer's size, as the display does by default (ASPECT 4:3),
# and the menu layer is laid over it. The picture is full-range BT.601, as the receiver writes it. Needs ffmpeg, od.
#   packaging/snapshot-to-png.sh SNAP.nv12 OSD.argb OUT.png        (OSD.argb may be "-": the picture alone)
set -eu
[ $# -eq 3 ] || { echo "usage: $0 SNAP.nv12 OSD.argb|- OUT.png" >&2; exit 2; }
snap=$1 osd=$2 png=$3
command -v ffmpeg > /dev/null || { echo "ffmpeg is needed" >&2; exit 2; }
size() { od -An -tu4 -N8 "$1" | awk '{ print $1 "x" $2 }'; }
pw=$(size "$snap")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tail -c +9 "$snap" > "$tmp/pic.nv12"
if [ "$osd" = - ]; then
    ffmpeg -loglevel error -y -f rawvideo -pix_fmt nv12 -s "$pw" -i "$tmp/pic.nv12" -vf "scale=in_range=pc:out_range=pc" -frames:v 1 "$png"
    exit 0
fi
ow=$(size "$osd")
w=${ow%x*} h=${ow#*x}
pwid=$((h * 4 / 3))
tail -c +9 "$osd" > "$tmp/osd.bgra"
ffmpeg -loglevel error -y \
    -f rawvideo -pix_fmt nv12 -s "$pw" -i "$tmp/pic.nv12" \
    -f rawvideo -pix_fmt bgra -s "$ow" -i "$tmp/osd.bgra" \
    -filter_complex "[0:v]scale=${pwid}:${h}:in_range=pc,format=rgb24,pad=${w}:${h}:(ow-iw)/2:0:black[p];[p][1:v]overlay=0:0:alpha=premultiplied:format=rgb" \
    -frames:v 1 "$png"
