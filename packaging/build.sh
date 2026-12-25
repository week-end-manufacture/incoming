#!/bin/sh
# Build the Linux release files for this machine's architecture into dist/:
# a statically linked binary (musl), a tar.gz, and deb, rpm, apk and Arch
# packages. One binary runs on every distribution, whatever its C library.
#
# Usage: sh packaging/build.sh
# Needs: musl-gcc (Debian/Ubuntu: musl-tools) and nfpm.

set -eu
cd "$(dirname "$0")/.."

PKG_VERSION=$(sed -n 's/^#define INCOMING_VERSION "\(.*\)"$/\1/p' src/libincoming/version.h)
[ -n "$PKG_VERSION" ] || { echo "INCOMING_VERSION not found in src/libincoming/version.h" >&2; exit 1; }
case "$(uname -m)" in
x86_64) PKG_ARCH=amd64 ;;
aarch64 | arm64) PKG_ARCH=arm64 ;;
*) echo "unsupported architecture: $(uname -m)" >&2; exit 1 ;;
esac

build="build/linux-$PKG_ARCH"
folder="incoming-$PKG_VERSION-linux-$PKG_ARCH"
rm -rf "$build"
mkdir -p "$build/$folder" dist

PKG_BINARY="$build/incoming"
"${CC:-musl-gcc}" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -static -s \
    -o "$PKG_BINARY" src/main.c src/libincoming/*.c

export PKG_VERSION PKG_ARCH PKG_BINARY
for format in deb rpm apk archlinux; do
    nfpm package --config packaging/nfpm.yaml --packager "$format" --target dist/
done

cp "$PKG_BINARY" README.md LICENSE "$build/$folder/"
cp -R src/config "$build/$folder/config"
tar -C "$build" --owner=0 --group=0 --numeric-owner -czf "dist/$folder.tar.gz" "$folder"
ls -l dist
