#!/bin/bash
# Build liftcate for an ESP32-S3 with 16 MB flash and 8 MB octal PSRAM (N16R8).
#   tools/build-s3-16m.sh OUTDIR
# ARDUINO_CLI     arduino-cli command, with its options (default: arduino-cli)
# BOOTLOADER      a bootloader.bin to use instead of the stock one
# CTAGS           folder with a ctags program, when arduino-cli could not install its own
# EXTRA_FLAGS     more compiler defines
# LC_VENDOR       where the fetched C engines are kept (see vendor-s3.sh)
# The partition table is copied into a copy of the sketch: a partitions.csv in the sketch
# folder itself would also change the 4 MB ESP32 builds.
set -e
SRC=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(realpath -m "${1:?usage: build-s3-16m.sh OUTDIR}")
mkdir -p "$OUT/sketch/liftcate" "$OUT/bin"
find "$OUT/sketch/liftcate" -maxdepth 1 -type f -delete
"$SRC/tools/vendor-s3.sh" "$OUT/sketch/liftcate"   # SQLite, MicroQuickJS, wasm3 in src/
cp -p "$SRC"/*.cpp "$SRC"/*.h "$SRC"/*.ino "$SRC/boards/esp32s3-16M/partitions.csv" "$OUT/sketch/liftcate/"
[ -z "$BOOTLOADER" ] || cp -p "$BOOTLOADER" "$OUT/sketch/liftcate/bootloader.bin"
${ARDUINO_CLI:-arduino-cli} compile \
  -b esp32:esp32:esp32s3:PartitionScheme=min_spiffs,FlashSize=16M,PSRAM=opi,FlashMode=dio,USBMode=default \
  --build-property "compiler.cpp.extra_flags=-DLC_S3_16M=1 $EXTRA_FLAGS" \
  --build-property upload.maximum_size=4194304 \
  ${CTAGS:+--build-property runtime.tools.ctags.path="$CTAGS"} --build-path "$OUT/build" --output-dir "$OUT/bin" "$OUT/sketch/liftcate"
# the merged image is padded to 16 MB with 0xFF: cut that off
python3 - "$OUT/bin/liftcate.ino.merged.bin" <<'P'
import sys
d = open(sys.argv[1], "rb").read().rstrip(b"\xff")
open(sys.argv[1], "wb").write(d + b"\xff" * (-len(d) % 4096))
P
ls -l "$OUT/bin"/liftcate.ino*.bin
