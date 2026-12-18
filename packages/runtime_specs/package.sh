#!/bin/bash
# Packages out/pkg.so and a .riv as a signed Specs package, out/rive_xr.spk:
# SPECS_NDK=<ndk root> ./package.sh [--aot] [file.riv]
# Without a file it ships xr_hands.riv, built from rive-cli/examples/xr_hands.
# With --aot the file's scripts ship compiled too, and the package is
# out/rive_xr_aot.spk. That needs the rive CLI, RIVE_CLI or the one on the
# PATH, with its wamrc (see RIVE_WAMRC).
set -e
NAME=rive_xr
if [ "$1" = --aot ]; then
    NAME=rive_xr_aot
    shift
fi
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NDK="${SPECS_NDK:?set SPECS_NDK to the Specs NDK root}"
HOST="$(ls -d "$NDK"/sysroots/x86_64-*/usr/bin | head -1)"
[ -x "$HOST/spk-cli" ] || { echo "no Specs NDK at $NDK"; exit 1; }
RIV="${1:-$HERE/xr_hands.riv}"
OUT="$HERE/out"
STAGE="$OUT/spk_stage"

rm -rf "$STAGE" "$OUT/pkg.zip"
mkdir -p "$STAGE"
cp "$OUT/pkg.so" "$STAGE/pkg.so"
cp "$RIV" "$STAGE/rive_xr.riv"
if [ "$NAME" = rive_xr_aot ]; then
    "${RIVE_CLI:-rive}" aot "$RIV" --linux --out="$STAGE"
fi
# Stripped first, since the device refuses a library without the permissions
# section this embeds.
"$HOST/llvm-strip" "$STAGE/pkg.so"
"$HOST/specs-perm-embed" "$STAGE/pkg.so"
# What it found has to be in spk/manifest.json too.
python3 "$HOST/../share/specsndk/specs-perm-read.py" "$STAGE/pkg.so"
(cd "$STAGE" && zip -X -q ../pkg.zip ./*)

# A developer key, made once and never committed.
[ -f "$OUT/dev_key.pem" ] || "$HOST/spk-cli" generate_key -o "$OUT/dev_key.pem"
"$HOST/spk-cli" sign -m "$HERE/spk/manifest.json" -p "$OUT/pkg.zip" \
    -o "$OUT/$NAME.spk" -k "$OUT/dev_key.pem" --force
"$HOST/spk-cli" verify -s "$OUT/$NAME.spk"
