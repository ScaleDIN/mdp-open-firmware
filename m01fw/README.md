# Open firmware for the MDP-M01

Replacement firmware for the Miniware MDP-M01 handheld (GD32F303VET6), used to control an MDP-P906 over its radio link. Work in progress. The stock bootloader is kept, and the app starts at `0x08008000`.

These screenshots are rendered by the PC simulator (`sim/`) from the real UI code, so the values are simulated.

| Main page | Current limit |
|---|---|
| ![Main page](docs/screenshots/main.png) | ![Main page in CC](docs/screenshots/main_cc.png) |

| Graph | Confirm before applying |
|---|---|
| ![Graph page](docs/screenshots/graph.png) | ![Pending change with Apply and Cancel](docs/screenshots/confirm.png) |

| Presets | Menu |
|---|---|
| ![Presets page](docs/screenshots/presets.png) | ![Menu page](docs/screenshots/menu.png) |

## Controls

Key A switches the output on every page. The strip on the right edge shows what each wheel does on the current page.

| Page | Wheels | Keys |
|---|---|---|
| Main | MENU moves the digit cursor, VALUE changes the digit | B presets, C graph, D reset session counters, E menu |
| Graph | MENU scrolls back, VALUE changes the time window | B hold/run, C main, D clear, E menu |
| Presets | Select a slot | B recall, C save, E back |
| Menu | Select an item | B select, E back |

The menu sets the VALUE wheel direction, whether edits apply live, and the P906 LED colour while the output is off. With **Apply edits: CONFIRM**, a changed voltage or current waits on screen until you press B (APPLY) or C (CANCEL).

Showing the USB-PD contract and adaptor power needs the patched P906 firmware `patched/MDP_P906_v3.01_pdpage_dfu.hex` or later. Without it the rest of the firmware still works.

**The MDP-L1060 electronic load is not supported.** This firmware only speaks the P906 protocol, and the L1060 uses its own radio frames and modes (CC/CV/CR/CP). No L1060 was available to develop or test against. What is known about its protocol so far is in `notes/m01-hardware.md`.

## Pairing

- **Coming from stock firmware:** an existing pairing is taken over on the first start. The address comes from `RX_ADDR.TXT` on the M01's drive and the P906 ID from the stock settings page (layout known from V1.34 only). If several P906s are stored, the first one that answers is used. This import hasn't been tested on hardware yet; pairing with C has (2026-12-25).
- **New pairing:** in the P906 menu start "Match RX Addr..", then on the M01 choose MENU > Pair, or hold **C** while switching on. (The bootloader takes the other two: A held at power-on is DFU mode, B is its hardware-info screen.)
- **Address:** the P906 is given slot 1 of the stock `RX_ADDR.TXT` if there is one, so going back to stock keeps working. Otherwise the address and channel are derived from the M01's own chip ID.
- **Earlier builds gave every P906 the same address.** If you paired with one, the old link keeps working; pair again to move off the shared address.
- Only one P906 at a time is supported.

## USB remote control

From firmware 1.2.0, the micro-USB socket is a serial port, so a PC can read and control the P906 with simple text commands. If the PC stops responding, the output is switched off. If the USB cable is pulled, the M01 loses its power, and the P906 switches off by itself after 5 seconds; that needs P906 firmware `3.01PD6`. Commands, safety rules and a Python example are in [`docs/usb-remote.md`](docs/usb-remote.md).

## Build and flash

Needs the Arm GNU Toolchain, CMake and Ninja. The compiled image is also at `patched/M01_open_firmware.hex` in this repo.

Back up your M01 flash over SWD before flashing anything. SWD is on the micro-USB D+ (SWDIO) and D- (SWCLK) lines; see `notes/m01-hardware.md`.

```
STM32_Programmer_CLI -c port=SWD mode=NORMAL reset=SWrst -d build/m01fw.hex -v -rst
```

`sim/render.sh` builds the simulator, runs its UI checks and writes screenshots to `sim/out/`. `sim/test_stock.sh` tests the pairing import and address code, and `sim/test_remote.sh` the USB remote control.
