#include <string.h>
#include "board.h"
#include "config.h"
#include "remote.h"

#define CONFIG_ADDR  0x08040000u   /* first 2 KB page above 256 KB, unused by stock */

#define UI_MAGIC     0x3155304Du   /* 'M0U1' */

bool config_load(link_cfg_t *c)
{
    memcpy(c, (const void *)CONFIG_ADDR, sizeof *c);
    if (c->ui_magic != UI_MAGIC) ui_defaults(&c->ui);
    return c->magic == LINK_MAGIC && c->channel <= 125;
}

static void wait_bsy(void) { while (FLASH->SR & FLASH_SR_BSY) { } }

static void unlock(void)
{
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
    wait_bsy();
    FLASH->SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
}

static void erase(uint32_t page)
{
    FLASH->CR |= FLASH_CR_PER;
    FLASH->AR = page;
    FLASH->CR |= FLASH_CR_STRT;
    wait_bsy();
    FLASH->CR &= ~FLASH_CR_PER;
}

bool config_save(const link_cfg_t *in)
{
    link_cfg_t c = *in;
    c.ui_magic = UI_MAGIC;

    unlock();
    erase(CONFIG_ADDR);

    const uint16_t *src = (const uint16_t *)&c;
    volatile uint16_t *dst = (volatile uint16_t *)CONFIG_ADDR;
    FLASH->CR |= FLASH_CR_PG;
    for (unsigned i = 0; i < sizeof c / 2; i++) {
        dst[i] = src[i];
        wait_bsy();
    }
    FLASH->CR &= ~FLASH_CR_PG;
    FLASH->CR |= FLASH_CR_LOCK;

    return memcmp((const void *)CONFIG_ADDR, &c, sizeof c) == 0;
}

/* A page of its own, so the pairing is never at risk. One erase per 512 sessions. */
#define LOG ((volatile uint16_t *)0x08040800u)
#define LOG_N 1024u

bool session_was_open(void)
{
    bool open;
    remote_log_scan((const uint16_t *)LOG, LOG_N, &open);
    return open;
}

void session_mark(bool open)
{
    bool is_open;
    unsigned i = remote_log_scan((const uint16_t *)LOG, LOG_N, &is_open);
    if (open == is_open) return;
    unlock();
    if (open && i >= LOG_N) { erase((uint32_t)LOG); i = 0; }
    FLASH->CR |= FLASH_CR_PG;
    if (open) LOG[i] = LOG_OPEN;
    else LOG[i - 1] = 0;
    wait_bsy();
    FLASH->CR &= ~FLASH_CR_PG;
    FLASH->CR |= FLASH_CR_LOCK;
}
