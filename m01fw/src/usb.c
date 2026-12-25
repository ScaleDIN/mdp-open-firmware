/* USB full-speed device, one CDC-ACM serial port. Written for the USB peripheral
 * of the STM32F103 / GD32F303: 8 endpoint registers and 512 bytes of packet
 * memory, seen by the CPU as 16-bit words 4 bytes apart.
 *
 * Board: D- PA11, D+ PA12. PA10 feeds the 1.5k pull-up on D+, so PA10 high =
 * visible to the PC. D+/D- are also SWDIO/SWCLK (PA13/PA14); the stock firmware
 * runs USB with SWD enabled too.
 *
 * With USB_SIM defined the registers are functions of sim/test_usb.c. */
#include <string.h>
#include "usb.h"

#ifdef USB_SIM
uint16_t ep_get(int n);           void ep_put(int n, uint16_t v);
uint16_t pma_get(unsigned a);     void pma_put(unsigned a, uint16_t v);
uint16_t istr_get(void);          void istr_clear(uint16_t bits);
void cntr_put(uint16_t v);        void daddr_put(uint16_t v);      void btable_put(uint16_t v);
#define IRQ_OFF() ((void)0)
#define IRQ_ON()  ((void)0)
#else
#include "board.h"
#define PULLUP_PIN 10
static uint16_t ep_get(int n)              { return (uint16_t)((volatile uint32_t *)USB_BASE)[n]; }
static void ep_put(int n, uint16_t v)      { ((volatile uint32_t *)USB_BASE)[n] = v; }
static uint16_t pma_get(unsigned a)        { return *(volatile uint16_t *)(USB_PMAADDR + a * 2u); }
static void pma_put(unsigned a, uint16_t v) { *(volatile uint16_t *)(USB_PMAADDR + a * 2u) = v; }
static uint16_t istr_get(void)             { return USB->ISTR; }
static void istr_clear(uint16_t bits)      { USB->ISTR = (uint16_t)~bits; }
static void cntr_put(uint16_t v)           { USB->CNTR = v; }
static void daddr_put(uint16_t v)          { USB->DADDR = v; }
static void btable_put(uint16_t v)         { USB->BTABLE = v; }
#define IRQ_OFF() NVIC_DisableIRQ(USB_LP_CAN1_RX0_IRQn)
#define IRQ_ON()  NVIC_EnableIRQ(USB_LP_CAN1_RX0_IRQn)
#endif

/* endpoint register */
#define CTR_RX  0x8000u
#define SETUP   0x0800u
#define CTR_TX  0x0080u
#define KEEP    0x070Fu            /* type, kind, address: plain bits */
#define DTOGS   0x4040u
#define STATS   0x3030u
enum { ST_DISABLED, ST_STALL, ST_NAK, ST_VALID };
enum { T_BULK = 0x0000, T_CONTROL = 0x0200, T_INTERRUPT = 0x0600 };
/* interrupt status / enable */
#define I_CTR   0x8000u
#define I_WKUP  0x1000u
#define I_SUSP  0x0800u
#define I_RESET 0x0400u
#define FSUSP   0x0008u
#define I_ALL   (I_CTR | I_WKUP | I_SUSP | I_RESET)

/* packet memory: table for 4 endpoints, then the buffers */
#define EP_SIZE  64u
#define B_EP0RX  0x040u
#define B_EP0TX  0x080u
#define B_EP1TX  0x0C0u            /* notifications: never sent, but CDC wants the endpoint */
#define B_EP2TX  0x100u            /* to the PC */
#define B_EP3RX  0x140u            /* from the PC */
#define TX_ADDR(n)  ((unsigned)(n) * 8u)
#define TX_COUNT(n) ((unsigned)(n) * 8u + 2u)
#define RX_ADDR(n)  ((unsigned)(n) * 8u + 4u)
#define RX_COUNT(n) ((unsigned)(n) * 8u + 6u)
#define RX_64       0x8400u        /* room for 64 bytes */

/* ---- descriptors ---- */
/* 16C0:05E1 is a free shared ID for CDC-ACM devices that are told apart by their
 * names (V-USB project, USB-IDs-for-free.txt). Look for the names or use *IDN?. */
static const uint8_t dev_desc[18] = {
    18, 1, 0x00, 0x02, 2, 0, 0, EP_SIZE, 0xC0, 0x16, 0xE1, 0x05, 0x10, 0x01, 1, 2, 3, 1 };
#define CFG_LEN 67
static const uint8_t cfg_desc[CFG_LEN] = {
    9, 2, CFG_LEN, 0, 2, 1, 0, 0x80, 250,                 /* bus powered, up to 500 mA: it may be charging */
    9, 4, 0, 0, 1, 2, 2, 1, 0,                            /* interface 0: CDC control, ACM */
    5, 0x24, 0, 0x10, 0x01,                               /* CDC 1.10 */
    5, 0x24, 1, 0, 1,                                     /* no call management; data on interface 1 */
    4, 0x24, 2, 2,                                        /* line coding and line state */
    5, 0x24, 6, 0, 1,                                     /* union of 0 and 1 */
    7, 5, 0x81, 3, 8, 0, 255,
    9, 4, 1, 0, 2, 0x0A, 0, 0, 0,                         /* interface 1: data */
    7, 5, 0x82, 2, EP_SIZE, 0, 0,
    7, 5, 0x03, 2, EP_SIZE, 0, 0,
};
static char serial[9];
static const char *const names[] = { "scaledin.github.io", "MDP-M01 open firmware", serial };

/* ---- state (written in the interrupt) ---- */
static volatile bool configured, suspended, port_open, closed;
static uint8_t cfg_value, new_addr;
static uint8_t coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0, 0, 8 };   /* 115200 8N1; stored, has no effect */

static uint8_t ctl[128];           /* control transfer to the PC */
static unsigned ctl_len, ctl_pos;
static bool ctl_zlp, want_coding;

#define TXN 1024u
static char txb[TXN];
static volatile unsigned tx_head, tx_tail;
static bool tx_busy, tx_full_packet;
static uint8_t rxb[EP_SIZE];
static volatile unsigned rx_len, rx_pos;

/* ---- registers ---- */
/* Status and data-toggle bits change when written as 1; CTR bits are cleared by 0. */
static void ep_stat(int n, bool tx, unsigned s)
{
    unsigned sh = tx ? 4 : 12;
    uint16_t r = ep_get(n);
    ep_put(n, (uint16_t)((r & KEEP) | CTR_RX | CTR_TX | ((r ^ (s << sh)) & (3u << sh))));
}

static void ep_setup(int n, unsigned type, unsigned rx, unsigned tx)
{
    uint16_t r = ep_get(n);
    ep_put(n, (uint16_t)(type | (unsigned)n | (r & DTOGS) | ((r ^ (rx << 12 | tx << 4)) & STATS)));
}

static void pma_write(unsigned a, const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i += 2)
        pma_put(a + i, (uint16_t)(p[i] | (i + 1 < n ? p[i + 1] << 8 : 0)));
}

static void pma_read(unsigned a, uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; i += 2) {
        uint16_t v = pma_get(a + i);
        p[i] = (uint8_t)v;
        if (i + 1 < n) p[i + 1] = (uint8_t)(v >> 8);
    }
}

static void ep_send(int n, unsigned buf, const uint8_t *p, unsigned len)
{
    pma_write(buf, p, len);
    pma_put(TX_COUNT(n), (uint16_t)len);
    ep_stat(n, true, ST_VALID);
}

/* ---- data endpoints ---- */
static void tx_kick(void)          /* call with the USB interrupt off, or from it */
{
    if (tx_busy || !configured) return;
    uint8_t p[EP_SIZE];
    unsigned n = 0;
    while (n < EP_SIZE && tx_tail != tx_head) { p[n++] = (uint8_t)txb[tx_tail]; tx_tail = (tx_tail + 1) % TXN; }
    if (!n && !tx_full_packet) return;
    tx_full_packet = n == EP_SIZE;  /* a transfer ends with a packet that isn't full */
    tx_busy = true;
    ep_send(2, B_EP2TX, p, n);
}

static void data_reset(bool on)
{
    tx_head = tx_tail = 0; tx_busy = tx_full_packet = false;
    rx_len = rx_pos = 0;
    ep_setup(1, T_INTERRUPT, ST_DISABLED, on ? ST_NAK : ST_DISABLED);
    ep_setup(2, T_BULK, ST_DISABLED, on ? ST_NAK : ST_DISABLED);
    ep_setup(3, T_BULK, on ? ST_VALID : ST_DISABLED, ST_DISABLED);
}

static void set_open(bool open)
{
    if (open && !port_open) {       /* a new program: drop answers meant for the previous one */
        ep_stat(2, true, ST_NAK);
        tx_head = tx_tail = 0; tx_busy = tx_full_packet = false;
    }
    if (!open && port_open) closed = true;
    port_open = open;
}

/* ---- control endpoint ---- */
static void ctl_next(void)
{
    unsigned n = ctl_len - ctl_pos;
    if (n > EP_SIZE) n = EP_SIZE;
    if (!n) { if (!ctl_zlp) return; ctl_zlp = false; }
    ep_send(0, B_EP0TX, ctl + ctl_pos, n);
    ctl_pos += n;
}

static void ctl_reply(const void *p, unsigned len, unsigned asked)
{
    if (len > sizeof ctl) len = sizeof ctl;
    unsigned n = len < asked ? len : asked;
    if (n) memcpy(ctl, p, n);
    ctl_len = n; ctl_pos = 0;
    ctl_zlp = n == 0 || (n < asked && n % EP_SIZE == 0);
    ctl_next();
}

static bool get_descriptor(unsigned type, unsigned index, unsigned asked)
{
    if (type == 1) { ctl_reply(dev_desc, sizeof dev_desc, asked); return true; }
    if (type == 2 && index == 0) { ctl_reply(cfg_desc, sizeof cfg_desc, asked); return true; }
    if (type == 3 && index == 0) { static const uint8_t lang[4] = { 4, 3, 0x09, 0x04 }; ctl_reply(lang, 4, asked); return true; }
    if (type == 3 && index <= sizeof names / sizeof *names) {
        uint8_t d[64];
        unsigned n = 2;
        for (const char *s = names[index - 1]; *s && n < sizeof d; s++) { d[n++] = (uint8_t)*s; d[n++] = 0; }
        d[0] = (uint8_t)n; d[1] = 3;
        ctl_reply(d, n, asked);
        return true;
    }
    return false;
}

static bool on_setup(const uint8_t s[8])
{
    unsigned req = s[1], val = s[2] | s[3] << 8, idx = s[4] | s[5] << 8, len = s[6] | s[7] << 8;
    static const uint8_t zero[2];
    want_coding = false;
    ctl_len = ctl_pos = 0; ctl_zlp = false;
    switch (s[0] << 8 | req) {
    case 0x8006: return get_descriptor(val >> 8, val & 0xFF, len);
    case 0x0005: new_addr = (uint8_t)(val & 0x7F); ctl_reply(NULL, 0, 0); return true;    /* used after the reply */
    case 0x0009:
        if (val > 1) return false;
        cfg_value = (uint8_t)val;
        configured = val == 1;
        set_open(false);
        data_reset(configured);
        ctl_reply(NULL, 0, 0);
        return true;
    case 0x8008: ctl_reply(&cfg_value, 1, len); return true;
    case 0x8000: case 0x8100: case 0x8200: ctl_reply(zero, 2, len); return true;           /* status */
    case 0x810A: ctl_reply(zero, 1, len); return idx < 2;
    case 0x010B: if (val || idx > 1) return false; ctl_reply(NULL, 0, 0); return true;
    case 0x0201:                                                                           /* clear halt */
        if (val || !configured) return false;
        if (idx == 0x82) { ep_setup(2, T_BULK, ST_DISABLED, ST_NAK); tx_busy = tx_full_packet = false; tx_kick(); }
        else if (idx == 0x03) ep_setup(3, T_BULK, rx_len ? ST_NAK : ST_VALID, ST_DISABLED);
        ctl_reply(NULL, 0, 0);
        return true;
    case 0x2120: if (len != sizeof coding) return false; want_coding = true; return true;   /* data follows */
    case 0xA121: ctl_reply(coding, sizeof coding, len); return true;
    case 0x2122: set_open(val & 1); ctl_reply(NULL, 0, 0); return true;                    /* DTR */
    case 0x2123: ctl_reply(NULL, 0, 0); return true;                                       /* break */
    }
    return false;
}

static void ctl_event(void)
{
    uint16_t r = ep_get(0);
    if (r & CTR_TX) {
        ep_put(0, (uint16_t)((r & KEEP) | CTR_RX));
        if (new_addr) { daddr_put(0x80u | new_addr); new_addr = 0; }
        else ctl_next();
    }
    if (r & CTR_RX) {
        bool setup = r & SETUP, ok = true;
        uint8_t p[8];
        unsigned n = pma_get(RX_COUNT(0)) & 0x3FFu;
        pma_read(B_EP0RX, p, n < 8 ? n : 8);
        ep_put(0, (uint16_t)((r & KEEP) | CTR_TX));
        if (setup) {
            new_addr = 0;
            ok = n == 8 && on_setup(p);
        } else if (want_coding && n == sizeof coding) {
            want_coding = false;
            memcpy(coding, p, sizeof coding);
            ctl_reply(NULL, 0, 0);
        }
        if (!ok) ep_stat(0, true, ST_STALL);
        ep_stat(0, false, ok ? ST_VALID : ST_STALL);
    }
}

static void bus_reset(void)
{
    configured = suspended = false;
    cfg_value = new_addr = 0;
    want_coding = false;
    set_open(false);
    btable_put(0);
    pma_put(TX_ADDR(0), B_EP0TX); pma_put(TX_COUNT(0), 0); pma_put(RX_ADDR(0), B_EP0RX); pma_put(RX_COUNT(0), RX_64);
    pma_put(TX_ADDR(1), B_EP1TX); pma_put(TX_COUNT(1), 0);
    pma_put(TX_ADDR(2), B_EP2TX); pma_put(TX_COUNT(2), 0);
    pma_put(RX_ADDR(3), B_EP3RX); pma_put(RX_COUNT(3), RX_64);
    data_reset(false);
    ep_setup(0, T_CONTROL, ST_VALID, ST_NAK);
    daddr_put(0x80);
}

void USB_LP_CAN1_RX0_IRQHandler(void)
{
    uint16_t is = istr_get();
    if (is & I_RESET) { istr_clear(I_RESET); cntr_put(I_ALL); bus_reset(); return; }
    if (is & I_WKUP) { istr_clear(I_WKUP); cntr_put(I_ALL); suspended = false; }
    if (is & I_SUSP) { cntr_put(I_ALL | FSUSP); istr_clear(I_SUSP); suspended = true; }
    while ((is = istr_get()) & I_CTR) {
        int n = is & 0xF;
        if (n == 0) { ctl_event(); continue; }
        uint16_t r = ep_get(n);
        if (r & CTR_TX) {
            ep_put(n, (uint16_t)((r & KEEP) | CTR_RX));
            if (n == 2) { tx_busy = false; tx_kick(); }
        }
        if (r & CTR_RX) {
            ep_put(n, (uint16_t)((r & KEEP) | CTR_TX));
            if (n == 3) {
                unsigned len = pma_get(RX_COUNT(3)) & 0x3FFu;
                if (len > EP_SIZE) len = EP_SIZE;
                pma_read(B_EP3RX, rxb, len);
                rx_pos = 0; rx_len = len;
                if (!len) ep_stat(3, false, ST_VALID);      /* else: when it has been read */
            }
        }
    }
}

/* ---- for the main program ---- */
bool usb_up(void) { return configured && !suspended; }

bool usb_closed(void)
{
    if (!closed) return false;
    closed = false;
    return true;
}

bool usb_getc(char *c)
{
    bool got = false;
    IRQ_OFF();
    if (rx_pos < rx_len) {
        *c = (char)rxb[rx_pos++];
        got = true;
        if (rx_pos == rx_len) { rx_pos = rx_len = 0; ep_stat(3, false, ST_VALID); }
    }
    IRQ_ON();
    return got;
}

void usb_write(const char *s)
{
    unsigned n = (unsigned)strlen(s);
    IRQ_OFF();
    if (n <= (tx_tail + TXN - tx_head - 1) % TXN) {
        while (n--) { txb[tx_head] = *s++; tx_head = (tx_head + 1) % TXN; }
        tx_kick();
    }
    IRQ_ON();
}

static void make_serial(const uint32_t uid[3])     /* a hash, so the chip's own ID isn't given away */
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < 12; i++) h = (h ^ ((uid[i / 4] >> (8 * (i % 4))) & 0xFF)) * 16777619u;
    for (int i = 0; i < 8; i++) serial[i] = "0123456789ABCDEF"[(h >> (28 - 4 * i)) & 0xF];
}

#ifdef USB_SIM
void usb_init(const uint32_t uid[3]) { make_serial(uid); }
void usb_attach(void) { cntr_put(I_ALL); }
#else
void usb_init(const uint32_t uid[3])
{
    make_serial(uid);
    gpio_clr(GPIOA, PULLUP_PIN);    /* the bootloader leaves it on */
    gpio_cfg(GPIOA, PULLUP_PIN, GPIO_OUT_PP_2M);
}

void usb_attach(void)
{
    if (SystemCoreClock != 72000000u) return;      /* no crystal: no 48 MHz for USB */
    delay_ms(50);                                  /* long enough unplugged for the PC to notice */
    RCC->CFGR &= ~RCC_CFGR_USBPRE;                 /* 72 / 1.5 = 48 MHz */
    RCC->APB1ENR |= RCC_APB1ENR_USBEN;
    cntr_put(0x0001);                              /* powered, still in reset */
    delay_ms(1);
    cntr_put(0);
    istr_clear(0xFFFF);
    cntr_put(I_ALL);
    NVIC_SetPriority(USB_LP_CAN1_RX0_IRQn, 3);     /* below the encoder sampling */
    NVIC_EnableIRQ(USB_LP_CAN1_RX0_IRQn);
    gpio_set(GPIOA, PULLUP_PIN);
}
#endif
