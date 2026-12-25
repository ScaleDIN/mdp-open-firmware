#pragma once
/* Pairing data left by the stock firmware, and the address this M01 hands out. */
#include <stdint.h>
#include <stdbool.h>

#define STOCK_SLOTS 6

typedef struct {
    uint8_t addr[5];      /* radio register order, same order as in the file */
    uint8_t channel;
} link_addr_t;

/* Reads RX_ADDR.TXT from the FAT volume on the SPI flash (read-only).
 * Returns the length read, 0 if there is no such file. */
unsigned stock_read_file(char *buf, unsigned size);
/* Finds AddrN / FreqN (N = slot + 1) in the text of RX_ADDR.TXT. */
bool stock_parse(const char *txt, int slot, link_addr_t *out);
/* P906 ID of a slot from the stock settings page (one byte per halfword). */
bool stock_id(const uint16_t *page, int slot, uint8_t id[4]);

/* Address and channel derived from the 96-bit MCU ID: always the same for one
 * M01, different between units. */
void link_from_uid(const uint32_t uid[3], link_addr_t *out);

/* provided by spiflash.c (or the PC test) */
void flash_read(uint32_t addr, void *buf, unsigned n);
#define FLASH_BYTES (8u * 1024u * 1024u)
