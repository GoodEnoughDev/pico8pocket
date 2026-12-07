#!/usr/bin/env bash
# Renders randomized SFX through audio.c at REV (default HEAD) and through
# the working tree, and prints the SNR of the difference per SFX filter.
#   tools/audio-compare/compare.sh [REV]
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
P="$(cd "$HERE/../.." && pwd)"
OUT="$P/build/audio-compare"
mkdir -p "$OUT"
git -C "$P" show "${1:-HEAD}:src/runtime/audio.c" |
    sed -E 's/\bp8p_audio_([a-z_]+)\(/old_p8p_audio_\1(/g' > "$OUT/audio_old.c"
cc -O2 -w -I"$P/include" -c "$OUT/audio_old.c" -o "$OUT/audio_old.o"
cc -O2 -I"$P/include" -c "$P/src/runtime/audio.c" -o "$OUT/audio_new.o"
cc -O2 "$HERE/synthcmp.c" "$OUT/audio_old.o" "$OUT/audio_new.o" -lm -o "$OUT/synthcmp"
"$OUT/synthcmp"
