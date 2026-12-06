#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Make the fpvOS pull request's branch in a clone of fpvOS (https://github.com/gehee/fpvOS): two commits, the
# package (off by default) and the VRX Pro defconfig line that turns it on. Run it from anywhere:
#   packaging/fpvos/fpvos-pr.sh /path/to/fpvOS [BRANCH]          (BRANCH: analogascention)
# The clone must be clean; the branch starts at its origin/main. Commits get the clone's git identity (user.name,
# user.email); nothing is pushed. The package files are copied from this repository's packaging/buildroot: so the
# PR carries exactly the package this repository builds and tests. docs/RELEASING.md says when to run it: after the
# release whose tarball and radio image the package downloads exists, and its hash is in analogascention.hash.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
pkg=$here/../buildroot/analogascention
fp=${1:?usage: $0 /path/to/fpvOS [BRANCH]}
branch=${2:-analogascention}
cd "$fp"
[ -f br-external/external.desc ] && grep -q '^name: FPVOS' br-external/external.desc || { echo "$fp is not an fpvOS clone"; exit 1; }
[ -z "$(git status --porcelain)" ] || { echo "$fp has local changes"; exit 1; }
version=$(sed -n 's/^ANALOGASCENTION_VERSION ?= //p' "$pkg/analogascention.mk")
if ! grep -q "^sha256 .*analogascention-$version.tar.gz" "$pkg/analogascention.hash"; then
    echo "WARNING: analogascention.hash has no line for analogascention-$version.tar.gz yet: the branch is made, but"
    echo "         it is not ready to submit until the release exists and that line is in (docs/RELEASING.md)."
fi
git checkout -q -B "$branch" origin/main

# 1. the package
mkdir -p br-external/package/analogascention
install -m 0644 "$pkg/Config.in" "$pkg/analogascention.hash" br-external/package/analogascention/
# Upstream gets the package without the line that lets the tarball through unhashed (it exists only until a
# release does).
awk '/^# Until the v.* release exists there is no tarball to/ { skip = 3 } skip { skip--; next } { print }' \
    "$pkg/analogascention.mk" > br-external/package/analogascention/analogascention.mk
grep -q 'package/analogascention/Config.in' br-external/Config.in ||
    sed -i '\|package/open8030/Config.in"$|a source "$BR2_EXTERNAL_FPVOS_PATH/package/analogascention/Config.in"' br-external/Config.in
grep -q 'package/analogascention/Config.in' br-external/Config.in || { echo "could not add the source line"; exit 1; }
git add br-external/package/analogascention br-external/Config.in
git commit -q -F - <<EOF
AnalogAscention: an analog 5.8 GHz receiver mode for the VRX Pro, as an optional package

AnalogAscention (https://github.com/abdukir/AnalogAscention, GPL-3.0-or-later)
is its own project; this is its Buildroot package, fetching its $version
release: the source and the analog radio images, all hashed. Off unless a
defconfig says BR2_PACKAGE_ANALOGASCENTION=y.

It installs /usr/bin/analogascention, /usr/sbin/analogascention-ctl (the
switch between HD and analog: stops kestrel-gnd, loads the analog radio
image into the radio's RAM with bb_only.sh, and back), the start-up script
S75analogascention (does nothing unless the receiver's Start-up is
REMEMBER), /lib/firmware/analogascention.img (the standard sample path)
and its DMA-stream variants analogascention-dmadiv.img (the default sample
path: DMA with antenna diversity per line) and analogascention-dmawide.img.
No radio config: it is made at each start from the box's own
open8030.json. Nothing is written to
NAND or the radio's flash; HD mode is unchanged.
EOF

# 2. on in the VRX Pro image
cat >> br-external/configs/ascentvrxpro_defconfig <<'EOF'
# AnalogAscention: an analog 5.8 GHz receiver mode (RADIO > Analog Receiver in
# kestrel-gnd, or analogascention-ctl start). Nothing runs until it is started.
BR2_PACKAGE_ANALOGASCENTION=y
EOF
git add br-external/configs/ascentvrxpro_defconfig
git commit -q -F - <<'EOF'
VRX Pro: AnalogAscention in the image

The package of the commit before, on for the VRX Pro only. Nothing of it runs
until the analog mode is started (kestrel-gnd's RADIO > Analog Receiver, or
analogascention-ctl start), and the box boots into HD as before unless the
receiver's own Start-up setting is REMEMBER. About 1 MB in the image (the
receiver stripped, the two radio images 0.16 MB each, two scripts).
EOF
git log --oneline -3
