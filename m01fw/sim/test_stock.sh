#!/bin/sh
# PC test for the stock pairing import and the per-unit address (src/stock.c).
set -e
cd "$(dirname "$0")/.."
mkdir -p sim/out
"${PYTHON:-python}" sim/test_stock.py sim/out
"${HOST_CC:-gcc}" -specs=sim/nomanifest.specs -O1 -Wall -Wextra -Isrc -o sim/out/test_stock.exe sim/test_stock.c src/stock.c
./sim/out/test_stock.exe sim/out/fat*.bin
rm -f sim/out/fat*.bin
