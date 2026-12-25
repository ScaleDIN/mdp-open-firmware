/* PC test for src/remote.c against a simulated P906. Run: sim/test_remote.sh */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../src/remote.h"

static char out[4096];
void remote_hal_write(const char *s) { strncat(out, s, sizeof out - strlen(out) - 1); }

static uint32_t now = 5000;
static mdp_status_t p;                  /* the P906 */
static bool radio = true, obey = true;
static bool can_watch;                  /* P906 firmware 3.01PD6 */
static uint32_t watch_end;              /* 0 = not watching */
static int watch_frames;
static int drop;                        /* lose this many commands */
static int sent_on, sent_off, sent_set;

static void p906(void)                  /* what the P906 does by itself */
{
    if (watch_end && now >= watch_end) { watch_end = 0; p.state = 0; }
}

static void slot(void)                  /* one radio slot, as in main.c */
{
    ui_cmd_t c;
    now += 100;
    p906();
    remote_tick(now);
    if (!remote_next_cmd(&c, now)) {
        uint8_t sec;
        if (remote_watch_due(&sec, now)) {
            bool ok = radio && can_watch;
            watch_frames++;
            if (ok) watch_end = sec ? now + sec * 1000u : 0;
            remote_watch_done(sec, ok, now);
        }
        if (radio) { mdp_status_t s = p; s.has_set = true; remote_status(&s, true, p.state ? p.set_mV : 0, p.state ? 250 : 0, now); }
        else remote_link(false);
        return;
    }
    if (c.kind == UC_OUT_ON) sent_on++; else if (c.kind == UC_OUT_OFF) sent_off++; else sent_set++;
    bool ok = radio && !(drop && drop--);
    if (ok && obey) {
        if (c.kind == UC_SET_V) p.set_mV = c.value;
        if (c.kind == UC_SET_I) p.set_mA = c.value;
        if (c.kind == UC_OUT_ON) p.state = 2;
        if (c.kind == UC_OUT_OFF) p.state = 0;
    }
    remote_cmd_done(ok, now);
    if (ok && (c.kind == UC_SET_V || c.kind == UC_SET_I)) {
        mdp_status_t s = p; s.has_set = false; s.set_mV = s.set_mA = 0xDEAD;
        remote_status(&s, true, 0, 0, now);
    }
}
static void slots(int n) { while (n--) slot(); }

static void type(const char *s) { for (; *s; s++) remote_rx(*s, now); }

static const char *ask(const char *cmd)
{
    out[0] = 0;
    type(cmd); type("\n");
    for (int i = 0; i < 60 && !strstr(out, "\r\n"); i++) slot();
    char *e = strstr(out, "\r\n");
    if (e) { if (e[2]) { printf("FAIL: %s gave more than one line: %s\n", cmd, out); exit(1); } *e = 0; }
    else strcpy(out, "(nothing)");
    return out;
}

static int checks;
static void is(const char *cmd, const char *want)
{
    const char *got = ask(cmd);
    checks++;
    if (strcmp(got, want) != 0) { printf("FAIL: %s\n  wanted: %s\n  got:    %s\n", cmd, want, got); exit(1); }
}
static void starts(const char *cmd, const char *want)
{
    const char *got = ask(cmd);
    checks++;
    if (strncmp(got, want, strlen(want)) != 0) { printf("FAIL: %s\n  wanted: %s...\n  got:    %s\n", cmd, want, got); exit(1); }
}
#define CHECK(x) do { checks++; if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static void running(const char *cmd)    /* PC in control, output on */
{
    remote_usb(true, now);
    slots(8);
    is(cmd, "OK"); is("VOLT 5", "OK"); is("CURR 0.5", "OK"); is("OUTP ON", "OK");
    CHECK(p.state == 2 && p.set_mV == 5000 && p.set_mA == 500 && remote_active());
}

int main(void)
{
    p.set_mV = 12000; p.set_mA = 3000; p.in_mV = 20056; p.in_mA = 110; p.temp_dC = 355;

    /* no USB: nothing is written */
    out[0] = 0; type("*IDN?\n"); CHECK(!out[0]);
    remote_usb(true, now);

    /* no link yet */
    is("STAT?", "link=0 remote=0");
    p.state = 0; radio = false;
    is("MEAS?", "ERR 4 no link to the P906");
    is("REMOTE ON", "ERR 4 no link to the P906");
    radio = true; slots(3);

    /* reading */
    is("*IDN?", "ScaleDIN,MDP-M01 open firmware,0," FW_VERSION);
    is("*idn?\r", "ScaleDIN,MDP-M01 open firmware,0," FW_VERSION);
    is("  volt?  ", "12.000"); is("CURR?", "3.000"); is("OUTP?", "OFF"); is("MEAS?", "0.000,0.000"); is("REMOTE?", "OFF");
    starts("STAT?", "link=1 remote=0 out=OFF set_v=12.000 set_a=3.000 v=0.000 a=0.000 in_v=20.056 in_a=0.110 temp=35.5 err=0 lock=0 n=");
    is("INPUT?", "pd=unknown");
    mdp_pd_t pd = { 3, 0, 1, 1, 5, 20000, 5000, 100 }, none = { 0 };
    remote_pd(&pd); is("INPUT?", "pd=1 type=fixed v=20.000 a=5.000 adaptor_w=100");
    pd.txq = 1; remote_pd(&pd); is("INPUT?", "pd=wait");
    remote_pd(&none); is("INPUT?", "pd=0");

    /* nothing changes without control */
    is("VOLT 5", "ERR 3 send REMOTE ON first"); is("OUTP ON", "ERR 3 send REMOTE ON first");
    CHECK(sent_on == 0 && sent_set == 0 && p.set_mV == 12000);

    /* bad input */
    is("FOO", "ERR 1 unknown command"); is("VOLT? 3", "ERR 2 a question takes no value"); is("A B C D", "ERR 2 too many values");
    is("REMOTE ON 0.5", "ERR 2 the time must be 1 to 60 seconds"); is("REMOTE ON 61", "ERR 2 the time must be 1 to 60 seconds");
    is("REMOTE", "ERR 2 use REMOTE ON [seconds] or REMOTE OFF"); is("PING X", "ERR 1 unknown command");
    is("1234567890123456789012345678901234567890123456789012345678901234", "ERR 1 line too long");
    is("PING", "OK");

    /* control: order, values */
    is("REMOTE ON", "OK"); is("REMOTE?", "ON"); CHECK(!strcmp(remote_notice(), "PC IN CONTROL") && !remote_notice());
    is("OUTP ON", "ERR 7 set VOLT and CURR first");
    is("VOLT 5.001", "OK"); CHECK(p.set_mV == 5001); is("VOLT?", "5.001");
    is("OUTP ON", "ERR 7 set VOLT and CURR first");
    is("CURR .25", "OK"); CHECK(p.set_mA == 250);
    static const char *const bad[] = { "VOLT", "VOLT -1", "VOLT 30.001", "VOLT 1e1", "VOLT 5.0001", "VOLT 5V", "VOLT .", "VOLT 1.2.3",
                                       "VOLT 99999999999", "VOLT 5 6", "VOLT nan", "VOLT 4294967.301" };
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) is(bad[i], "ERR 2 the voltage must be 0 to 30.000");
    is("CURR 10.001", "ERR 2 the current must be 0 to 10.000"); is("OUTP", "ERR 2 use OUTP ON or OUTP OFF"); is("OUTP 1", "ERR 2 use OUTP ON or OUTP OFF");
    CHECK(p.set_mV == 5001 && p.set_mA == 250 && p.state == 0);
    is("VOLT 30.0000", "OK"); CHECK(p.set_mV == 30000); is("VOLT 0", "OK"); is("VOLT 3.3", "OK"); CHECK(p.set_mV == 3300);
    is("OUTP ON", "OK"); CHECK(p.state == 2 && sent_on == 1); is("OUTP?", "ON"); is("MEAS?", "3.300,0.250");
    is("OUTP OFF", "OK"); CHECK(p.state == 0);
    is("REMOTE OFF", "OK"); CHECK(!remote_active()); is("VOLT 5", "ERR 3 send REMOTE ON first");

    /* lost packets are sent again; a refusal is reported */
    running("REMOTE ON"); drop = 3; is("VOLT 6", "OK"); CHECK(p.set_mV == 6000);
    obey = false; is("VOLT 7", "ERR 5 the P906 did not confirm it"); CHECK(p.set_mV == 6000);
    obey = true;

    /* PC goes silent: off after the time, not before, and it stays off */
    running("REMOTE ON"); slots(28); CHECK(p.state == 2); slots(6); CHECK(p.state == 0 && !remote_active());
    CHECK(!strcmp(remote_notice(), "PC SILENT: OUTPUT OFF"));
    is("OUTP ON", "ERR 3 nothing heard in time, output switched off");
    running("REMOTE ON 10"); slots(95); CHECK(p.state == 2); slots(10); CHECK(p.state == 0);
    running("REMOTE ON"); for (int i = 0; i < 20; i++) { slots(20); is("PING", "OK"); } CHECK(p.state == 2);
    /* rubbish on the line doesn't keep it alive */
    for (int i = 0; i < 40; i++) { slot(); type("\n"); type("x"); } CHECK(p.state == 0);
    type("\n");

    /* cable out, port closed: off, also when the first commands are lost */
    running("REMOTE ON"); drop = 12; remote_usb(false, now); slots(60); CHECK(p.state == 0); CHECK(!strcmp(remote_notice(), "USB LOST: OUTPUT OFF"));
    running("REMOTE ON"); remote_dtr(now); slots(5); CHECK(p.state == 0); CHECK(!strcmp(remote_notice(), "PC GONE: OUTPUT OFF"));
    is("VOLT 1", "ERR 3 the port was closed, output switched off");
    /* the PC never had control: closing the port changes nothing */
    p.state = 2; slots(8); sent_off = 0; remote_dtr(now); remote_usb(false, now); slots(20); CHECK(p.state == 2 && sent_off == 0);
    remote_usb(true, now);
    /* but it may always switch off */
    is("OUTP OFF", "OK"); CHECK(p.state == 0);

    /* closing the port in the middle of switching on */
    remote_usb(true, now); is("REMOTE ON", "OK"); is("VOLT 5", "OK"); is("CURR 1", "OK");
    type("OUTP ON\n"); CHECK(remote_busy()); slot(); CHECK(p.state == 2); remote_dtr(now); CHECK(!remote_busy()); slots(6); CHECK(p.state == 0);

    /* radio lost while on: the PC is told; off as soon as the link is back */
    running("REMOTE ON"); radio = false; slots(3);
    is("OUTP OFF", "ERR 4 no link to the P906"); CHECK(p.state == 2);
    is("STAT?", "link=0 remote=1"); is("VOLT 1", "ERR 8 still switching off");
    for (int i = 0; i < 30; i++) { slots(10); is("PING", "OK"); }
    radio = true; slots(8); CHECK(p.state == 0);

    /* switching on isn't confirmed: it must end switched off, however late it got through */
    is("REMOTE ON", "OK"); is("VOLT 5", "OK"); is("CURR 1", "OK");
    obey = false; is("OUTP ON", "ERR 5 the P906 did not confirm it"); obey = true; p.state = 2; slots(8); CHECK(p.state == 0);

    /* someone at the M01 */
    running("REMOTE ON"); remote_local(UL_EDIT, now); slots(5); CHECK(p.state == 2 && !remote_active());
    CHECK(!strcmp(remote_notice(), "PC CONTROL ENDED")); slots(100); CHECK(p.state == 2);
    is("VOLT 1", "ERR 3 taken over at the M01, send REMOTE ON to resume");
    running("REMOTE ON"); remote_local(UL_OUTPUT, now); slots(5); CHECK(p.state == 0);
    is("REMOTE ON", "OK"); is("OUTP ON", "ERR 7 set VOLT and CURR first");   /* must be set again */
    is("REMOTE OFF", "OK");

    /* the M01 lost power while a PC was in control: off once the link is there */
    slots(8); CHECK(!remote_unsafe());
    running("REMOTE ON"); CHECK(remote_unsafe()); is("REMOTE OFF", "OK"); CHECK(!remote_unsafe());
    p.state = 2; radio = false; slots(3); remote_recover(); CHECK(remote_unsafe() && !remote_active());
    slots(50); CHECK(remote_unsafe() && p.state == 2); radio = true; slots(8); CHECK(p.state == 0 && !remote_unsafe());
    is("VOLT 1", "ERR 3 the M01 lost power under PC control, output switched off");

    /* an older P906: asked less and less, and forgotten afterwards */
    can_watch = false; running("REMOTE ON 60"); watch_frames = 0; slots(500); CHECK(p.state == 2 && watch_frames <= 12);
    CHECK(strstr(ask("STAT?"), "watch=0")); is("REMOTE OFF", "OK"); slots(300); watch_frames = 0; slots(300); CHECK(watch_frames == 0);

    /* P906 with the watch function: it switches off by itself when the M01 goes quiet */
    can_watch = true; watch_end = 0; slots(50);
    running("REMOTE ON"); slots(2); CHECK(watch_end); CHECK(strstr(ask("STAT?"), "watch=1"));
    for (int i = 0; i < 60; i++) { slots(20); is("PING", "OK"); CHECK(p.state == 2 && watch_end > now + 3000); }
    for (int i = 0; i < 49; i++) { now += 100; p906(); if (now + 100 < watch_end) CHECK(p.state == 2); }   /* the M01 has no power */
    now += 1000; p906(); CHECK(p.state == 0 && !watch_end);
    p.state = 2; for (int i = 0; i < 200; i++) { now += 100; p906(); } CHECK(p.state == 2);   /* switched on by hand: it stays */
    slots(40); is("REMOTE OFF", "OK"); slots(5); CHECK(!watch_end);

    /* short radio trouble doesn't matter, long trouble switches off */
    running("REMOTE ON 60"); slots(12); radio = false; slots(35); CHECK(p.state == 2); radio = true; slots(15); CHECK(p.state == 2 && watch_end);
    radio = false; slots(60); CHECK(p.state == 0 && !watch_end); radio = true; slots(12); is("OUTP?", "OFF"); is("REMOTE OFF", "OK");

    /* every normal end also ends the watch, and an output left on by hand stays on */
    running("REMOTE ON"); slots(12); remote_local(UL_EDIT, now); slots(4); CHECK(!watch_end && p.state == 2); slots(200); CHECK(p.state == 2);
    running("REMOTE ON"); slots(12); remote_local(UL_OUTPUT, now); slots(8); CHECK(!watch_end && p.state == 0);
    running("REMOTE ON"); slots(12); remote_dtr(now); slots(8); CHECK(!watch_end && p.state == 0);

    /* nothing is sent unless a PC is or was in control */
    watch_frames = 0; slots(300); is("OUTP OFF", "OK"); slots(300); CHECK(watch_frames == 0 && !watch_end);

    /* the M01 restarts within the 5 s */
    running("REMOTE ON"); slots(12); remote_recover(); slots(12); CHECK(p.state == 0 && !watch_end); is("REMOTE OFF", "OK");

    /* the log in flash, through two full pages; flash bits only go from 1 to 0 */
    {
        uint16_t log[16]; bool open; unsigned i, erases = 0;
        memset(log, 0xFF, sizeof log);
        CHECK(remote_log_scan(log, 16, &open) == 0 && !open);
        for (int k = 0; k < 20; k++) {
            i = remote_log_scan(log, 16, &open); CHECK(!open);
            if (i >= 16) { memset(log, 0xFF, sizeof log); i = 0; erases++; }
            CHECK(log[i] == 0xFFFF); log[i] = LOG_OPEN;
            i = remote_log_scan(log, 16, &open); CHECK(open);
            CHECK(log[i - 1] == 0xFFFF); log[i - 1] = 0;
        }
        CHECK(erases == 2);
    }

    printf("ok remote control: %d checks\n", checks);
    return 0;
}
