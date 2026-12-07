#!/usr/bin/env bash
# Builds the audio coprocessor firmware: build.sh CC OUT_DIR PROJECT_ROOT
# Compiled for RV32IMAC/ilp32 to pick the matching libgcc; the core is
# RV32IMC, so the result is checked for atomic and floating-point
# instructions.
set -euo pipefail
CC="$1"; OUT="$2"; P="$3"
CROSS="${CC%gcc}"
D="$P/src/coproc"
mkdir -p "$OUT"
"$CC" -march=rv32imac -mabi=ilp32 -O2 -ffreestanding -fno-builtin -nostdlib \
    -I"$D/include" -I"$P/include" -T "$D/link.ld" -Wl,--no-warn-rwx-segments \
    "$D/crt0.S" "$D/firmware.c" "$D/libc.c" "$P/src/runtime/audio.c" -lgcc \
    -o "$OUT/coproc.elf"
if "${CROSS}objdump" -d "$OUT/coproc.elf" |
        grep -qE $'\t(amo[a-z]+|lr|sc|fl[wd]|fs[wd]|fadd|fsub|fmul|fdiv|fsqrt|fmin|fmax|fcvt|fmv|feq|flt|fle|fclass|fsgnj[a-z]*|fn?m(add|sub))(\\.[a-z.]+)?\t'; then
    echo "coproc firmware uses atomic or FP instructions the core lacks" >&2
    exit 1
fi
"${CROSS}objcopy" -O binary "$OUT/coproc.elf" "$OUT/coproc.bin"
"${CROSS}size" "$OUT/coproc.elf" | tail -1
