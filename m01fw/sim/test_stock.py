"""Write FAT test images for test_stock.c: python test_stock.py outdir"""
import struct, sys

SIZE = 8 << 20
TXT = "".join("Addr%d=%s\r\nFreq%d[2405,2478]MHz=%d\r\n" % (i + 1, a, i + 1, f) for i, (a, f) in enumerate(
    [("b1:61:a:29:21", 2416)] + [("11:22:33:44:5%d" % i, 2430 + i) for i in range(4)] + [("1:2:3:4:fe", 2478)])).encode()

def image(ss, base, chain, fat16=False):
    total = (SIZE - base) // ss
    nroot, fatsz = 512, (40 * 512 if fat16 else 12 * 512) // ss or 1
    if not fat16: fatsz = max(fatsz, 1) if ss == 4096 else 12
    if fat16: fatsz = 64
    spc = 1 if fat16 or ss == 4096 else 8
    vol = bytearray(b"\xff" * (total * ss))
    vol[0:ss] = bytes(ss)
    vol[0:3] = b"\xeb\xfe\x90"
    struct.pack_into("<HBHBHHBH", vol, 11, ss, spc, 1, 1, nroot, total, 0xF8, fatsz)
    vol[510:512] = b"\x55\xaa"
    fat, root = ss, ss + fatsz * ss
    data = root + nroot * 32
    vol[fat:data] = bytes(data - fat)
    def entry(c, v):
        if fat16: struct.pack_into("<H", vol, fat + 2 * c, v & 0xFFFF)
        else:
            o = fat + c + c // 2; old, = struct.unpack_from("<H", vol, o)
            struct.pack_into("<H", vol, o, old & 0x000F | v << 4 if c & 1 else old & 0xF000 | v)
    cl = spc * ss
    text = TXT + b"; padding\r\n" * ((cl * (len(chain) - 1)) // 11 + 1) if len(chain) > 1 and cl < 1024 else TXT
    for i, c in enumerate(chain):
        entry(c, chain[i + 1] if i + 1 < len(chain) else 0xFFFF if fat16 else 0xFFF)
        part = text[i * cl:(i + 1) * cl]
        vol[data + (c - 2) * cl:data + (c - 2) * cl + len(part)] = part
    def dirent(n, name, attr, c=0, size=0):
        vol[root + 32 * n:root + 32 * n + 32] = struct.pack("<11sB14xHI", name, attr, c, size)
    dirent(0, b"M01_APP    ", 0x08)
    dirent(1, b"\xe5X_ADDR TXT", 0x20, 9, 5)
    dirent(2, b"RX_ADDR TXT", 0x0F)
    dirent(3, b"RX_ADDR TXT", 0x20, chain[0], len(text))
    out = bytearray(b"\xff" * SIZE)
    if base: out[0:512] = bytes(510) + b"\x55\xaa"          # partition table sector
    out[base:base + len(vol)] = vol
    return out

for name, args in {"fat12_4k": (4096, 0, [7]), "fat12_512_chain": (512, 63 * 512, [5]),
                   "fat12_4k_offset": (4096, 0x100000, [2]), "fat16_chain": (512, 0, [300, 9, 77], True)}.items():
    open("%s/%s.bin" % (sys.argv[1], name), "wb").write(image(*args))
