#!/bin/bash
# generate-psram.sh - regenerate the cortex-m33-pico2 project for the PSRAM
# Waveshare RP2350-PiZero (RP2350B, 16 MB flash, 8 MB PSRAM), following
# README.md:
#   1. the project itself, cloned from https://github.com/dan-maio/smmu-pico2-psram
#      (branch main, or the commit REV);
#   2. xpm install: the pinned xPack compilers and OpenOCD (package.json);
#   3. scripts/clone-deps.sh: µOS++ 8.1 (smp-development-8.1) and SCL
#      cloned from https://github.com/dan-maio at the pinned commits, the
#      kernel and port patches of patches/ applied (SCL's are history);
#   4. all test apps and libraries and both images (ARM and RISC-V roots),
#      built and configured as `shell.sh --all` does;
#   5. the Linux host gate;
#   6. only with --flash ROOT: flash the PiZero with OpenOCD, the commands
#      shell.sh runs (README 7.2): a rescue reset, then halt Core 0, both
#      cores Arm, program + verify, reset run;
#   7. then the shell on the board's UART (`shell.sh --attach`, `--mux` or
#      `--test`: they join the running board, no rebuild); --no-shell skips it.
# Every command is traced (time-stamped) into $OUT/generate.log, the OpenOCD
# output into $OUT/flash.log; the shell of step 7 stays on the terminal.
#
# Usage: generate-psram.sh [--flash arm|riscv [--mux | --test | --no-shell]]   (env: OUT, URL, REV)
#   --mux   one window per app (mux.py);  --test   the automatic UART tests
set -euo pipefail
OUT=${OUT:-/tmp/smmu-pico2-psram-gen}
URL=${URL:-https://github.com/dan-maio/smmu-pico2-psram.git}
REV=${REV:-main}
P=$OUT/smmu-pico2-psram
FLASH=""; SHELL_OPT="--attach"
while [ $# -gt 0 ]; do
  case $1 in
    --flash) FLASH=${2:?--flash arm|riscv}; shift ;;
    --mux|--test) SHELL_OPT=$1 ;;
    --no-shell) SHELL_OPT="" ;;
    *) echo "usage: $0 [--flash arm|riscv [--mux|--test|--no-shell]]"; exit 2 ;;
  esac; shift
done
mkdir -p "$OUT"
exec 3>&1 4>&2                       # the terminal, for the shell of step 7
exec > >(tee "$OUT/generate.log") 2>&1
PS4='+ [$(date +%T)] '
set -x

# --- 0. The machine ----------------------------------------------------------
uname -srm
git --version; cmake --version | head -1; ninja --version
make --version | head -1; python3 --version; node --version; xpm --version

# --- 1. The project, from GitHub ---------------------------------------------
rm -rf "$P"
git clone "$URL" "$P"
cd "$P"
git checkout -q "$REV"
git log -1 --format='%h %ad %s' --date=short

# --- 2. Tools: xPack compilers + OpenOCD (README 3) -------------------------
xpm install
ls -l xpacks/.bin | grep -E 'arm-none-eabi-gcc$|riscv-none-elf-gcc$|openocd$'
export PATH="$P/xpacks/.bin:$PATH"
arm-none-eabi-gcc --version | head -1; riscv-none-elf-gcc --version | head -1

# --- 3. µOS++ and SCL from GitHub, at the pinned commits (README 4) -------
scripts/clone-deps.sh

# --- 4. Test apps and the two PiZero images (README, shell.sh --all) --------
T=tests/rp2350-unix-mixt
EXTRA=""
for d in calc oper guard files tpc tpc-split cppdemo cppeh uosapi fmap big libs bigcpp; do
  make -s -C "$T/$d"
  for f in "$P/$T/$d"/*.elf "$P/$T/$d"/*.lib; do
    [ -e "$f" ] && EXTRA="${EXTRA:+$EXTRA;}$f"
  done
done
for root in arm riscv; do
  cmake --preset $root -DSYS_KHZ=250000 -DSD_SPI_MHZ=42 \
    -DSD_PIO_SDIO=0 -DINTERACTIVE_SHELL=ON -DAPPS=all -DEXTRA_APPS="$EXTRA"
  cmake --build --preset $root
done
arm-none-eabi-size build/arm/rp2350-unix-lite.elf
riscv-none-elf-size build/riscv/rp2350-unix-mixt-rv.elf

# --- 5. Linux host gate -------------------------------------------------------
make -C $T/host test

# --- 6. Flash (only with --flash), as shell.sh does --------------------------
if [ -n "$FLASH" ]; then
  case $FLASH in
    arm)   ELF=$P/build/arm/rp2350-unix-lite.elf ;;
    riscv) ELF=$P/build/riscv/rp2350-unix-mixt-rv.elf ;;
    *) echo "--flash arm|riscv"; exit 2 ;;
  esac
  OCD=(openocd -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951"
       -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000"
       -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled")
  # 6a. rescue reset: the chip back to its boot ROM, whatever it ran
  "${OCD[@]}" -c "set RESCUE 1" -f target/rp2350.cfg -c "init; shutdown" || true
  # 6b. halt Core 0, ARCHSEL = 0 (both cores Arm), pulse Core 1's reset,
  #     program + verify, reset run. Success is "Verified OK": a RISC-V image
  #     takes the Arm debug ports away after the reset and OpenOCD exits 1.
  "${OCD[@]}" -c "set USE_CORE { cm0 cm1 }" -c "set USE_SMP 0" -f target/rp2350.cfg \
    -c "init" \
    -c "targets rp2350.cm0; halt; mww 0x40120158 0; mww 0x40018004 0x01000000; mww 0x40018004 0; rp2350.cm1 arp_examine" \
    -c "reset init" -c "program $ELF verify" -c "reset run" -c "shutdown" \
    > "$OUT/flash.log" 2>&1 || true
  grep -q "Verified OK" "$OUT/flash.log" || { cat "$OUT/flash.log"; echo "FLASH FAILED"; exit 1; }
  echo "flashed: $ELF"

  # --- 7. The shell on the board's UART (the boot self-test, then the prompt) -
  if [ -n "$SHELL_OPT" ]; then
    ./shell.sh $SHELL_OPT 1>&3 2>&4
  fi
fi

set +x
echo "DONE: $P (images: build/arm/rp2350-unix-lite.elf, build/riscv/rp2350-unix-mixt-rv.elf)"
echo "Flash + shell: $0 --flash arm|riscv [--mux|--test|--no-shell]   (or: cd $P && ./shell.sh --root arm --all)"
