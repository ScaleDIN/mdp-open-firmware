/* W25Q64 on SPI2 (CS PB12, SCK PB13, MISO PB14, MOSI PB15), read-only:
 * it holds the stock firmware's files and we never write to it. */
#include "board.h"
#include "stock.h"

static uint8_t xfer(uint8_t b)
{
    while (!(SPI2->SR & SPI_SR_TXE)) { }
    *(volatile uint8_t *)&SPI2->DR = b;
    while (!(SPI2->SR & SPI_SR_RXNE)) { }
    return (uint8_t)SPI2->DR;
}

static void init(void)
{
    RCC->APB1ENR |= RCC_APB1ENR_SPI2EN;
    gpio_set(GPIOB, 12);
    gpio_cfg(GPIOB, 12, GPIO_OUT_PP);
    gpio_cfg(GPIOB, 13, GPIO_AF_PP);
    gpio_cfg(GPIOB, 15, GPIO_AF_PP);
    gpio_set(GPIOB, 14); gpio_cfg(GPIOB, 14, GPIO_IN_PULL);
    SPI2->CR1 = SPI_CR1_MSTR | SPI_CR1_BR_0 | SPI_CR1_SSM | SPI_CR1_SSI;   /* 36 MHz / 4, mode 0 */
    SPI2->CR1 |= SPI_CR1_SPE;
    gpio_clr(GPIOB, 12); xfer(0xAB); gpio_set(GPIOB, 12);   /* wake from power-down */
    delay_ms(1);
}

void flash_read(uint32_t a, void *buf, unsigned n)
{
    static bool ready;
    uint8_t *p = buf;
    if (!ready) { init(); ready = true; }
    gpio_clr(GPIOB, 12);
    xfer(0x03); xfer((uint8_t)(a >> 16)); xfer((uint8_t)(a >> 8)); xfer((uint8_t)a);
    while (n--) *p++ = xfer(0xFF);
    gpio_set(GPIOB, 12);
}
