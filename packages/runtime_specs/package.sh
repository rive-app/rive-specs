#!/bin/bash
# Packages out/pkg.so and a .riv as a signed Specs package, out/rive_xr.spk:
# SPECS_NDK=<ndk root> ./package.sh <file.riv>
set -e
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NDK="${SPECS_NDK:?set SPECS_NDK to the Specs NDK root}"
HOST="$(ls -d "$NDK"/sysroots/x86_64-*/usr/bin | head -1)"
[ -x "$HOST/spk-cli" ] || { echo "no Specs NDK at $NDK"; exit 1; }
RIV="${1:?name the .riv to ship}"
OUT="$HERE/out"
STAGE="$OUT/spk_stage"

rm -rf "$STAGE" "$OUT/pkg.zip"
mkdir -p "$STAGE"
cp "$OUT/pkg.so" "$STAGE/pkg.so"
cp "$RIV" "$STAGE/rive_xr.riv"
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
    -o "$OUT/rive_xr.spk" -k "$OUT/dev_key.pem" --force
"$HOST/spk-cli" verify -s "$OUT/rive_xr.spk"
