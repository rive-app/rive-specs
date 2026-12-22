#!/bin/bash
# Packages out/pkg.so and a .riv as a signed Specs package named after the
# file, as out/xr_hands.spk:
# SPECS_NDK=<ndk root> ./package.sh [--aot] [--threaded] [--unorm] [file.riv]
# Without a file it ships xr_hands.riv, built from rive-cli/examples/xr_hands.
# With --aot the file's scripts ship compiled too, and the package is
# out/<name>_aot.spk. That needs the rive CLI, RIVE_CLI or the one on the
# PATH, with its wamrc (see RIVE_WAMRC).
# With --threaded the player draws on a thread of its own while the next
# frame records, which the glasses do not show yet, and the package is
# out/<name>_threaded.spk.
# With --unorm the player's images are R8G8B8A8_UNORM, which the glasses
# composite faster and show washed out, and the package is
# out/<name>_unorm.spk.
set -e
AOT=
THREADED=
UNORM=
while [ "${1#--}" != "$1" ]; do
    case "$1" in
    --aot) AOT=_aot ;;
    --threaded) THREADED=_threaded ;;
    --unorm) UNORM=_unorm ;;
    *) echo "unknown option $1"; exit 1 ;;
    esac
    shift
done
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
NDK="${SPECS_NDK:?set SPECS_NDK to the Specs NDK root}"
HOST="$(ls -d "$NDK"/sysroots/x86_64-*/usr/bin | head -1)"
[ -x "$HOST/spk-cli" ] || { echo "no Specs NDK at $NDK"; exit 1; }
RIV="${1:-$HERE/xr_hands.riv}"
# Each file is a package of its own, so several install side by side.
FILE="$(basename "$RIV" .riv | tr -c 'A-Za-z0-9\n' '_')"
NAME="$FILE$AOT$THREADED$UNORM"
# Letters and digits only, since we do not know what else an id may hold.
ID="app.rive.xr.$(printf %s "$FILE" | tr -cd 'A-Za-z0-9' | tr 'A-Z' 'a-z')${AOT:+.aot}${THREADED:+.threaded}${UNORM:+.unorm}"
OUT="$HERE/out"
STAGE="$OUT/spk_stage"

rm -rf "$STAGE" "$OUT/pkg.zip"
mkdir -p "$STAGE"
cp "$OUT/pkg.so" "$STAGE/pkg.so"
cp "$RIV" "$STAGE/rive_xr.riv"
if [ -n "$AOT" ]; then
    "${RIVE_CLI:-rive}" aot "$RIV" --linux --out="$STAGE"
fi
if [ -n "$THREADED" ]; then
    touch "$STAGE/threaded"
fi
if [ -n "$UNORM" ]; then
    touch "$STAGE/unorm"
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
sed -e "s/app\.rive\.xr/$ID/" -e "s/Rive XR/Rive XR $NAME/" \
    "$HERE/spk/manifest.json" >"$OUT/manifest.json"
"$HOST/spk-cli" sign -m "$OUT/manifest.json" -p "$OUT/pkg.zip" \
    -o "$OUT/$NAME.spk" -k "$OUT/dev_key.pem" --force
"$HOST/spk-cli" verify -s "$OUT/$NAME.spk"
