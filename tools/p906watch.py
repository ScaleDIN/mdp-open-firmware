"""Test the PC control watch and output switching by radio (tools/pdfix.py,
patches 9 and 10) in an emulator.

usage: python tools/p906watch.py patched.hex

Runs the real radio parser, the real main-loop step and the real "output off"
code of the image. Checks that the output goes off when the signal stops, and
that nothing at all changes when there never was one (standalone use).
"""
import struct, sys
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.arm_const import *
from p906ui import P906, load

PARSER, TX = 0x080166D8, 0x2000520C
LOOP_CALL, LOOP_STEP = 0x08028B98, 0x08012F30
RADIO, NOW, OUT_STATE, SEQ_RUN = 0x20000F90, 0x200053B8, 0x20000B72, 0x20005380
WATCH, SET_OUT, SEQ_STOP = 0x2000BF00, 0x0800A8D0, 0x0801D82E
ID = bytes([0x0B, 0x3D, 0xC1, 0xC1])
WRAP = 1_000_000

def bl_target(img, a):
    h1, h2 = struct.unpack_from('<HH', img, a - 0x08000000)
    s = h1 >> 10 & 1; j1 = h2 >> 13 & 1; j2 = h2 >> 11 & 1
    off = (s << 24) | ((~(j1 ^ s) & 1) << 23) | ((~(j2 ^ s) & 1) << 22) | (h1 & 0x3FF) << 12 | (h2 & 0x7FF) << 1
    return a + 4 + (off - (1 << 25) if s else off)

class Unit(P906):
    def __init__(s, img):
        super().__init__(img)
        s.img = img
        s.step = bl_target(img, LOOP_CALL)                 # what the main loop calls there
        s.rx = struct.unpack_from('<I', img, 0x0801710C - 0x08000000)[0]
        s.calls, s.io = [], []
        for f in (SET_OUT, SEQ_STOP):
            s.uc.hook_add(UC_HOOK_CODE, lambda uc, a, n, u: s.calls.append((a, uc.reg_read(UC_ARM_REG_R0))), begin=f, end=f)
        s.uc.hook_add(UC_HOOK_MEM_WRITE, lambda uc, t, a, n, v, u: s.io.append((a, v)), begin=0x40000000, end=0x4002FFFF)
        s.uc.mem_write(0x0800DFB0, b'\x70\x47')            # debug printing to the serial port: skip
        s.fresh()
    def fresh(s):
        s.reset()
        s.w(RADIO + 0x44, bytes(4)); s.calls.clear(); s.io.clear()
        s.uc.mem_write(0x40000000, bytes(0x30000))
        # the ID the unit reports must be the one the test sends
        for order in (ID, ID[::-1]):
            s.w(RADIO + 0x44, order)
            s.w(0x2000A000, bytes(4))
            s.uc.reg_write(UC_ARM_REG_R0, struct.unpack('<I', order)[0])
            s.call(0x08016410, struct.unpack('<I', order)[0], 0x2000A000)
            if s.r(0x2000A000, 4) == ID: break
        else: raise AssertionError('device ID')
        s.w(0x2000A000, bytes(4)); s.calls.clear(); s.io.clear()
    def w(s, a, b): s.uc.mem_write(a, bytes(b))
    def r(s, a, n): return bytes(s.uc.mem_read(a, n))
    def now(s, ms): s.w(NOW, struct.pack('<I', ms % WRAP))
    def output(s, on, page=0):
        s.w(RADIO + 11, [on]); s.w(RADIO + 12, [page]); s.w(OUT_STATE, struct.pack('<H', 2 if on else 0))
    def is_on(s): return s.r(RADIO + 11, 1)[0], struct.unpack('<H', s.r(OUT_STATE, 2))[0]
    def frame(s, typ, payload, spoil=0):
        f = bytes([typ, len(payload)]) + bytes(payload)
        x = 0x88
        for b in f: x ^= b
        s.w(s.rx, (f + bytes([x ^ spoil])).ljust(32, b'\0')); s.w(TX, bytes(32)); s.w(RADIO + 1, [0])
        s.call(PARSER)
        ok = s.uc.reg_read(UC_ARM_REG_R0) == 0
        return s.r(TX, 32) if ok and s.r(RADIO + 1, 1)[0] == 1 else None
    def watch(s, sec, **k): return s.frame(0x0E, ID + bytes([sec]), **k)
    def loop(s): s.calls.clear(); s.call(s.step); return [a for a, _ in s.calls]

def main(path):
    img = load(path)
    stock = bytearray(img); stock[LOOP_CALL - 0x08000000:LOOP_CALL - 0x08000000 + 4] = bytes.fromhex('eaf7caf9')
    u, n, plain = Unit(img), 0, Unit(bytes(stock))
    assert plain.step == LOOP_STEP != u.step
    off = [SET_OUT]

    # the request and its answer
    u.now(1000); a = u.watch(5)
    x = 0x88 ^ 0x0E ^ 2 ^ 1 ^ 5
    assert a[:5] == bytes([0x0E, 2, 1, 5, x]) and not any(a[5:]), a.hex()

    # on time, late, and exactly at the limit, also where the clock starts again
    for start in (0, 1, 1000, WRAP - 5001, WRAP - 5000, WRAP - 3000, WRAP - 1):
        for sec in (1, 5, 60):
            for page in range(10):
                u.fresh(); u.output(1, page); u.now(start); assert u.watch(sec)
                for t in (0, 1, sec * 1000 - 1, sec * 1000):
                    u.now(start + t); assert u.loop() == [] and u.is_on() == (1, 2), (start, sec, page, t)
                u.now(start + sec * 1000 + 1); assert u.loop() == off and u.is_on() == (0, 0), (start, sec, page)
                u.output(1, page); u.now(start + sec * 5000 + 7); assert u.loop() == [] and u.is_on() == (1, 2)   # once only
                n += 1

    # kept alive for ten minutes, across the clock's restart
    u.fresh(); u.output(1); t = WRAP - 300_000
    for k in range(600):
        u.now(t + k * 1000); assert u.watch(5); assert u.loop() == []
    assert u.is_on() == (1, 2)
    # ended by the M01: nothing happens however long it takes
    assert u.watch(0)[3] == 0
    for k in (0, 6000, 100_000, 900_000): u.now(t + 600_000 + k); assert u.loop() == [] and u.is_on() == (1, 2)

    # frames that must not count: wrong ID, checksum, length, time
    near = [lambda i=i: u.frame(0x0E, bytes(b ^ (j == i) for j, b in enumerate(ID)) + b'\5') for i in range(4)]
    for bad in (*near, lambda: u.frame(0x0E, bytes([1, 2, 3, 4, 5])), lambda: u.watch(5, spoil=1), lambda: u.frame(0x0E, ID),
                lambda: u.frame(0x0E, ID + b'\5\5'), lambda: u.watch(61), lambda: u.watch(255), lambda: u.frame(0x0F, ID + b'\5')):
        u.fresh(); u.output(1); u.now(100); assert bad() is None
        assert u.r(WATCH, 12) == bytes(12); u.now(500_000); assert u.loop() == []
        u.now(100); assert u.watch(5); u.now(4000); bad(); u.now(5101); assert u.loop() == off        # nor extend it
        n += 1

    # a running sequence is stopped too
    for page in (0, 1, 2, 7, 8):
        u.fresh(); u.output(1, page); u.w(SEQ_RUN, [1]); u.now(0); u.watch(3); u.now(3001)
        assert u.loop() == [SEQ_STOP, SET_OUT] and u.is_on() == (0, 0) and u.r(SEQ_RUN, 1) == b'\0', page

    # the pins end up as after the firmware's own "output off"
    for page in (0, 1, 5):
        u.fresh(); u.output(1, page); u.now(0); u.watch(3); u.now(3001); u.io.clear(); u.loop(); mine = list(u.io)
        plain.fresh(); plain.output(1, page); plain.now(3001); plain.io.clear(); plain.call(SET_OUT, 0); ref = list(plain.io)
        assert ref and mine[:len(ref)] == ref, page
        assert u.r(0x40010C00, 0x1400) == plain.r(0x40010C00, 0x1400)

    # standalone: never a request -> the same memory and pins as without the patch, whatever is in our RAM
    for junk in (bytes(12), b'\xff' * 12, bytes(range(12)), struct.pack('<III', 0x57415442, 0, 0)):
        for on in (0, 1):
            for page in range(10):
                for ms in (0, 5000, 999_999):
                    m = []
                    for v in (u, plain):
                        v.fresh(); v.output(on, page); v.now(ms); v.w(WATCH, junk); v.io.clear(); v.call(v.step)
                        m.append((v.r(0x20000000, 0x9800), v.r(0x2000A000, 0x2000), list(v.io)))
                    assert m[0] == m[1], (junk, on, page, ms)
                    n += 1

    # output on/off by radio, on every page and menu item, with and without a stored sequence
    HW_ON, HW_OFF, SEQ_LOAD, SUB, LIST, COUNT = 0x08017C90, 0x08017C4E, 0x0801D6EE, 0x20000F97, 0x20000F98, 0x20004978
    ev = []
    for v in (u, plain):
        for f in (HW_ON, HW_OFF, SEQ_LOAD):
            v.uc.hook_add(UC_HOOK_CODE, lambda uc, a, n, x: ev.append(a), begin=f, end=f)
    def radio(v, want, on, page, sub, lst, cnt, seq, pc):
        v.fresh(); v.output(on, page); v.now(0)
        if pc: assert v.watch(5)
        v.w(SUB, [sub & 255]); v.w(LIST, [lst]); v.w(COUNT, struct.pack('<H', cnt)); v.w(SEQ_RUN, [seq])
        ev.clear(); v.frame(7, ID + bytes([0, 1, 0x0C, 0, want]))
        v.call(LOOP_STEP)
        return list(ev), v.is_on()
    for page in range(10):
        for sub in range(-1, 8):
            for lst, cnt in ((0, 0), (1, 0), (1, 3)):
                for on in (0, 1):
                    for pc in (0, 1):
                        for seq in (0, 1):
                            e, now = radio(u, 0, on, page, sub, lst, cnt, seq, pc)
                            assert HW_OFF in e and HW_ON not in e and SEQ_LOAD not in e and now == (0, 0), (page, sub, lst, cnt, on, pc, seq)
                            assert u.r(SEQ_RUN, 1) == b'\0'
                        if (page, sub, cnt, pc) == (2, 4, 3, 0): continue    # stock: starts the sequence, from the SPI flash
                        e, now = radio(u, 1, on, page, sub, lst, cnt, 0, pc)
                        if pc: assert e == [HW_ON] and now == (1, 3), (page, sub, lst, cnt, on)
                        n += 1
    # away from the sequence page, the result is that of the stock code
    old = bytearray(img); old[0x12E9E:0x12EA2] = bytes.fromhex('4a480178'); old = Unit(bytes(old))
    for page in (0, 1, 2, 5, 7):
        for want in (0, 1):
            for on in (0, 1):
                m = []
                for v in (u, old):
                    v.fresh(); v.output(on, page); v.now(0); v.w(SUB, [0]); v.frame(7, ID + bytes([0, 1, 0x0C, 0, want])); v.call(LOOP_STEP)
                    m.append((v.is_on(), v.r(0x20000000, 0x5000), v.r(0x40010C00, 0x1400)))
                assert m[0] == m[1], (page, want, on)

    # the P906 restarting while watched: at worst "off" is sent once to an output that is off
    u.fresh(); u.w(WATCH, struct.pack('<III', 0x57415443, 700_000, 5000)); u.now(3)
    assert u.loop() == off and u.loop() == [] and u.is_on() == (0, 0)

    # the older requests still work
    u.fresh(); assert u.frame(0x0D, ID)[:3] == bytes([0x0D, 12, 1]) and u.frame(0x0D, b'\1\2\3\4') is None
    print('PC control watch and radio output ok,', n, 'cases')

if __name__ == '__main__':
    main(sys.argv[1])
