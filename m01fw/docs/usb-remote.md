# USB remote control

The M01's micro-USB socket is a serial port. A program on a PC can read and control the P906 through it, over the M01's radio link. The M01's screen and controls keep working.

**Status:** M01 firmware 1.2.0 with P906 firmware 3.01PD6 or later.

- Tested on one M01 and one P906 with a Windows 11 PC: reading, setting, and loads up to 10 V and 2 A; switching off after silence, after closing the port and with key A.
- Tested on the same units: with the USB cable pulled, the P906 switched its output off 4 to 5 seconds later.

## Connect

1. Flash M01 firmware 1.2.0 or later, and preferably P906 firmware 3.01PD7. MENU shows the version at the bottom.
2. Pair the M01 with the P906 as usual.
3. Connect the M01 to the PC with a USB **data** cable. Many charging cables have no data wires.
4. A serial port appears: `COMx` on Windows 10 and later ("USB Serial Device"), `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem…` on macOS. No driver is needed.

Any speed setting works. Your user may need to be in the `dialout` group on Linux.

To try it by hand, open the port in a terminal program that sends whole lines, with CR, LF or both at the end. Type `STAT?`.

## Rules

- Send one line, wait for its one-line answer, then send the next. Every command gets exactly one answer.
- Upper or lower case doesn't matter. A line has at most 63 characters.
- The answer is a value, `OK`, or `ERR` with a number and a text.
- `OK` after `VOLT`, `CURR` or `OUTP` means the P906 has **confirmed** the change. That takes about 0.2 s, and up to about 3 s if radio packets are lost. Use a read timeout of 5 s.

## Safety

- Reading is always possible. To change anything, the PC must first take control with `REMOTE ON`. Switching off with `OUTP OFF` always works.
- While the PC is in control, **the M01 switches the output off by itself** when:
  - it has heard no valid command for 3 s (or the time given with `REMOTE ON`)
  - the program closes the port, or crashes and the system closes it
  - the PC goes to sleep but still powers the USB port
- Someone at the M01 always wins:
  - **A** switches the output off
  - changing a setting ends the PC's control and leaves the output as it is
  - looking at other pages has no effect
- After `REMOTE ON`, both `VOLT` and `CURR` must be set before `OUTP ON`, so an old setting is never switched on by accident.
- The title on the screen shows **REMOTE** while the PC is in control.

### If the USB cable is pulled

The USB port is also the M01's power supply, so the M01 stops at once and can't switch anything off. Two things cover this:

1. **The P906 switches off by itself.** While a PC is in control, the M01 tells the P906 so about once a second. If the P906 hears nothing for 5 seconds, it switches its output off and stops a running sequence. This also covers a lost radio link and an M01 that hangs. **It needs P906 firmware 3.01PD6 or later** (`patched/MDP_P906_v3.01_watch_dfu.hex`). `STAT?` shows `watch=1` when it is active.
2. **The M01 switches off when it has power again**, if a PC was in control. This is all there is with older P906 firmware: until then, **the output stays on**.

The P906 only does this under PC control. Used by itself, with a stock M01, or with the M01 by hand, it never switches off for this reason. When PC control ends normally, the watch ends too.

With P906 firmware before 3.01PD7, don't open the P906's "Program Output" page (5/6) while a PC is in control: there, `OUTP OFF` is ignored or can start the sequence.

Don't rely on any of this as an emergency stop, or for a setup that could do damage within those 5 seconds. Set a current limit that what you connected can take. To stop at once, press **A** on the M01, or switch off at the P906.

## Commands

| Command | Answer | Meaning |
|---|---|---|
| `*IDN?` | `ScaleDIN,MDP-M01 open firmware,0,1.2.0` | Name and firmware version |
| `STAT?` | see below | Everything at once |
| `MEAS?` | `5.001,0.250` | Measured output voltage (V) and current (A) |
| `VOLT?` `CURR?` | `5.000` | Set voltage and current limit, as the P906 reports them |
| `OUTP?` | `ON` or `OFF` | Output |
| `INPUT?` | see below | What powers the P906 |
| `REMOTE?` | `ON` or `OFF` | Is a PC in control? |
| `PING` | `OK` | Does nothing except show that the PC is still there |
| `HELP` | list of commands | |
| `REMOTE ON` | `OK` | Take control. Switches off after 3 s without a command |
| `REMOTE ON 10` | `OK` | The same with 10 s; 1 to 60 is possible |
| `VOLT 5.25` | `OK` | Set the voltage, 0 to 30 V, at most 3 decimals |
| `CURR 0.5` | `OK` | Set the current limit, 0 to 10 A, at most 3 decimals |
| `OUTP ON` | `OK` | Switch on |
| `OUTP OFF` | `OK` | Switch off. Works without control too |
| `REMOTE OFF` | `OK` | Switch off, then give up control |

`STAT?` answers with `name=value` pairs. New names may be added, so look them up by name:

```
link=1 remote=1 out=CV set_v=5.000 set_a=0.500 v=5.001 a=0.250 in_v=20.056 in_a=0.110 temp=35.5 err=0 lock=0 n=1234 age=40 watch=1
```

| Name | Meaning |
|---|---|
| `link` | 1: the P906 answers. With 0, only `link` and `remote` are given |
| `remote` | 1: a PC is in control |
| `out` | `OFF`, `CV`, `CC` or `ON`. The P906 says `ON` for about the first 2 s after switching on, whatever the output does, and may say `CC` for a moment while the voltage is stepping up. It also says `CV` when its input limit holds the voltage down: see [Input limit](#input-limit) |
| `set_v`, `set_a` | Set voltage and current limit |
| `v`, `a` | Measured output. `nan` until the M01 has read the P906's calibration |
| `in_v`, `in_a` | Input voltage and current of the P906 |
| `temp` | Temperature of the P906, °C |
| `err`, `lock` | Error and lock flags as the P906 sends them |
| `n` | Number of readings so far. It goes up with each new one |
| `age` | Age of this reading in ms |
| `watch` | 1: the P906 has confirmed that it switches off by itself if the M01 goes quiet. It takes up to a second after `REMOTE ON` |

`INPUT?` needs the patched P906 firmware from this repo:

| Answer | Meaning |
|---|---|
| `pd=1 type=fixed v=20.000 a=5.000 adaptor_w=100` | USB-C PD contract. `type` can also be `pps` |
| `pd=wait` | Still negotiating |
| `pd=0` | Barrel jack, or a USB-C charger without PD |
| `pd=unknown` | The P906 firmware doesn't report it |

| Error | Meaning |
|---|---|
| `ERR 1` | Unknown command, or line too long |
| `ERR 2` | Value missing, wrong or out of range |
| `ERR 3` | The PC isn't in control. The text says why, for example because time ran out |
| `ERR 4` | No link to the P906, or no reading yet |
| `ERR 5` | The P906 didn't confirm the change. After `OUTP ON`, the M01 then switches off |
| `ERR 6` | Stopped before it was done |
| `ERR 7` | Set `VOLT` and `CURR` first |
| `ERR 8` | Still switching off |

Go by the number. The texts may change.

## Measuring

The M01 reads the P906 about 10 times a second, and less often while it is sending settings. After a change, the next reading may be from before the output settled. Wait at least 0.3 s, or until `n` has gone up by 2 or more, before you use a reading. For anything faster, use an oscilloscope.

### Input limit

The P906 limits the current it draws from its own supply ("Input Current Limit", page 1/6 of its menu). When it reaches that limit, it lowers the output voltage, but **`out` stays `CV` and `err` stays 0**. For example, set to 12 V with a 24 V supply and a 3 A limit, it gave only 7.5 V at 8 A.

So compare `v` with `set_v`. If `v` is clearly lower while `out` is `CV`, check `in_a` against the limit. Raise the limit only as far as the P906's supply and its cable allow.

## Example in Python

[`tools/m01.py`](../tools/m01.py) is a small module. It needs `pyserial`.

```python
from m01 import M01

with M01('COM7') as m:
    m.control()                    # REMOTE ON
    m.set(1.0, 0.1)                # 1 V, at most 0.1 A
    m.output(True)
    for volts in (1.0, 2.0, 3.0):
        m.set(volts, 0.1)
        m.wait(0.5)                # waits and sends PING; time.sleep() would let the time run out
        print(volts, *m.measure())
# leaving the block switches the output off
```

`python m01.py` lists possible ports, and `python m01.py COM7` shows the status without changing anything.

## USB details

- CDC-ACM serial port, VID `16C0`, PID `05E1`. This ID is shared by many hobby devices, under the rules of the V-USB project. Recognise the M01 by its product name `MDP-M01 open firmware` or by `*IDN?`, not by the ID alone.
- The serial number is a hash of the chip's ID, so a unit keeps its port name.
- The port is not there while the M01 is starting, or in the bootloader's DFU mode.
- Debugging over SWD uses the same two wires. SWD stays enabled in this firmware.
- Code: `src/usb.c` (USB), `src/remote.c` (commands). `sim/test_remote.sh` tests both on a PC.
