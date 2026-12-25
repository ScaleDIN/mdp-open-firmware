"""Render P906 screens on the PC: runs the page code of a P906 v3.01 image in
Unicorn and dumps the 128x32 framebuffer.

usage: python tools/p906ui.py firmware.hex outdir

Checks the PD line on the "Input Current Limit" page (tools/pdfix.py patch 8)
against the same page without it, and writes one PNG per case. The page title
is garbage in these pictures: its font is in the external SPI flash.
"""
import os, struct, sys
from intelhex import IntelHex
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn.arm_const import *
from PIL import Image

CSTART, MAIN, STOP = 0x0802CCA8, 0x080289CC, 0x0803FF00   # CSTART skips the clock setup
FLUSH = (0x08010366, 0x080102B2)        # send part / all of the framebuffer to the display
FB, PAGE = 0x20004B7C, 0x08019284       # 128 columns x 4 bytes; page(limit_mA, editing)
ST, TXQ, CAPS, LIMIT, LANG = 0x200051C4, 0x200052B4, 0x20004D7C, 0x200053F4, 0x200053FF

def load(path):
    ih = IntelHex(); ih.loadhex(path)
    img = bytearray(b'\xff' * 0x40000)
    for a in ih.addresses(): img[a - 0x08000000] = ih[a]
    return bytes(img)

class P906:
    def __init__(s, img):
        s.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        uc.mem_map(0x08000000, 0x40000); uc.mem_write(0x08000000, img)
        uc.mem_map(0x20000000, 0x10000); uc.mem_map(0x40000000, 0x30000); uc.mem_map(0xE0000000, 0x100000)
        for a in FLUSH: uc.mem_write(a, b'\x70\x47')             # bx lr
        sp, = struct.unpack_from('<I', img, 0x8000)
        uc.reg_write(UC_ARM_REG_SP, sp)
        uc.emu_start(CSTART | 1, MAIN, count=20_000_000)             # C startup: .data, .bss
        assert uc.reg_read(UC_ARM_REG_PC) == MAIN, hex(uc.reg_read(UC_ARM_REG_PC))
        s.sp = uc.reg_read(UC_ARM_REG_SP) & ~7
        s.save = bytes(uc.mem_read(0x20000000, 0x10000))
    def reset(s): s.uc.mem_write(0x20000000, s.save)
    def call(s, f, *args):
        uc = s.uc
        saved = {r: 0x11110000 + i for i, r in enumerate((UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
                 UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11))}
        for r, v in saved.items(): uc.reg_write(r, v)
        for i, v in enumerate(args): uc.reg_write((UC_ARM_REG_R0, UC_ARM_REG_R1)[i], v)
        uc.reg_write(UC_ARM_REG_SP, s.sp); uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        uc.emu_start(f | 1, STOP, count=5_000_000)
        assert uc.reg_read(UC_ARM_REG_PC) == STOP, hex(uc.reg_read(UC_ARM_REG_PC))
        assert uc.reg_read(UC_ARM_REG_SP) == s.sp and all(uc.reg_read(r) == v for r, v in saved.items()), 'ABI broken'
    def pd(s, pdos, sent, txq, mv, ma, typ=1):
        w = s.uc.mem_write
        w(CAPS + 0xC4, struct.pack('<H', pdos)); w(TXQ, bytes([txq]))
        w(ST, bytes([typ, sent])); w(ST + 4, struct.pack('<II', mv, ma))
    def limit(s, ma):
        s.uc.mem_write(LANG, b'\x01')                            # English
        s.uc.mem_write(LIMIT, struct.pack('<H', ma))
    def pixels(s):
        fb = s.uc.mem_read(FB, 512)
        return [[(fb[x * 4 + 3 - y // 8] >> (7 - y % 8)) & 1 for x in range(128)] for y in range(32)]

def save(px, path):
    im = Image.new('L', (128, 32)); im.putdata([255 * v for r in px for v in r])
    im.resize((768, 192), Image.NEAREST).save(path)

CASES = [  # name, PDOs, contract valid, request pending, mV, mA
    ('none', 0, 0, 0, 0, 0), ('wait', 5, 0, 1, 20000, 5000), ('renegotiate', 5, 1, 1, 20000, 5000),
    ('20v5a', 5, 1, 0, 20000, 5000), ('20v3a25', 5, 1, 0, 20000, 3250), ('15v3a', 4, 1, 0, 15000, 3000),
    ('9v2a22', 2, 1, 0, 9000, 2220), ('5v3a', 1, 1, 0, 5000, 3000)]

def main(path, out):
    os.makedirs(out, exist_ok=True)
    img = load(path)
    plain = bytearray(img); plain[0x193B8:0x193BC] = bytes.fromhex('1cb070bd')   # stock exit
    new, old = P906(img), P906(bytes(plain))
    for name, pdos, sent, txq, mv, ma in CASES:
        for limit in (0, 100, 3000, 5000, 9900, 10000, 14000):
            for edit in (0, 1):
                for m in (new, old):
                    m.reset(); m.pd(pdos, sent, txq, mv, ma); m.limit(limit)
                    m.call(PAGE, limit, edit)
                a, b = new.pixels(), old.pixels()
                bad = [(x, y) for y in range(32) for x in range(128)
                       if a[y][x] != b[y][x] and not (y >= 24 and 60 <= x < 108)]
                lost = [(x, y) for y in range(24, 32) for x in range(60, 108) if b[y][x] and not a[y][x]]
                assert not bad and not lost, (name, limit, edit, 'changed', bad[:5], 'erased', lost[:5])
                assert any(any(r[60:108]) for r in a[24:])
        new.reset(); new.pd(pdos, sent, txq, mv, ma); new.limit(5000); new.call(PAGE, 5000, 0)
        first = new.pixels(); save(first, f'{out}/pd_{name}.png')
        new.pd(5, 1, 0, 20000, 5000); new.call(PAGE, 5000, 1)          # redraw over an older text
        new.pd(pdos, sent, txq, mv, ma); new.call(PAGE, 5000, 0)
        assert new.pixels() == first, name
    print(len(CASES), 'PD cases ok')

if __name__ == '__main__':
    main(*sys.argv[1:3])
