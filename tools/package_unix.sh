#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# Package one Unix driver build as <out_dir>/<name>.zip with a SHA256SUMS file beside it.
# The ZIP is flat, like the Windows package from tools/package.py, and carries its own SHA256SUMS
# so the files can be checked after extraction.
# Usage: sh tools/package_unix.sh <build_dir> <out_dir> <name>
set -eu

if [ "$#" -ne 3 ]; then
    echo "Usage: sh tools/package_unix.sh <build_dir> <out_dir> <name>" >&2
    exit 2
fi
build_dir=$1
out_dir=$2
name=$3
project=$(cd "$(dirname "$0")/.." && pwd)

stage="$out_dir/$name"
mkdir -p "$stage"
rules="99-opcom.rules"
# FTDI_SIO_4F50=1 also ships the rule that binds the V2 cable (0403:4F50) to ftdi_sio. Off by default.
if [ "${FTDI_SIO_4F50:-0}" = 1 ]; then
    rules="$rules 99-opcom-4f50.rules"
fi
cp "$build_dir/libopcom.so" "$build_dir/libopcom0404.so" "$build_dir/opcom.ini" "$stage/"
for rule in $rules; do
    cp "$project/packaging/$rule" "$stage/"
done
cp "$project/LICENSE" "$stage/"
mv "$stage/LICENSE" "$stage/COPYING"
files="libopcom.so libopcom0404.so opcom.ini $rules COPYING"
(cd "$stage" && sha256sum $files > SHA256SUMS)
# Fixed entry timestamps keep the ZIP reproducible.
(cd "$stage" && touch -d "@${SOURCE_DATE_EPOCH:-315532800}" $files SHA256SUMS)
rm -f "$out_dir/$name.zip"
(cd "$stage" && zip -X -q "$out_dir/$name.zip" $files SHA256SUMS)
rm -rf "$stage"
(cd "$out_dir" && sha256sum "$name.zip" > SHA256SUMS)
