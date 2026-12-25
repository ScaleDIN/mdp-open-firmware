#!/bin/sh
# PC tests for USB remote control: the protocol (src/remote.c) against a simulated
# P906, and the USB driver (src/usb.c) against a simulated USB peripheral and PC.
set -e
cd "$(dirname "$0")/.."
mkdir -p sim/out
CC="${HOST_CC:-gcc}"
"$CC" -specs=sim/nomanifest.specs -O1 -Wall -Wextra -Isrc -o sim/out/test_remote.exe sim/test_remote.c src/remote.c
./sim/out/test_remote.exe
"$CC" -specs=sim/nomanifest.specs -O1 -Wall -Wextra -DUSB_SIM -Isrc -o sim/out/test_usb.exe sim/test_usb.c src/usb.c
./sim/out/test_usb.exe
