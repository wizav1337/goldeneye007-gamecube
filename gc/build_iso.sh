#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later (see LICENSE)
# Usage, from the repository root: gc/build_iso.sh [output.iso]
# The disc carries one DOL with the ROM image embedded (low in RAM, below the
# apploader at 0x81200000), so every loader - IPL apploader, Swiss, an ODE -
# loads the whole game and nothing touches the drive afterwards.
set -e
B=build/gc
rm -rf $B   # full rebuild: make does not track flag changes, so no test flags linger
mkdir -p build/art && python3 gc/art.py build/art
make -f Makefile.gc ${MAKEARGS:--j2} OPT="-O2 $XOPT" F3DEXTRA="$F3DX"
cp ge007.dol $B/ge007_disc.dol
X=$DEVKITPPC/bin/powerpc-eabi-
${X}gcc -Os -mcpu=750 -meabi -mno-sdata -ffreestanding -nostdlib -fno-zero-initialized-in-bss -T gc/apploader.ld -Wl,--build-id=none gc/apploader.c -o $B/apploader.elf
${X}objcopy -O binary $B/apploader.elf $B/apploader.bin
python3 gc/mkiso.py $B/apploader.bin $B/ge007_disc.dol build/art/opening.bnr "${1:-build/ge007-gamecube.iso}"
