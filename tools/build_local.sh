#!/bin/sh
# Local Okami 2.0 build helper (spes / spesn, Murali DT)
# Usage: tools/build_local.sh [defconfig] [jobs]
set -e
DEFCONFIG="${1:-vendor/spes-perf_defconfig}"
JOBS="${2:-4}"
OUT="$(pwd)/../build/local"
mkdir -p "$OUT"

git submodule update --init --recursive

make O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 CC=clang "$DEFCONFIG"
make -j"$JOBS" O="$OUT" ARCH=arm64 LLVM=1 LLVM_IAS=1 CC=clang \
    Image.gz dtbo.img

echo "Built: $OUT/arch/arm64/boot/Image.gz"
echo "Built: $OUT/arch/arm64/boot/dtbo.img"
echo "uname: $(strings "$OUT/arch/arm64/boot/Image.gz" | head -1)"
