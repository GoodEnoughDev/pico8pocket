#!/usr/bin/env bash
# Runs a VEXII=1 profile.sh program on VexiiRiscv's Verilator test bench:
# the real CPU design, cycle by cycle, so its hardware counters (printed per
# frame by the program) show where cycles go -- unlike QEMU, which models
# only what the CPU computes.
#
#   VEXII=1 STATE_IN=wave.state tools/rv32-profile/profile.sh CART "" WARM FRAMES
#   tools/rv32-profile/vexii-sim.sh build/rv32-profile/sim [MEMORY_LATENCY]
#
# Setup (once), in $VEXII_SIM_DIR (default ~/pocket-pico8/vexii-sim):
#   VexiiRiscv/  a copy of openfpgaCore's VexiiRiscv with the os20 overlay
#                (os20-lsu-dispatch.patch) applied, as generate_vexii.sh does,
#                and "case 0x90 => simSuccess()" added to the write cases of
#                src/main/scala/vexiiriscv/test/PeripheralEmulator.scala (the
#                harness ends there; the commit probe that the stock 'pass'
#                symbol needs slows the simulation several times);
#   cpu-flags    the vexiiriscv.Generate flags of the bitstream to model,
#                from its build log, without --reset-vector and --region
#                (the test bench has its own memory map: RAM at 0x80000000,
#                console at 0x10000000);
#   sbt on PATH, Verilator installed.
# MEMORY_LATENCY is the test bench RAM's latency in cycles; tune it until the
# simulated D-cache wait per miss matches the Pocket's counters.
set -euo pipefail
ELF="$(realpath "$1")"; LATENCY="${2:-30}"
W="${VEXII_SIM_DIR:-$HOME/pocket-pico8/vexii-sim}"
FLAGS="$(cat "$W/cpu-flags")"
cd "$W/${VEXII_SIM_TREE:-VexiiRiscv}"  # separate copies can run in parallel
sbt -Dsbt.server.forcestart=true --batch "runMain vexiiriscv.tester.TestBench $FLAGS \
    --reset-vector=2147483648 --load-elf $ELF --no-rvls-check --no-probe --no-stdin \
    --memory-latency $LATENCY ${VEXII_SIM_ARGS:-}"
