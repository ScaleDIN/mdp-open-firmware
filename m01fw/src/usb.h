#pragma once
/* USB serial port (CDC-ACM) on the micro-USB socket. */
#include <stdint.h>
#include <stdbool.h>

void usb_init(const uint32_t uid[3]);  /* detached; needs the 72 MHz clock */
void usb_attach(void);                 /* show up at the PC */
bool usb_up(void);                     /* set up by a PC, and the bus is alive */
bool usb_closed(void);                 /* once, when a program has closed the port */
bool usb_getc(char *c);
void usb_write(const char *s);         /* never waits: drops the whole string if there is no room */
