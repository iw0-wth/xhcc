#!/bin/sh
# POSIX shell template, NOT an NSH-compatible script claim.
# Usage: sh compile-versioned.sh BUILD_ID
# Choose a fresh ID each time; e.g. build-001, then build-002. Never reuse it.
set -eu
if [ "$#" -ne 1 ]; then
    echo 'usage: sh compile-versioned.sh NEW_BUILD_ID' >&2
    exit 2
fi
case "$1" in
    ''|*[!A-Za-z0-9_-]*) echo 'BUILD_ID must contain only letters, digits, _ or -' >&2; exit 2 ;;
esac
build_dir="/mnt/sd/out/$1"
mkdir -p /mnt/sd/tmp /mnt/sd/out
# Plain mkdir deliberately fails for a reused build directory.
mkdir "$build_dir"
exec iwasm --stack-size=131072 --dir=/mnt/sd \
    --env=XHCC_PACKAGE_ROOT=/mnt/sd/packages \
    --env=XHCC_TMPDIR=/mnt/sd/tmp \
    --env=XHCC_OUTPUT_POLICY=no-replace \
    /mnt/sd/xhcc.wasm arm-none-eabi-gcc -c \
    /mnt/sd/src/add.c -o "$build_dir/add.o"
