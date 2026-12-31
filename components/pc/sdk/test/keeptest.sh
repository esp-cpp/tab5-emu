#!/bin/bash
# keeptest.sh [first seed] [count] [rounds] [1: tell all]: keeptest.c under QEMU (riscv32-esp-elf-gcc and qemu-system-riscv32 in the PATH)
set -e
B=$(cd "$(dirname "$0")" && pwd)
P=${TINY386:-$B/../../tiny386}; P=$(cd "$P" && pwd); R=$P/rv32bench
T=${TMPDIR:-/tmp}/keeptest.$$; mkdir -p $T; trap 'rm -rf $T' EXIT; cd $T
ARCH="-march=rv32imafc_zicsr_zifencei -mabi=ilp32f"; CC=${CC:-riscv32-esp-elf-gcc}
F="$ARCH -O2 -g -std=gnu11 -Wall -Wno-unused-variable -Wno-unused-function -ffunction-sections -fdata-sections -I$B -I$B/.. -I$P -I$R -DDISK_UNDO -DPC_SNAPSHOT"
$CC $F -DDU_TEST -c $P/diskundo.c -o du.o
$CC $F -DDU_TEST -c $B/../pc_keep.c -o keep.o
$CC $F -c $B/keeptest.c -o t.o
$CC $ARCH -nostartfiles -T $R/link.ld -specs=semihost.specs -Wl,--gc-sections -o keeptest.elf $R/crt0.S t.o du.o keep.o -lm > link.txt 2>&1 || { grep -v RWX link.txt; exit 1; }
for s in $(seq ${1:-1} $((${1:-1} + ${2:-10} - 1))); do
  rm -f *.kept0 *.kept1 *.old
  echo "$s ${3:-300} ${4:-0}" > keeptest.cfg
  timeout 500 qemu-system-riscv32 -M virt -cpu rv32 -m 512M -bios none -kernel keeptest.elf -semihosting-config enable=on,target=native -nographic -monitor none -serial none
done
