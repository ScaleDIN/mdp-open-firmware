/* PC test for src/usb.c: a model of the USB peripheral's registers, and a PC that
 * enumerates the device and exchanges data. Checks data toggles, buffer
 * sizes, stalls and port open/close. Run: sim/test_remote.sh */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/usb.h"

void USB_LP_CAN1_RX0_IRQHandler(void);

/* ---- the peripheral ---- */
static uint16_t ep[8], pma[256], istr, cntr, daddr;
#define FAIL(...) do { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); exit(1); } while (0)
static int checks;
#define CHECK(x) do { checks++; if (!(x)) FAIL("%s", #x); } while (0)

uint16_t ep_get(int n) { return ep[n]; }
void ep_put(int n, uint16_t v)
{
    uint16_t r = ep[n];
    uint16_t toggled = (uint16_t)((r ^ v) & 0x7070);             /* toggle by writing 1 */
    uint16_t ctr = (uint16_t)(r & v & 0x8080);                   /* cleared by writing 0 */
    ep[n] = (uint16_t)(ctr | toggled | (r & 0x0800) | (v & 0x070F));
}
uint16_t pma_get(unsigned a) { if (a & 1 || a >= 512) FAIL("packet memory address %u", a); return pma[a / 2]; }
void pma_put(unsigned a, uint16_t v) { if (a & 1 || a >= 512) FAIL("packet memory address %u", a); pma[a / 2] = v; }
uint16_t istr_get(void)
{
    uint16_t v = istr & 0x7F00;
    for (int n = 0; n < 8; n++) if (ep[n] & 0x8080) return (uint16_t)(v | 0x8000 | (ep[n] & 0x8000 ? 0x10 : 0) | n);
    return v;
}
void istr_clear(uint16_t b) { istr &= (uint16_t)~b; }
void cntr_put(uint16_t v) { cntr = v; }
void daddr_put(uint16_t v) { daddr = v; }
void btable_put(uint16_t v) { if (v) FAIL("btable"); }

static void irq(void) { USB_LP_CAN1_RX0_IRQHandler(); }

/* ---- the PC ---- */
enum { NAK = -1, STALL = -2 };
static int find(int addr) { for (int n = 0; n < 8; n++) if ((ep[n] & 0xF) == addr && (n == 0 || ep[n] & 0x3030)) return n; return -1; }
static int tog_in[8], tog_out[8];

static int in(int addr, uint8_t *p)                              /* one IN transaction */
{
    int n = find(addr); if (n < 0) FAIL("no endpoint %d", addr);
    int s = ep[n] >> 4 & 3;
    if (s == 1) return STALL;
    if (s != 3) return NAK;
    if ((ep[n] >> 6 & 1) != tog_in[addr]) FAIL("wrong data toggle on IN %d", addr);
    unsigned a = pma[n * 4], len = pma[n * 4 + 1];
    if (len > 64) FAIL("packet of %u bytes", len);
    for (unsigned i = 0; i < len; i++) p[i] = (uint8_t)(pma[(a + i) / 2] >> ((a + i) & 1 ? 8 : 0));
    ep[n] = (uint16_t)(((ep[n] ^ 0x40) & ~0x30) | 0x20 | 0x80);  /* toggle, NAK, done */
    tog_in[addr] ^= 1;
    irq();
    return (int)len;
}
static int out_(int addr, const uint8_t *p, unsigned len, bool setup)
{
    int n = find(addr); if (n < 0) FAIL("no endpoint %d", addr);
    int s = ep[n] >> 12 & 3;
    if (setup) { if (!s || ep[n] & 0x8000) FAIL("setup refused"); tog_out[0] = 0; tog_in[0] = 1; }
    else { if (s == 1) return STALL; if (s != 3) return NAK; if ((ep[n] >> 14 & 1) != tog_out[addr]) FAIL("wrong data toggle on OUT %d", addr); }
    unsigned a = pma[n * 4 + 2], room = (unsigned)((pma[n * 4 + 3] >> 10 & 31) + 1) * 32;
    if (!(pma[n * 4 + 3] & 0x8000) || len > room) FAIL("no room");
    for (unsigned i = 0; i < len; i++) {
        uint16_t *w = &pma[(a + i) / 2];
        *w = (a + i) & 1 ? (uint16_t)((*w & 0xFF) | p[i] << 8) : (uint16_t)((*w & 0xFF00) | p[i]);
    }
    pma[n * 4 + 3] = (uint16_t)((pma[n * 4 + 3] & 0xFC00) | len);
    if (setup) ep[n] = (uint16_t)((ep[n] & ~0x7070) | 0x4000 | 0x0040 | 0x2020 | 0x8800);   /* both NAK, next data = DATA1 */
    else ep[n] = (uint16_t)(((ep[n] ^ 0x4000) & ~0x3800) | 0x2000 | 0x8000);
    tog_out[addr] ^= 1;
    irq();
    return (int)len;
}

/* a whole control transfer; returns bytes received, or STALL */
static int control(uint8_t type, uint8_t req, unsigned val, unsigned idx, uint8_t *data, unsigned len)
{
    uint8_t s[8] = { type, req, (uint8_t)val, (uint8_t)(val >> 8), (uint8_t)idx, (uint8_t)(idx >> 8), (uint8_t)len, (uint8_t)(len >> 8) }, p[64];
    out_(0, s, 8, true);
    if (type & 0x80) {
        unsigned got = 0;
        for (;;) {
            int n = in(0, p);
            if (n == STALL) return STALL;
            if (n < 0) FAIL("control IN not answered");
            if (got + (unsigned)n > len) FAIL("more than asked for");
            memcpy(data + got, p, (size_t)n); got += (unsigned)n;
            if (n < 64 || got == len) break;
        }
        CHECK(out_(0, NULL, 0, false) == 0);                     /* status */
        return (int)got;
    }
    if (len) { int r = out_(0, data, len, false); if (r < 0) return r; }
    int n = in(0, p);
    if (n == STALL) return STALL;
    CHECK(n == 0);
    return 0;
}

static void bus_reset(void)
{
    memset(ep, 0, sizeof ep); daddr = 0; istr |= 0x0400;
    memset(tog_in, 0, sizeof tog_in); memset(tog_out, 0, sizeof tog_out);
    irq();
    CHECK(daddr == 0x80 && !usb_up());
}

static void enumerate(void)
{
    uint8_t d[256];
    bus_reset();
    CHECK(control(0x80, 6, 0x100, 0, d, 64) == 18 && d[0] == 18 && d[7] == 64);
    bus_reset();                                                 /* Windows does it twice */
    CHECK(control(0, 5, 23, 0, NULL, 0) == 0 && daddr == (0x80 | 23));
    CHECK(control(0x80, 6, 0x100, 0, d, 18) == 18 && d[8] == 0xC0 && d[9] == 0x16 && d[10] == 0xE1 && d[11] == 5);
    CHECK(control(0x80, 6, 0x200, 0, d, 9) == 9 && d[2] == 67);
    int n = control(0x80, 6, 0x200, 0, d, 255), eps = 0, ifs = 0, i = 0;
    CHECK(n == 67);
    for (; i < n; i += d[i]) { CHECK(d[i] >= 4 || d[i] == 4); if (d[i + 1] == 5) eps++; if (d[i + 1] == 4) ifs++; }
    CHECK(i == n && eps == 3 && ifs == d[4]);
    CHECK(control(0x80, 6, 0x200, 0, d, 67) == 67);
    CHECK(control(0x80, 6, 0x300, 0x409, d, 255) == 4);
    for (int s = 1; s <= 3; s++) {
        n = control(0x80, 6, 0x300u + (unsigned)s, 0x409, d, 255);
        CHECK(n == d[0] && d[1] == 3 && n > 10);
        char t[64]; int k = 0;
        for (int j = 2; j < n; j += 2) t[k++] = (char)d[j];
        t[k] = 0;
        CHECK(strcmp(t, s == 1 ? "scaledin.github.io" : s == 2 ? "MDP-M01 open firmware" : t) == 0);
        if (s == 3) CHECK(k == 8);
    }
    CHECK(control(0x80, 6, 0x600, 0, d, 10) == STALL);           /* no high speed */
    CHECK(control(0x80, 6, 0x300 + 9, 0x409, d, 255) == STALL);
    CHECK(control(0, 9, 1, 0, NULL, 0) == 0 && usb_up());
    memset(tog_in, 0, sizeof tog_in); memset(tog_out, 0, sizeof tog_out);
    CHECK(control(0x80, 8, 0, 0, d, 1) == 1 && d[0] == 1);
}

static int collect(uint8_t *o)                                   /* read a whole transfer */
{
    int got = 0, n;
    while ((n = in(2, o + got)) != NAK) { CHECK(n >= 0); got += n; if (n < 64) break; }
    return got;
}

int main(void)
{
    static const uint32_t uid[3] = { 0x12345678, 0x9ABCDEF0, 0x0F1E2D3C };
    uint8_t d[4096];
    char c;
    usb_init(uid); usb_attach();
    CHECK(cntr == 0x9C00 && !usb_up() && !usb_getc(&c));
    enumerate();

    /* what a terminal program does */
    uint8_t lc[7] = { 0x80, 0x25, 0, 0, 0, 0, 8 };
    CHECK(control(0xA1, 0x21, 0, 0, d, 7) == 7 && d[1] == 0xC2 && d[6] == 8);
    CHECK(control(0x21, 0x20, 0, 0, lc, 7) == 0);
    CHECK(control(0xA1, 0x21, 0, 0, d, 7) == 7 && !memcmp(d, lc, 7));
    CHECK(control(0x21, 0x22, 3, 0, NULL, 0) == 0 && !usb_closed());

    /* both ways; the PC may not send more until everything has been read */
    CHECK(in(2, d) == NAK);
    for (int k = 0; k < 5; k++) {
        CHECK(out_(3, (const uint8_t *)"STAT?\r\n", 7, false) == 7);
        CHECK(out_(3, (const uint8_t *)"X", 1, false) == NAK);
        for (int i = 0; i < 7; i++) CHECK(usb_getc(&c) && c == "STAT?\r\n"[i]);
        CHECK(!usb_getc(&c));
    }
    CHECK(out_(3, d, 0, false) == 0 && !usb_getc(&c) && out_(3, (const uint8_t *)"ab", 2, false) == 2 && usb_getc(&c) && usb_getc(&c) && c == 'b');

    /* answers of every length, among them whole packets */
    for (unsigned len = 1; len <= 300; len++) {
        char t[301];
        for (unsigned i = 0; i < len; i++) t[i] = (char)('A' + (i * 7 + len) % 50);
        t[len] = 0;
        usb_write(t);
        CHECK(collect(d) == (int)len && !memcmp(d, t, len));
        CHECK(in(2, d) == NAK);
    }

    /* nobody reads: whole answers are dropped, nothing is mixed up */
    for (int i = 0; i < 500; i++) usb_write("0123456789");
    int n = 0, k;
    while ((k = in(2, d + n)) > 0) n += k;
    CHECK(n > 1000 && n % 10 == 0);
    for (int i = 0; i < n; i++) CHECK(d[i] == '0' + i % 10);

    /* close and open: the next program doesn't get old answers */
    while (in(2, d) != NAK) { }
    usb_write("old answer");
    CHECK(control(0x21, 0x22, 0, 0, NULL, 0) == 0 && usb_closed() && !usb_closed());
    CHECK(control(0x21, 0x22, 1, 0, NULL, 0) == 0 && !usb_closed() && in(2, d) == NAK);
    usb_write("new"); CHECK(collect(d) == 3 && !memcmp(d, "new", 3));

    /* clear halt starts again at DATA0 */
    CHECK(control(2, 1, 0, 0x82, NULL, 0) == 0 && control(2, 1, 0, 3, NULL, 0) == 0);
    tog_in[2] = tog_out[3] = 0;
    usb_write("hi"); CHECK(collect(d) == 2 && out_(3, (const uint8_t *)"q", 1, false) == 1 && usb_getc(&c) && c == 'q');

    /* unknown requests are refused, and the next one still works */
    CHECK(control(0x40, 0x99, 0, 0, NULL, 0) == STALL && control(0xC0, 0x99, 0, 0, d, 8) == STALL);
    CHECK(control(0x80, 0, 0, 0, d, 2) == 2);

    /* cable out = the bus goes silent; back again; reset with the port open */
    istr |= 0x0800; irq(); CHECK(!usb_up() && (cntr & 8));
    istr |= 0x1000; irq(); CHECK(usb_up() && !(cntr & 8));
    bus_reset(); CHECK(usb_closed());
    enumerate();
    usb_write("again"); CHECK(collect(d) == 5);
    printf("ok USB driver: %d checks\n", checks);
    return 0;
}
