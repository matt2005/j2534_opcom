#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-only
set -euo pipefail

usage() {
    echo "Usage: docker compose run --rm --build opcom-driver [--arch x86|x64|both]"
    echo "Create the output directory first: mkdir -p build/docker"
    echo "Builds the 32-bit (x86) and 64-bit (x64) Windows packages; both by default."
}

arch_selection=both
while (( $# > 0 )); do
    case "$1" in
        -h|--help) usage; exit 0 ;;
        --arch)
            if (( $# < 2 )); then
                echo "--arch needs x86, x64 or both" >&2
                exit 2
            fi
            arch_selection=$2
            shift 2 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done
case $arch_selection in
    x86) architectures=(x86) ;;
    x64) architectures=(x64) ;;
    both) architectures=(x86 x64) ;;
    *) echo "--arch must be x86, x64 or both, not $arch_selection" >&2; exit 2 ;;
esac

config=${OPCOM_CONFIG:-release}
case $config in
    release|debug) ;;
    *) echo "OPCOM_CONFIG must be release or debug, not $config" >&2; exit 2 ;;
esac

output_dir=${OPCOM_OUTPUT_DIR:-/output}
if [[ ! -d "$output_dir" || ! -w "$output_dir" ]]; then
    echo "Create the output directory first: mkdir -p build/docker" >&2
    exit 1
fi
if [[ -e build ]]; then
    echo "Use a clean container: docker compose run --rm --build opcom-driver" >&2
    exit 1
fi
export SOURCE_DATE_EPOCH
# A tree without git history (an exported archive, or a copy into the container) uses the newest source file's
# modification time, which is fixed by the tree rather than by when the build runs.
if [[ -z ${SOURCE_DATE_EPOCH:-} ]]; then
    SOURCE_DATE_EPOCH=$(git log -1 --format=%ct 2>/dev/null || true)
fi
if [[ -z ${SOURCE_DATE_EPOCH:-} ]]; then
    SOURCE_DATE_EPOCH=$(find . -path ./build -prune -o -type f -printf '%T@\n' | sort -n | tail -1 | cut -d. -f1)
fi
if [[ ! $SOURCE_DATE_EPOCH =~ ^[0-9]+$ ]]; then
    echo "Cannot set SOURCE_DATE_EPOCH: no git history and no source files found" >&2
    exit 1
fi

# OPCOM_D2XX=1 builds the FTDI D2XX transport into the package. That package gets its own name, so the
# default package and the D2XX one can both be published.
d2xx=${OPCOM_D2XX:-0}
case $d2xx in
    0|1) ;;
    *) echo "OPCOM_D2XX must be 0 or 1, not $d2xx" >&2; exit 2 ;;
esac
# OPCOM_WINUSB=1 builds the WinUSB transport (Transport=winusb) into a separate -winusb package. The two
# transports are separate packages, so one build cannot carry both.
winusb=${OPCOM_WINUSB:-0}
case $winusb in
    0|1) ;;
    *) echo "OPCOM_WINUSB must be 0 or 1, not $winusb" >&2; exit 2 ;;
esac
if [[ $d2xx == 1 && $winusb == 1 ]]; then
    echo "OPCOM_D2XX and OPCOM_WINUSB build separate packages; set one of them, not both" >&2
    exit 2
fi

# The cross compiler prefix and build directory of each package. The 32-bit build tree is
# build/win32 and the 64-bit one build/win64, so the two cannot overwrite each other.
cross_compile() { [[ $1 == x64 ]] && echo x86_64-w64-mingw32- || echo i686-w64-mingw32-; }
build_directory() { [[ $1 == x64 ]] && echo build/win64/$config || echo build/win32/$config; }
# A debug package gets its own name so it cannot be mistaken for the release driver.
package_name() {
    local prefix=opcom-j2534-driver
    [[ $d2xx == 1 ]] && prefix=opcom-j2534-driver-d2xx
    [[ $winusb == 1 ]] && prefix=opcom-j2534-driver-winusb
    [[ $config == debug ]] && echo "$prefix-windows-$1-debug.zip" || echo "$prefix-windows-$1.zip"
}

build_package() {
    make CONFIG="$config" D2XX="$d2xx" WINUSB="$winusb" CROSS_COMPILE="$(cross_compile "$1")" -j2 package
}

# The packaging tools and the synthetic-PE compatibility tests run natively, before any package.
python3 tests/test_wincompat.py
make CONFIG="$config" D2XX="$d2xx" -j2 test

staged_archives=()
trap 'rm -f -- "${staged_archives[@]}"' EXIT
for arch in "${architectures[@]}"; do
    build_package "$arch"
    archive=$(build_directory "$arch")/opcom-j2534-driver-windows-$arch.zip
    first_hash=$(sha256sum "$archive" | cut -d' ' -f1)

    # Build the same package again from a clean tree. The ZIP must not depend on anything but the
    # sources and SOURCE_DATE_EPOCH.
    make CONFIG="$config" CROSS_COMPILE="$(cross_compile "$arch")" clean
    build_package "$arch"
    second_hash=$(sha256sum "$archive" | cut -d' ' -f1)
    if [[ $first_hash != "$second_hash" ]]; then
        echo "The $arch package is not reproducible: $first_hash, then $second_hash" >&2
        exit 1
    fi

    name=$(package_name "$arch")
    staged_archive=$(mktemp "$output_dir/.$name.XXXXXX")
    staged_archives+=("$staged_archive")
    cp "$archive" "$staged_archive"
    chmod 644 "$staged_archive"
    chown --reference="$output_dir" "$staged_archive"
    mv -f -- "$staged_archive" "$output_dir/$name"
    echo "Driver package ($arch, $config): build/docker/$name sha256 $first_hash (two builds agree)"
done
