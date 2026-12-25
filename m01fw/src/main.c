/* M01 open firmware: radio link to the P906 + user interface (ui.c). */
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "lcd.h"
#include "gfx.h"
#include "input.h"
#include "radio.h"
#include "mdp.h"
#include "config.h"
#include "stock.h"
#include "ui.h"
#include "usb.h"
#include "remote.h"

#define STOCK_ID_PAGE ((const uint16_t *)0x0803C000u)   /* stock v1.34 settings */
#define MCU_UID       ((const uint32_t *)0x1FFFF7E8u)
#define KEY_PAIR     KEY_C                  /* held at power-on: pair (the bootloader takes A = DFU and B = hardware info) */
#define MATCH_CH     78                     /* P906 listens here in "Match RX Addr.." */
static const uint8_t MATCH_ADDR[5] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
#define PAIR_TIMEOUT_MS 30000
#define LED_NOT_SENT 0xFFFFFFFFu            /* never a colour: forces a resend */
#define POLL_MS 100
#define LINK_LOST_FAILS 5

#define COL_INFO RGB(90, 200, 255)
#define COL_OK   RGB(60, 200, 100)
#define COL_BAD  RGB(235, 60, 60)

/* Read back over SWD to check state without looking at the screen. */
struct dbg {
    uint32_t magic;           /* 'M01F' */
    uint32_t lcd_id, core_clock, uptime_ms;
    uint32_t radio_ok, linked, paired, pair_result;
    uint8_t id[4];
    uint32_t polls_ok, polls_fail, cmds_ok, cmds_fail;
    uint32_t cal_ok, out_mV, out_mA;
    mdp_status_t st;
    mdp_cal_t cal;
} volatile dbg __attribute__((used));

static link_cfg_t cfg;
static bool paired;
static mdp_cal_t cal;
static uint32_t led_sent = LED_NOT_SENT;    /* colour the P906 last confirmed */

void ui_hal_beep(uint32_t ms) { beep(ms); }
void remote_hal_write(const char *s) { usb_write(s); }

static void use_link(void)
{
    radio_set_channel(cfg.channel);
    radio_set_address(cfg.addr);
    memcpy((void *)dbg.id, cfg.id, 4);
}

static bool status_req(uint8_t req[32], mdp_status_t *st)
{
    uint8_t resp[32];
    return mdp_exchange(req, 7, resp, 30) == XCH_OK && mdp_parse7(resp, st);
}

static bool get_cal(void)
{
    uint8_t req[32], resp[32];
    uint16_t color = ui_led_color();
    mdp_req9(req, cfg.id, 0, color);
    if (mdp_exchange(req, 9, resp, 30) != XCH_OK || !mdp_parse9(resp, cfg.id, &cal)) return false;
    led_sent = color;
    return true;
}

/* Input source info, roughly once a second; backs off on a P906 without the patch. */
static void poll_pd(uint32_t now)
{
    static uint32_t next;
    static int misses;
    if ((int32_t)(now - next) < 0) return;
    uint8_t req[32], resp[32];
    mdp_pd_t pd;
    mdp_req_pd(req, cfg.id);
    if (mdp_exchange(req, 0x0D, resp, 30) == XCH_OK && mdp_parse_pd(resp, &pd)) {
        misses = 0;
        ui_pd(&pd);
        remote_pd(&pd);
    } else if (++misses >= 3) {
        ui_pd(NULL);
        remote_pd(NULL);
    }
    next = now + (misses >= 3 ? 10000u : 1000u);
}

/* Address/channel given to a P906 when pairing: slot 1 of the stock RX_ADDR.TXT
 * if this M01 has one, so going back to stock keeps working; otherwise unique
 * to this M01, so two sets in range don't share an address. */
static void own_link(link_addr_t *l)
{
    static char txt[1024];
    if (!stock_read_file(txt, sizeof txt) || !stock_parse(txt, 0, l)) link_from_uid(MCU_UID, l);
}

/* First start after stock firmware: take over its pairing. Uses the first slot
 * whose P906 answers. If none does (switched off), slot order decides for this
 * session and nothing is saved here, so the next start looks again. */
static bool import_stock(void)
{
    static char txt[1024];
    if (!stock_read_file(txt, sizeof txt)) return false;
    link_cfg_t none = cfg, first = cfg;
    bool have = false;
    for (int s = 0; s < STOCK_SLOTS; s++) {
        link_addr_t l;
        if (!stock_id(STOCK_ID_PAGE, s, cfg.id) || !stock_parse(txt, s, &l)) continue;
        memcpy(cfg.addr, l.addr, 5);
        cfg.channel = l.channel;
        cfg.magic = LINK_MAGIC;
        if (!have) { first = cfg; have = true; }
        use_link();
        for (int i = 0; i < 5; i++) {
            uint8_t req[32];
            mdp_status_t st;
            mdp_poll7(req, cfg.id, 0);
            if (status_req(req, &st)) { config_save(&cfg); return true; }
        }
    }
    cfg = have ? first : none;
    return have;
}

/* Stock-compatible Auto Match. Returns true when paired, linked and saved. */
static bool pair(void)
{
    uint8_t req[32], resp[32], id[4];
    link_addr_t link;
    own_link(&link);
    ui_pair_screen("searching...", COL_INFO, PAIR_TIMEOUT_MS / 1000);
    keys_pressed();
    radio_set_channel(MATCH_CH);
    radio_set_address(MATCH_ADDR);

    uint32_t t0 = millis();
    int shown = -1;
    bool got = false;
    while (millis() - t0 < PAIR_TIMEOUT_MS) {
        if (keys_pressed() & (1u << KEY_E)) break;
        int left = (int)((PAIR_TIMEOUT_MS - (millis() - t0)) / 1000u);
        if (left != shown) { shown = left; ui_pair_screen("searching...", COL_INFO, left); }
        mdp_call_id(req);
        if (mdp_exchange(req, 5, resp, 30) == XCH_OK && resp[1] == 4) {
            memcpy(id, resp + 2, 4);
            got = true;
            break;
        }
    }
    bool ok = false;
    if (!got) {
        dbg.pair_result = 2;
        ui_pair_screen("no P906 found", COL_BAD, -1);
    } else {
        char b[32];
        snprintf(b, sizeof b, "found %02X%02X%02X%02X ch%u", id[0], id[1], id[2], id[3], link.channel);
        ui_pair_screen(b, COL_OK, -1);
        uint32_t found = millis();
        link_cfg_t old = cfg, n = cfg;
        memcpy(n.addr, link.addr, 5);
        n.channel = link.channel;
        memcpy(n.id, id, 4);
        n.magic = LINK_MAGIC;
        /* The P906 switches to the new address only once its "OK" reply has been
         * ACKed (3.01 @0x08017034); otherwise it keeps listening on the match
         * channel. So stay to ACK repeats of the "OK", then check the new address,
         * and if it isn't there go back and dispatch again. */
        bool assigned = false;
        for (uint32_t t = millis(); !ok && millis() - t < 10000; ) {
            radio_set_channel(MATCH_CH);
            radio_set_address(MATCH_ADDR);
            bool sent = false;
            for (int i = 0; i < 20 && !sent; i++) {
                mdp_dispatch(req, link.addr, link.channel);
                sent = mdp_exchange(req, 6, resp, 30) == XCH_OK;
            }
            if (sent) { assigned = true; radio_linger(15); }
            cfg = n;
            use_link();
            mdp_status_t st;
            for (uint32_t v = millis(); !ok && millis() - v < 1000; ) {
                mdp_poll7(req, cfg.id, 0);
                ok = status_req(req, &st);
            }
        }
        if (ok) {
            config_save(&cfg);
            paired = true;
            cal.valid = false;
            ui_set_id(cfg.id);
            dbg.pair_result = 1;
            while (millis() - found < 2000) { }    /* long enough to read "found ..." */
            snprintf(b, sizeof b, "paired! ch%u", link.channel);
            ui_pair_screen(b, COL_OK, -1);
            if (ui_sound_on()) { beep(40); delay_ms(120); beep(40); }
        } else {
            cfg = old;
            dbg.pair_result = assigned ? 4 : 3;
            snprintf(b, sizeof b, assigned ? "no reply on ch %u" : "P906 didn't confirm", link.channel);
            ui_pair_screen(b, COL_BAD, -1);
        }
    }
    delay_ms(ok ? 3000 : 4000);
    if (!ok && paired) use_link();             /* back to the old link */
    ui_pair_screen(NULL, 0, 0);
    return ok;
}

/* USB remote control: pass characters in, and act on what happened. */
static void poll_usb(uint32_t now)
{
    char ch;
    remote_usb(usb_up(), now);
    if (usb_closed()) remote_dtr(now);
    remote_local(ui_local(), now);
    while (!remote_busy() && usb_getc(&ch)) remote_rx(ch, now);
    remote_tick(now);
    ui_remote(remote_active());
    session_mark(remote_unsafe());      /* writes only when it changes */
    const char *n = remote_notice();
    if (n) ui_toast(n, remote_active() ? COL_INFO : COL_BAD, now, 4000);
}

int main(void)
{
    usb_init(MCU_UID);
    dbg.magic = 0x4630314Du;
    dbg.core_clock = SystemCoreClock;
    dbg.lcd_id = lcd_init();

    paired = config_load(&cfg);
    if (!paired) memset(cfg.id, 0, 4);
    dbg.paired = paired;
    dbg.radio_ok = radio_init(paired ? cfg.channel : MATCH_CH);
    if (!paired && dbg.radio_ok) dbg.paired = paired = import_stock();
    ui_init(&cfg.ui, cfg.id);
    if (ui_sound_on()) beep(40);

    if (paired) use_link();
    ui_link(false);
    if (!dbg.radio_ok) ui_toast("RADIO FAULT", COL_BAD, millis(), 60000);
    else if (!paired) ui_toast("NOT PAIRED: MENU > PAIR WITH P906", COL_BAD, millis(), 60000);

    if (dbg.radio_ok && (keys_state() & (1u << KEY_PAIR))) {
        pair();
        ui_redraw();
    }

    if (session_was_open()) remote_recover();
    usb_attach();

    int32_t last_m = enc_count(ENC_MENU), last_v = enc_count(ENC_VALUE);
    uint32_t next_poll = 0, next_draw = 0;
    int fails = 0;
    for (;;) {
        uint32_t now = millis();
        dbg.uptime_ms = now;

        uint8_t k = keys_pressed();
        int32_t m = enc_count(ENC_MENU), v = enc_count(ENC_VALUE);
        int dm = (int)(m - last_m), dv = (int)(v - last_v);
        last_m = m; last_v = v;
        if (k || dm || dv) { ui_input(k, dm, dv, now); next_draw = now; }
        poll_usb(now);

        if ((int32_t)(now - next_poll) >= 0 && dbg.radio_ok) {
            next_poll = now + POLL_MS;
            ui_cmd_t c;
            bool from_pc = paired && remote_next_cmd(&c, now);
            bool have_cmd = from_pc || (!remote_pending() && ui_next_cmd(&c, now));   /* the PC's command first */
            if (have_cmd && c.kind == UC_PAIR) {
                remote_local(UL_EDIT, now);
                pair();
                ui_redraw();
                if (!paired) ui_toast("NOT PAIRED", COL_BAD, millis(), 5000);
                continue;
            }
            if (paired) {
                if (!cal.valid || led_sent != ui_led_color()) {  /* the same request sets the colour */
                    dbg.cal_ok = get_cal();
                    if (cal.valid) dbg.cal = cal;
                }
                uint8_t req[32];
                if (!have_cmd)               mdp_poll7(req, cfg.id, 0);
                else if (c.kind == UC_SET_V) mdp_set_mV(req, cfg.id, 0, c.value);
                else if (c.kind == UC_SET_I) mdp_set_mA(req, cfg.id, 0, c.value);
                else                         mdp_output(req, cfg.id, 0, c.kind == UC_OUT_ON);
                mdp_status_t st;
                bool ok = false, out_sent = false;
                uint8_t sec;
                if (!have_cmd && remote_watch_due(&sec, now)) {
                    uint8_t w[32], resp[32];
                    mdp_req_watch(w, cfg.id, sec);
                    remote_watch_done(sec, mdp_exchange(w, 0x0E, resp, 30) == XCH_OK && mdp_parse_watch(resp, sec), now);
                }
                if (have_cmd && (c.kind == UC_OUT_ON || c.kind == UC_OUT_OFF)) {
                    /* The P906 builds no reply for this command: it re-sends its last
                     * frame, whatever that was. Only delivery counts; the next status
                     * poll confirms the switch. */
                    uint8_t resp[32];
                    out_sent = mdp_exchange(req, 7, resp, 30) != XCH_NOACK;
                } else {
                    ok = status_req(req, &st);
                }
                if (have_cmd) {
                    bool done = ok || out_sent;
                    if (from_pc) remote_cmd_done(done, now); else ui_cmd_done(&c, done, now);
                    if (done) dbg.cmds_ok++; else dbg.cmds_fail++;
                }
                if (out_sent) {
                    fails = 0;
                } else if (ok) {
                    fails = 0;
                    dbg.polls_ok++;
                    dbg.st = st;
                    uint32_t mv = cal.valid ? mdp_out_mV(&st, &cal) : 0, ma = cal.valid ? mdp_out_mA(&st, &cal) : 0;
                    dbg.out_mV = mv; dbg.out_mA = ma;
                    remote_status(&st, cal.valid, mv, ma, now);
                    ui_status(&st, cal.valid, mv, ma, now);
                    ui_link(true);
                    dbg.linked = 1;
                    led_link(1);
                    if (!have_cmd) poll_pd(now);
                } else {
                    dbg.polls_fail++;
                    if (++fails >= LINK_LOST_FAILS) {
                        ui_link(false);
                        remote_link(false);
                        dbg.linked = 0;
                        led_link(0);
                        led_sent = LED_NOT_SENT;   /* the P906 may have restarted */
                    }
                }
            }
            if (ui_take_settings(&cfg.ui)) config_save(&cfg);
        }

        if ((int32_t)(now - next_draw) >= 0) {
            next_draw = now + 50;
            ui_draw(now);
        }
    }
}
