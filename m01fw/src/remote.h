#pragma once
/* Remote control: a line-based text protocol (see docs/usb-remote.md). Hardware
 * independent: characters in, reply lines and radio commands out, so
 * sim/test_remote.sh can run it on a PC. */
#include <stdint.h>
#include <stdbool.h>
#include "mdp.h"
#include "ui.h"

#define FW_VERSION "1.2.0"

void remote_usb(bool up, uint32_t now);          /* call every loop: USB host present */
void remote_dtr(uint32_t now);                   /* the PC program closed the port */
bool remote_busy(void);                          /* a command is being carried out: feed no more characters */
void remote_rx(char c, uint32_t now);
void remote_tick(uint32_t now);                  /* timeouts */

void remote_link(bool linked);
void remote_status(const mdp_status_t *st, bool cal_ok, uint32_t mV, uint32_t mA, uint32_t now);
void remote_pd(const mdp_pd_t *pd);              /* NULL = P906 doesn't report it */

/* The P906 (3.01PD6) switches off by itself if the M01 goes quiet while a PC is
 * in control. Send mdp_req_watch when this returns true, then report. */
bool remote_watch_due(uint8_t *seconds, uint32_t now);
void remote_watch_done(uint8_t seconds, bool confirmed, uint32_t now);

bool remote_active(void);                        /* a PC is in control */
bool remote_pending(void);                       /* a radio command is unfinished, and the link is up */
bool remote_next_cmd(ui_cmd_t *c, uint32_t now); /* next radio command, if any */
void remote_cmd_done(bool delivered, uint32_t now);
void remote_local(ui_local_t what, uint32_t now); /* someone used the M01's own controls */
const char *remote_notice(void);                 /* message for the screen, once; NULL = none */

/* USB is also the M01's power, so a pulled cable stops it before it can switch
 * anything off. main.c keeps remote_unsafe() in flash; if it was true when the
 * power went, remote_recover() switches off after the restart. */
bool remote_unsafe(void);                        /* a PC is in control, or switching off isn't confirmed yet */
void remote_recover(void);
/* The log in flash: one pair of halfwords per session, LOG_OPEN then 0 when it
 * has ended. Returns the index of the next free pair (n if full). */
#define LOG_OPEN 0xA5A5u
unsigned remote_log_scan(const uint16_t *log, unsigned n, bool *open);

void remote_hal_write(const char *s);            /* provided by main.c / the test */
