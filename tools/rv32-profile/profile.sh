#!/usr/bin/env bash
# RV32 instruction profile of a cart, built with the Pocket's compiler flags
# and run under qemu-riscv32 (picolibc, no OS).  Counts the instructions the
# Pocket CPU would execute per frame, per function, and simulates its
# instruction cache (code in .app_fasttext runs from BRAM and bypasses it).
#
#   [QUICK=1] tools/rv32-profile/profile.sh CART [SETUP_LUA] [WARM_FRAMES] [FRAMES]
#
# SETUP_LUA is evaluated after load, e.g. to jump to a level:
#   "(function() goto_level(2) level_intro=0 return 1 end)()"
# Needs riscv64-unknown-elf-gcc with picolibc, qemu-riscv32 and make deps.
# Set P8P_QEMU to a plugin-enabled qemu-riscv32 for a run in seconds.
# memset/memcpy come from picolibc here and are slower than the SDK's musl.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
P="$(cd "$HERE/../.." && pwd)"
CART="$(realpath "$1")"; SETUP="${2:-}"; WARM="${3:-30}"; FRAMES="${4:-20}"
Z="$P/.deps/fake-08/libs/z8lua"
OUT="${P8P_PROFILE_OUT:-$P/build/rv32-profile}"  # separate dirs run in parallel
mkdir -p "$OUT/obj"
python3 -I - "$CART" "$OUT/cart_data.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "w") as out:
    out.write("static const unsigned char cart_data[] = {")
    out.write(",".join(str(b) for b in data))
    out.write("};\nstatic const unsigned cart_data_len = %d;\n" % len(data))
PY
# STATE_IN=file starts from a save state (written by STATE_OUT=file, which
# saves one after the warm-up frames): skips the long build-up to a wave.
STATE_FLAGS=""
if [[ -n "${STATE_IN:-}" ]]; then
    python3 -I - "$(realpath "$STATE_IN")" "$OUT/state_data.h" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
with open(sys.argv[2], "w") as out:
    out.write("static const unsigned char state_data[] = {")
    out.write(",".join(str(b) for b in data))
    out.write("};\nstatic const unsigned state_data_len = %d;\n" % len(data))
PY
    STATE_FLAGS="-DP8P_STATE_IN"
fi
if [[ -n "${STATE_OUT:-}" ]]; then
    STATE_FLAGS="$STATE_FLAGS -DP8P_STATE_OUT=\"$(realpath -m "$STATE_OUT")\""
fi
ARCH="-march=rv32imafc -mabi=ilp32f"
SPECS="--specs=picolibc.specs"
COMMON="$ARCH $SPECS -O3 -g -flto -fomit-frame-pointer -ffunction-sections -fdata-sections -falign-functions=64 -falign-loops=64 -fno-tree-loop-distribute-patterns -D_GNU_SOURCE -w -I$P/include -I$P/.deps/openfpgaos-sdk/src/sdk/include -I$P/.deps/fake-08/libs/miniz -DP8P_RUNTIME_DEBUG ${OPHIST:+-DP8P_OPHIST} ${AUDIO:+-DP8P_PROFILE_AUDIO} ${EXPERIMENT:+-DP8P_EXPERIMENT=experiment_$EXPERIMENT.inc} ${INLINE_DEBUG:+-DP8P_INLINE_DEBUG} ${INLINE_DUMP:+-DP8P_INLINE_DUMP=$INLINE_DUMP} ${NATIVE:+-DP8P_ENABLE_NATIVE} ${VEXII:+-DP8P_VEXII_SIM} -include $HERE/types_fix.h"
CXX="$COMMON -fwrapv -fno-crossjumping -DLUA_USE_LONGJMP -std=c++17 -fno-exceptions -fno-rtti -fno-threadsafe-statics -include $P/include/p8p/vm_fasttext.h -I$Z -I$P/src/compat/cxx"
setup_escaped="$(printf '%s' "$SETUP" | sed 's/\\/\\\\/g; s/"/\\"/g')"
# QEMU: code at 0x10000000, data at 0x20000000.  VEXII: the test bench's
# cached RAM at 0x80000000 (64 MB, like the Pocket's SDRAM window).
if [[ -n "${VEXII:-}" ]]; then
    LAYOUT="-Wl,--defsym=__flash=0x80000000 -Wl,--defsym=__flash_size=0x00800000 -Wl,--defsym=__ram=0x80800000 -Wl,--defsym=__ram_size=0x03800000"
else
    LAYOUT="-Wl,--defsym=__flash=0x10000000 -Wl,--defsym=__flash_size=0x01000000 -Wl,--defsym=__ram=0x20000000 -Wl,--defsym=__ram_size=0x08000000"
fi
rm -f "$OUT"/obj/*.o
{
for n in eris lapi lauxlib lbaselib lcode lcorolib lctype ldblib ldebug ldo ldump lfunc lgc linit llex lmem lobject lopcodes lparser lpico8lib lstate lstring lstrlib ltable ltablib ltm lundump lvm lzio; do
    riscv64-unknown-elf-g++ $CXX -x c++ -c "$Z/$n.c" -o "$OUT/obj/$n.o" &
done
riscv64-unknown-elf-g++ $CXX -c "$P/src/runtime/runtime.cpp" -o "$OUT/obj/runtime.o" &
# Match the production leaf boundary after the runtime source split.
riscv64-unknown-elf-g++ $CXX -fno-lto -c "$P/src/runtime/palette_fast.cpp" -o "$OUT/obj/palette_fast.o" &
riscv64-unknown-elf-g++ $CXX -fno-lto -c "$P/src/runtime/vm_delegate.cpp" -o "$OUT/obj/vm_delegate.o" &
riscv64-unknown-elf-g++ $CXX -fno-lto -c "$P/src/runtime/vm_inline.cpp" -o "$OUT/obj/vm_inline.o" &
riscv64-unknown-elf-g++ $CXX -fno-lto -c "$P/src/runtime/vm_native.cpp" -o "$OUT/obj/vm_native.o" &
riscv64-unknown-elf-g++ $CXX -I"$OUT" "-DSETUP=\"$setup_escaped\"" -DWARM="$WARM" -DFRAMES="$FRAMES" $STATE_FLAGS \
    -c "$HERE/main.cpp" -o "$OUT/obj/main.o" &
for n in audio audio_coproc cart cart_png; do
    riscv64-unknown-elf-g++ $CXX -x c++ -c "$P/src/runtime/$n.c" -o "$OUT/obj/$n.o" &
done
riscv64-unknown-elf-gcc $COMMON -std=c11 -c "$P/.deps/fake-08/libs/miniz/miniz.c" -o "$OUT/obj/miniz.o" &
riscv64-unknown-elf-gcc $ARCH $SPECS -O2 ${VEXII:+-DP8P_VEXII_SIM} -c "$HERE/start.c" -o "$OUT/obj/start.o" &
wait
riscv64-unknown-elf-g++ $ARCH $SPECS -O3 -flto -nostartfiles -nostdlib++ -Wl,--no-relax -Wl,--gc-sections \
    $LAYOUT \
    -Wl,--defsym=__stack_size=0x100000 "$OUT"/obj/*.o -lm -lc -lgcc -o "$OUT/sim"
cc -O2 -o "$OUT/icsim" "$HERE/icsim.c"
} 2> "$OUT/build.log" || { cat "$OUT/build.log" >&2; exit 1; }
[[ -x "$OUT/sim" ]] || { cat "$OUT/build.log" >&2; exit 1; }
B="$OUT/sim"
# VEXII=1 builds the program for VexiiRiscv's Verilator test bench
# (tools/rv32-profile/vexii-sim.sh runs it) instead of running QEMU: all of
# it in the p8 CPU's cached SDRAM window, console and exit through the test
# bench, counters printed per frame.
if [[ -n "${VEXII:-}" ]]; then echo "vexii program: $B"; exit 0; fi
# EXPERIMENT=name compiles tools/rv32-profile/experiment_<name>.inc into the
# harness; it installs C replacements for cart functions after load.
# AUDIO=1 also renders each frame's 1600 stereo samples (48 kHz, 30 fps).
# OPHIST=1 with QUICK=1 also prints per-frame opcode and opcode-pair counts.
# QUICK=1 only runs the cart and prints the framebuffer hash (seconds, not
# minutes), to check a change before profiling it.
# P8P_QEMU may name a qemu-riscv32 built with --enable-plugins; its build
# tree's include/qemu/qemu-plugin.h is found next to it.
QEMU="${P8P_QEMU:-qemu-riscv32}"
if [[ "${QUICK:-}" == 1 ]]; then "$QEMU" "$B"; exit; fi
riscv64-unknown-elf-nm -S -n --defined-only "$B" |
    awk 'NF==4 && ($3=="t"||$3=="T"){print $1, $2, $4}' > "$B.syms"
M="$(riscv64-unknown-elf-nm "$B" | awk '$3=="sim_marker"{print $1}')"
read -r SZ LO < <(riscv64-unknown-elf-objdump -h "$B" | awk '$2==".app_fasttext"{print $3, $4}')
HI="$(printf '%x' $((16#$LO + 16#$SZ)))"
PLUGIN_INC="$(dirname "$(command -v "$QEMU")")/../include/qemu"
if [[ -f "$PLUGIN_INC/qemu-plugin.h" ]]; then
    # The p8prof plugin only counts the measured frames: seconds, where
    # logging every warm-up instruction through icsim takes ~13 minutes.
    cc -O2 -shared -fPIC -I"$PLUGIN_INC" $(pkg-config --cflags glib-2.0) \
        "$HERE/p8prof.c" -o "$OUT/p8prof.so"
    # PCOUNT=SYMBOL also writes per-address counts for that function to
    # $OUT/pcnt.txt and per-source-line totals per frame to $OUT/lines.txt.
    EXTRA="${ICACHE_KB:+,icache=$ICACHE_KB}${BP_BTB:+,btb=$BP_BTB}${BP_GSHARE:+,gshare=$BP_GSHARE}${BP_HIST:+,hist=$BP_HIST}${BP_RAS:+,ras=$BP_RAS}"
    if [[ -n "${PCOUNT:-}" ]]; then
        read -r PLO PSZ < <(awk -v s="$PCOUNT" '$3==s{print $1, $2; exit}' "$B.syms")
        EXTRA="$EXTRA,plo=$PLO,phi=$(printf '%x' $((16#$PLO + 16#$PSZ))),pcnt=$OUT/pcnt.txt"
    fi
    "$QEMU" -plugin "$OUT/p8prof.so,marker=$M,lo=$LO,hi=$HI,syms=$B.syms,out=$OUT/report.txt$EXTRA" \
        "$B" > /dev/null
    if [[ -n "${PCOUNT:-}" ]]; then
        awk '{print "0x"$1}' "$OUT/pcnt.txt" | riscv64-unknown-elf-addr2line -e "$B" > "$OUT/pcnt.lines"
        paste -d" " "$OUT/pcnt.txt" "$OUT/pcnt.lines" |
            awk -v f="$FRAMES" '{n[$3]+=$2} END{for (l in n) printf "%9d %s\n", n[l]/f, l}' |
            sort -rn > "$OUT/lines.txt"
    fi
else
    "$QEMU" -d in_asm,exec,nochain -D /dev/stdout "$B" 2>/dev/null |
        "$OUT/icsim" "$M" "$LO" "$HI" "$B.syms" > "$OUT/report.txt"
fi
echo "Per frame over $FRAMES frames (after $WARM warm-up frames):"
awk -v f="$FRAMES" '
    /^fetches/ { printf "  RV32 instructions: %d (BRAM %d)\n", $2/f, $4/f }
    /-way misses/ { printf "  I-cache %s misses: %d\n", $1, $3/f }
    /^branch-model/ { sub(/^branch-model /, ""); print "  Branch model (whole window): " $0 }
' "$OUT/report.txt"
echo "Top functions (instructions per frame):"
awk -v f="$FRAMES" '$2=="fetch" { printf "%9d  %s\n", $1/f, $5 }' "$OUT/report.txt" |
    sort -rn | head -25 | c++filt
