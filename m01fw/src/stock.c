/* Stock pairing import: a minimal read-only FAT12/16 reader and the
 * RX_ADDR.TXT parser. No hardware access here, so sim/test_stock.sh can run it. */
#include <string.h>
#include "stock.h"

#define CH_MIN 5u         /* stock allows 2405..2478 MHz */
#define CH_MAX 78u

static uint32_t le(const uint8_t *p, unsigned n)
{
    uint32_t v = 0;
    while (n--) v = v << 8 | p[n];
    return v;
}

typedef struct {
    uint32_t fat, root, data;       /* byte addresses in the flash */
    uint32_t cluster, clusters, root_entries;
    bool fat16;
} vol_t;

/* Accepts only a consistent FAT12/16 boot sector. */
static bool mount(uint32_t base, vol_t *v)
{
    uint8_t b[36];
    flash_read(base, b, sizeof b);
    uint32_t ss = le(b + 11, 2), spc = b[13], res = le(b + 14, 2), nfat = b[16];
    uint32_t root = le(b + 17, 2), total = le(b + 19, 2), fatsz = le(b + 22, 2);
    if (!total) total = le(b + 32, 4);
    if ((b[0] != 0xEB && b[0] != 0xE9) || ss < 512 || ss > 4096 || (ss & (ss - 1))) return false;
    if (!spc || (spc & (spc - 1)) || !res || !nfat || nfat > 2 || !root || !fatsz) return false;
    if (total > (FLASH_BYTES - base) / ss) return false;
    uint32_t rootsec = (root * 32 + ss - 1) / ss, meta = res + nfat * fatsz + rootsec;
    if (total <= meta) return false;
    v->fat = base + res * ss;
    v->root = v->fat + nfat * fatsz * ss;
    v->data = v->root + rootsec * ss;
    v->cluster = spc * ss;
    v->clusters = (total - meta) / spc;
    v->root_entries = root;
    v->fat16 = v->clusters >= 4085;
    return v->clusters < 65525;
}

static uint32_t next_cluster(const vol_t *v, uint32_t c)
{
    uint8_t e[2];
    flash_read(v->fat + (v->fat16 ? c * 2 : c + c / 2), e, 2);
    uint32_t n = le(e, 2);
    if (!v->fat16) n = (c & 1) ? n >> 4 : n & 0xFFF;
    return n;
}

static unsigned read_from(const vol_t *v, char *buf, unsigned size)
{
    for (uint32_t i = 0; i < v->root_entries; i++) {
        uint8_t d[32];
        flash_read(v->root + i * 32, d, sizeof d);
        if (d[0] == 0) break;
        if ((d[11] & 0x18) || memcmp(d, "RX_ADDR TXT", 11) != 0) continue;   /* volume label, LFN, folder */
        uint32_t c = le(d + 26, 2), left = le(d + 28, 4), n = 0;
        if (left > size - 1) left = size - 1;
        while (left && c >= 2 && c < v->clusters + 2) {
            uint32_t k = left < v->cluster ? left : v->cluster;
            flash_read(v->data + (c - 2) * v->cluster, buf + n, k);
            n += k; left -= k;
            c = next_cluster(v, c);
        }
        buf[n] = 0;
        return n;
    }
    return 0;
}

unsigned stock_read_file(char *buf, unsigned size)
{
    /* The volume may start at 0, behind a partition table or after other data. */
    for (uint32_t a = 0; a + 512 <= FLASH_BYTES; a += 512) {
        uint8_t s[2];
        vol_t v;
        flash_read(a + 510, s, 2);
        if (s[0] != 0x55 || s[1] != 0xAA || !mount(a, &v)) continue;
        unsigned n = read_from(&v, buf, size);
        if (n) return n;
    }
    buf[0] = 0;
    return 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    c |= 0x20;
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Addr1=b1:61:a:29:21
 * Freq1[2405,2478]MHz=2416 */
bool stock_parse(const char *txt, int slot, link_addr_t *o)
{
    char key[] = "Addr1=", fkey[] = "Freq1[";
    key[4] = fkey[4] = (char)('1' + slot);
    const char *p = strstr(txt, key), *f = strstr(txt, fkey);
    if (!p || !f) return false;
    p += 6;
    for (int i = 0; i < 5; i++) {
        int v = hexval(*p);
        if (v < 0) return false;
        p++;
        if (hexval(*p) >= 0) v = v * 16 + hexval(*p++);
        if (i < 4 && *p++ != ':') return false;
        o->addr[i] = (uint8_t)v;
    }
    if (hexval(*p) >= 0) return false;
    f = strstr(f, "]MHz=");
    if (!f) return false;
    uint32_t mhz = 0;
    int digits = 0;
    for (f += 5; *f >= '0' && *f <= '9' && digits < 5; f++, digits++) mhz = mhz * 10 + (uint32_t)(*f - '0');
    if (mhz < 2400 + CH_MIN || mhz > 2400 + CH_MAX) return false;
    o->channel = (uint8_t)(mhz - 2400);
    return true;
}

bool stock_id(const uint16_t *page, int slot, uint8_t id[4])
{
    uint8_t any = 0;
    for (int i = 0; i < 4; i++) {
        uint16_t h = page[slot * 4 + i];
        if (h > 0xFF) return false;          /* erased or not an ID */
        id[i] = (uint8_t)h;
        any |= id[i];
    }
    return any != 0;
}

void link_from_uid(const uint32_t uid[3], link_addr_t *o)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < 12; i++) h = (h ^ ((uid[i / 4] >> (8 * (i % 4))) & 0xFF)) * 16777619u;
    uint32_t x = uid[0] ^ (uid[1] << 11 | uid[1] >> 21) ^ (uid[2] << 22 | uid[2] >> 10);
    for (int i = 0; i < 6; ) {
        h += 0x9E3779B9u;                    /* splitmix-style step */
        uint32_t z = h ^ x;
        z = (z ^ z >> 16) * 0x85EBCA6Bu;
        z = (z ^ z >> 13) * 0xC2B2AE35u;
        z ^= z >> 16;
        uint8_t b = (uint8_t)z;
        if (i == 5) { o->channel = (uint8_t)(CH_MIN + (z >> 8) % 71u); break; }  /* 5..75, clear of pairing on 78 */
        if (b == 0x00 || b == 0xFF || b == 0x55 || b == 0xAA) continue;  /* look like noise or preamble */
        o->addr[i++] = b;
    }
}
