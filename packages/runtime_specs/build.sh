#!/bin/bash
# Builds the Rive XR player as a Specs package library, out/pkg.so, with the
# Specs NDK: SPECS_NDK=<ndk root> ./build.sh [release|debug]
set -e
CONFIG="${1:-release}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NDK="${SPECS_NDK:?set SPECS_NDK to the Specs NDK root}"
HOST="$(ls -d "$NDK"/sysroots/x86_64-*/usr/bin | head -1)"
TARGET="$NDK/sysroots/armv8a-snap-linux"
[ -x "$HOST/clang" ] || { echo "no Specs NDK at $NDK"; exit 1; }
TOOLS="$HERE/out/toolchain"
PLAYER="$HERE/../rive-cli/rive_xr_player"
RUNTIME_BUILD="$HERE/../runtime/build"

# Our build names its compilers through CC and CXX, so each is the NDK's
# clang with the target already said.
mkdir -p "$TOOLS"
FLAGS="--target=aarch64-snap-linux --sysroot=\"$TARGET\" -march=armv8-a -fuse-ld=lld -Wno-unused-command-line-argument"
printf '#!/bin/sh\nexec "%s/clang" %s "$@"\n' "$HOST" "$FLAGS" >"$TOOLS/clang"
printf '#!/bin/sh\nexec "%s/clang++" %s -stdlib=libc++ "$@"\n' "$HOST" "$FLAGS" >"$TOOLS/clang++"
chmod +x "$TOOLS/clang" "$TOOLS/clang++"

cd "$PLAYER"
export APP_NAME=rive_xr_player APP_DIR="$PLAYER" EVI_APP_TITLE=RiveXR
export RIVE_OS=linux RIVE_OUT="out/specs_$CONFIG"
build() {
    "$RUNTIME_BUILD/build_rive.sh" "$@" --file="$HERE/../evi/premake5.lua" \
        --with_rive_scripting --with_rive_tools --with_rive_audio=system \
        --with_rive_scriptnet --scripting_vm=both $CONFIG arm64 --with_vulkan \
        --with-pic --for_specs -- rive_xr_player
}
# A first run builds premake, a tool for this machine, so the NDK's compilers
# are named only after it.
build nobuild
export CC="$TOOLS/clang" CXX="$TOOLS/clang++" AR="$HOST/llvm-ar"
build
cp "$PLAYER/$RIVE_OUT/librive_xr_player.so" "$HERE/out/pkg.so"

# The system calls these two and nothing else.
EXPORTS="$("$HOST/llvm-nm" -D --defined-only "$HERE/out/pkg.so" | grep -v -E ' [wWuU] ' | cut -d' ' -f3 | sort | tr '\n' ' ')"
[ "$EXPORTS" = "start_xr stop_xr " ] || { echo "unexpected exports: $EXPORTS"; exit 1; }
echo "built $HERE/out/pkg.so ($CONFIG)"
