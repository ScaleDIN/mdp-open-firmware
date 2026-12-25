/* PC test for src/stock.c. usage: test_stock image.bin  (image from test_stock.py) */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "stock.h"

static uint8_t *img;
void flash_read(uint32_t a, void *b, unsigned n)
{
    assert(a + n <= FLASH_BYTES);
    memcpy(b, img + a, n);
}

int main(int argc, char **argv)
{
    img = malloc(FLASH_BYTES);
    memset(img, 0xFF, FLASH_BYTES);
    static char txt[1024];
    assert(stock_read_file(txt, sizeof txt) == 0);           /* erased flash */
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        assert(f && fread(img, 1, FLASH_BYTES, f) == FLASH_BYTES);
        fclose(f);
        assert(stock_read_file(txt, sizeof txt) > 0);
        link_addr_t l;
        assert(stock_parse(txt, 0, &l));
        assert(!memcmp(l.addr, "\xb1\x61\x0a\x29\x21", 5) && l.channel == 16);
        assert(stock_parse(txt, 5, &l));
        assert(!memcmp(l.addr, "\x01\x02\x03\x04\xfe", 5) && l.channel == 78);
        printf("ok %s\n", argv[i]);
    }
    link_addr_t l;
    assert(!stock_parse("Addr1=b1:61:a:29\r\nFreq1[2405,2478]MHz=2416", 0, &l));
    assert(!stock_parse("Addr1=b1:61:a:29:21\r\nFreq1[2405,2478]MHz=2500", 0, &l));
    assert(!stock_parse("Addr1=b1:61:a:29:21", 0, &l));
    assert(!stock_parse("Addr1=", 0, &l) && !stock_parse("", 0, &l));

    /* as dumped from a real M01 at 0x0803C000 (ID changed): slot 1 set, rest erased */
    uint16_t page[24];
    uint8_t id[4];
    memset(page, 0xFF, sizeof page);
    page[0] = 0x12; page[1] = 0x34; page[2] = 0x56; page[3] = 0x78;
    assert(stock_id(page, 0, id) && !memcmp(id, "\x12\x34\x56\x78", 4) && !stock_id(page, 1, id));

    /* neighbouring chips of one wafer: no shared addresses, legal channels */
    enum { N = 4000 };
    static link_addr_t a[N];
    int ch[80] = { 0 };
    for (int i = 0; i < N; i++) {
        uint32_t uid[3] = { 0x00340041u + (uint32_t)(i % 64) + ((uint32_t)(i / 64) << 16), 0x30395106u, 0x34363838u };
        link_from_uid(uid, &a[i]);
        assert(a[i].channel >= 5 && a[i].channel <= 75);
        ch[a[i].channel]++;
        for (int k = 0; k < i; k++) assert(memcmp(a[i].addr, a[k].addr, 5) != 0);
    }
    for (int c = 5; c <= 75; c++) assert(ch[c] > 0);
    puts("ok parser, ids, unique addresses");
    return 0;
}
