/* Remote control protocol: see remote.h and docs/usb-remote.md.
 *
 * Safety rules:
 *  - Changing anything needs REMOTE ON. Switching off is always allowed.
 *  - While a PC is in control it must keep talking. If it stops, closes the
 *    port or the USB cable goes, the output is switched off.
 *  - Switching off never gives up, and counts as done only when the P906 has
 *    reported "off" twice after the command reached it.
 *  - If the M01 loses power meanwhile, it switches off after the restart.
 *  - The M01's own controls always win. */
#include <stdio.h>
#include <string.h>
#include "remote.h"

#define LINE_MAX_LEN 63
#define RESEND_MS    300
#define MAX_TRIES    8
#define DEF_TIMEOUT  3u                 /* seconds */
#define WATCH_S      5u                 /* the P906 waits this long for the next signal */
#define WATCH_MS     1000

enum { E_CMD = 1, E_VALUE, E_CONTROL, E_LINK, E_CONFIRM, E_STOPPED, E_ORDER, E_SWITCHING };

static char line[LINE_MAX_LEN + 1];
static unsigned line_n;
static bool line_long;

static bool usb_is_up, linked, have_st, cal;
static mdp_status_t st;                 /* setpoints: from the last reply that carried them */
static uint32_t out_mV, out_mA, st_ms, st_count;
static mdp_pd_t pd;
static bool have_pd;

static bool active;                     /* a PC is in control */
static bool set_v, set_i;               /* both set since REMOTE ON */
static uint32_t timeout_ms, heard_ms;
static const char *why = "send REMOTE ON first";
static const char *notice;

static struct {
    ui_cmd_kind_t kind;                 /* UC_NONE = idle */
    uint32_t value;
    bool reply;                         /* the PC is waiting for the result */
    bool delivered;
    int tries, zeros;
    uint32_t sent_ms;
} op;

static void put(const char *s) { if (usb_is_up) { remote_hal_write(s); remote_hal_write("\r\n"); } }

static void err(int code, const char *text)
{
    char b[96];
    snprintf(b, sizeof b, "ERR %d %s", code, text);
    put(b);
}

static void begin(ui_cmd_kind_t kind, uint32_t value, bool reply)
{
    memset(&op, 0, sizeof op);
    op.kind = kind; op.value = value; op.reply = reply;
}

/* Drop what is under way (if the PC waits for it, tell it) and switch off. */
static void stop_output(bool reply)
{
    if (op.kind != UC_NONE && op.reply) err(E_STOPPED, "stopped");
    begin(UC_OUT_OFF, 0, reply);
}

static void lost(const char *reason, const char *screen)
{
    if (!active) return;
    active = false;
    why = reason; notice = screen;
    stop_output(false);
}

bool remote_active(void) { return active; }
static void watch_after_restart(void);
bool remote_unsafe(void) { return active || op.kind == UC_OUT_OFF; }

void remote_recover(void)
{
    active = false;
    why = "the M01 lost power under PC control, output switched off";
    notice = "LOST POWER: SWITCHING OFF";
    begin(UC_OUT_OFF, 0, false);
    watch_after_restart();
}

unsigned remote_log_scan(const uint16_t *log, unsigned n, bool *open)
{
    unsigned i = 0;
    while (i + 1 < n && !(log[i] == 0xFFFF && log[i + 1] == 0xFFFF)) i += 2;
    *open = i && log[i - 2] == LOG_OPEN && log[i - 1] == 0xFFFF;
    return i;
}

bool remote_pending(void) { return op.kind != UC_NONE && linked; }
bool remote_busy(void) { return op.kind != UC_NONE && op.reply; }

const char *remote_notice(void)
{
    const char *n = notice;
    notice = NULL;
    return n;
}

void remote_link(bool l) { linked = l; }
void remote_pd(const mdp_pd_t *p) { have_pd = p != NULL; if (p) pd = *p; }

void remote_usb(bool up, uint32_t now)
{
    (void)now;
    if (up == usb_is_up) return;
    usb_is_up = up;
    line_n = 0; line_long = false;
    if (!up) {
        op.reply = false;
        lost("USB was disconnected, output switched off", "USB LOST: OUTPUT OFF");
    }
}

void remote_dtr(uint32_t now)
{
    (void)now;
    line_n = 0; line_long = false;
    op.reply = false;
    lost("the port was closed, output switched off", "PC GONE: OUTPUT OFF");
}

void remote_local(ui_local_t what, uint32_t now)
{
    (void)now;
    if (!active || what == UL_NONE) return;
    active = false;
    why = "taken over at the M01, send REMOTE ON to resume";
    if (what == UL_OUTPUT || op.kind == UC_OUT_ON || op.kind == UC_OUT_OFF) {
        notice = "PC CONTROL ENDED: OUTPUT OFF";
        stop_output(false);
    } else {
        notice = "PC CONTROL ENDED";
        if (op.kind != UC_NONE) { if (op.reply) err(E_STOPPED, "stopped"); op.kind = UC_NONE; }
    }
}

/* ---- radio side ---- */
static bool watch_known;                /* this P906 has the function: it answered at least once */
static struct {
    bool set;                           /* the P906 may be watching */
    bool ok;                            /* it confirmed the last signal */
    int misses, ends;
    uint32_t sent_ms, ok_ms;
    bool sent;
} watch;

bool remote_watch_due(uint8_t *seconds, uint32_t now)
{
    if (active) {
        /* a P906 without this function never answers: ask it less often */
        uint32_t gap = watch.misses >= 5 && !watch_known ? 10000u : watch.ok || !watch.sent ? WATCH_MS : 300u;
        if (watch.sent && now - watch.sent_ms < gap) return false;
        *seconds = WATCH_S;
        return true;
    }
    /* Control has ended: end the watch, but not before the output is confirmed off. */
    if (!watch.set || op.kind == UC_OUT_OFF || now - watch.sent_ms < 200) return false;
    *seconds = 0;
    return true;
}

void remote_watch_done(uint8_t seconds, bool confirmed, uint32_t now)
{
    watch.sent = true; watch.sent_ms = now;
    if (confirmed) watch_known = true;
    if (seconds) {
        watch.set = true; watch.ends = 0;
        if (confirmed) { watch.ok = true; watch.ok_ms = now; watch.misses = 0; }
        else if (++watch.misses >= 3) watch.ok = false;
    } else if (confirmed || ++watch.ends >= 40) {   /* 8 s: by then it has ended by itself */
        memset(&watch, 0, sizeof watch);
    }
}

bool remote_next_cmd(ui_cmd_t *c, uint32_t now)
{
    if (op.kind == UC_NONE || (op.tries && now - op.sent_ms < RESEND_MS)) return false;
    c->kind = op.kind; c->value = op.value;
    return true;
}

void remote_cmd_done(bool delivered, uint32_t now)
{
    if (op.tries < 1000) op.tries++;
    op.sent_ms = now;
    if (delivered) { op.delivered = true; op.zeros = 0; }
}

static void watch_after_restart(void) { watch.set = true; }

static void op_ok(void)
{
    bool reply = op.reply;
    if (op.kind == UC_SET_V) set_v = true;
    if (op.kind == UC_SET_I) set_i = true;
    op.kind = UC_NONE;
    if (reply) put("OK");
}

void remote_status(const mdp_status_t *s, bool cal_ok, uint32_t mV, uint32_t mA, uint32_t now)
{
    uint32_t keep_mV = st.set_mV, keep_mA = st.set_mA;
    bool first = !have_st;
    st = *s;
    if (!s->has_set) {                  /* a short reply to a set command: it carries no setpoints */
        st.set_mV = keep_mV; st.set_mA = keep_mA;
        if (first) return;
    }
    have_st = true; linked = true;
    cal = cal_ok; out_mV = mV; out_mA = mA; st_ms = now; st_count++;

    if (!s->has_set || op.kind == UC_NONE || !op.delivered) return;
    if (op.kind == UC_SET_V && s->set_mV == op.value) op_ok();
    else if (op.kind == UC_SET_I && s->set_mA == op.value) op_ok();
    else if (op.kind == UC_OUT_ON && s->state) op_ok();
    else if (op.kind == UC_OUT_OFF) {
        if (s->state) op.zeros = 0;
        else if (++op.zeros >= 2) op_ok();
    }
}

void remote_tick(uint32_t now)
{
    if (op.kind != UC_NONE && op.reply) {
        heard_ms = now;                 /* it is us keeping the PC waiting */
        if (op.tries >= MAX_TRIES && now - op.sent_ms >= RESEND_MS) {
            bool link = linked;
            op.reply = false;           /* switching off goes on without a reply */
            if (op.kind == UC_OUT_ON) begin(UC_OUT_OFF, 0, false);   /* it may still have got through */
            else if (op.kind != UC_OUT_OFF) op.kind = UC_NONE;
            if (link) err(E_CONFIRM, "the P906 did not confirm it");
            else err(E_LINK, "no link to the P906");
        }
    }
    if (active && now - heard_ms > timeout_ms)
        lost("nothing heard in time, output switched off", "PC SILENT: OUTPUT OFF");
}

/* ---- PC side ---- */
/* "12", "12.3" or "12.345" to thousandths. No sign, no exponent; more than three
 * decimals only if they are zeros. */
static bool milli(const char *s, uint32_t max, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0, dec = -1;
    for (; *s; s++) {
        if (*s == '.' && dec < 0) { dec = 0; continue; }
        if (*s < '0' || *s > '9') return false;
        if (dec >= 3) { if (*s != '0') return false; continue; }
        if (++digits > 8) return false;
        v = v * 10u + (uint32_t)(*s - '0');
        if (dec >= 0) dec++;
    }
    if (!digits) return false;
    for (int i = dec < 0 ? 0 : dec; i < 3; i++) v *= 10u;
    if (v > max) return false;
    *out = v;
    return true;
}

#define V3(x) (unsigned long)((x) / 1000u), (unsigned long)((x) % 1000u)

static const char *state_name(void) { return !st.state ? "OFF" : st.state == 1 ? "CC" : st.state == 2 ? "CV" : "ON"; }

static bool need_link(void)
{
    if (linked && have_st) return true;
    err(E_LINK, "no link to the P906");
    return false;
}

static bool may_change(void)
{
    if (!active) { err(E_CONTROL, why); return false; }
    if (op.kind != UC_NONE) { err(E_SWITCHING, "still switching off"); return false; }
    return need_link();
}

static void stat_line(uint32_t now)
{
    char b[240], m[40];
    if (!linked || !have_st) {
        snprintf(b, sizeof b, "link=0 remote=%d", active);
        put(b);
        return;
    }
    if (cal) snprintf(m, sizeof m, "v=%lu.%03lu a=%lu.%03lu", V3(out_mV), V3(out_mA));
    else strcpy(m, "v=nan a=nan");
    snprintf(b, sizeof b, "link=1 remote=%d out=%s set_v=%lu.%03lu set_a=%lu.%03lu %s in_v=%lu.%03lu in_a=%lu.%03lu "
             "temp=%u.%u err=%u lock=%u n=%lu age=%lu watch=%d", active, state_name(), V3(st.set_mV), V3(st.set_mA), m,
             V3(st.in_mV), V3(st.in_mA), st.temp_dC / 10u, st.temp_dC % 10u, st.err, st.locked,
             (unsigned long)st_count, (unsigned long)(now - st_ms),
             active && watch.ok);
    put(b);
}

static void input_line(void)
{
    char b[80];
    if (!have_pd) put("pd=unknown");
    else if (!pd.pdos) put("pd=0");
    else if (!pd.sent || pd.txq) put("pd=wait");
    else {
        snprintf(b, sizeof b, "pd=1 type=%s v=%u.%03u a=%u.%03u adaptor_w=%u", pd.type == 2 ? "pps" : "fixed",
                 pd.mV / 1000u, pd.mV % 1000u, pd.mA / 1000u, pd.mA % 1000u, pd.max_W);
        put(b);
    }
}

static void remote_cmd(const char *arg, const char *arg2)
{
    if (strcmp(arg, "ON") == 0) {
        uint32_t s = DEF_TIMEOUT * 1000u;
        if (*arg2 && (!milli(arg2, 60000, &s) || s < 1000)) { err(E_VALUE, "the time must be 1 to 60 seconds"); return; }
        if (!need_link()) return;
        if (op.kind != UC_NONE) { err(E_SWITCHING, "still switching off"); return; }
        if (!active) { set_v = set_i = false; notice = "PC IN CONTROL"; }
        if (!active) { watch.sent = false; watch.misses = 0; }       /* tell the P906 at once */
        active = true; timeout_ms = s;
        put("OK");
    } else if (strcmp(arg, "OFF") == 0 && !*arg2) {
        if (!active) { put("OK"); return; }
        active = false; why = "send REMOTE ON first"; notice = "PC CONTROL ENDED";
        stop_output(true);
    } else err(E_VALUE, "use REMOTE ON [seconds] or REMOTE OFF");
}

static void run(char *l, uint32_t now)
{
    /* split into upper-case words */
    char *w[3] = { l + strlen(l), l + strlen(l), l + strlen(l) };
    int n = 0;
    for (char *p = l; *p; ) {
        while (*p == ' ' || *p == '\t') *p++ = 0;
        if (!*p) break;
        if (n == 3) { err(E_VALUE, "too many values"); return; }
        w[n++] = p;
        for (; *p && *p != ' ' && *p != '\t'; p++) if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    }
    if (!n) return;
    const char *c = w[0], *a = w[1];
    size_t cl = strlen(c);
    if (c[cl - 1] == '?' && n > 1) { err(E_VALUE, "a question takes no value"); return; }
    uint32_t v, heard_before = heard_ms;
    heard_ms = now;
    char b[48];

    if (!strcmp(c, "*IDN?")) put("ScaleDIN,MDP-M01 open firmware,0," FW_VERSION);
    else if (!strcmp(c, "STAT?")) stat_line(now);
    else if (!strcmp(c, "INPUT?")) input_line();
    else if (!strcmp(c, "REMOTE?")) put(active ? "ON" : "OFF");
    else if (!strcmp(c, "PING") && n == 1) put("OK");
    else if (!strcmp(c, "HELP")) put("*IDN? STAT? MEAS? VOLT? CURR? OUTP? INPUT? REMOTE? PING REMOTE ON|OFF VOLT CURR OUTP ON|OFF");
    else if (!strcmp(c, "MEAS?")) {
        if (!need_link()) return;
        if (!cal) { err(E_LINK, "no calibration from the P906 yet"); return; }
        snprintf(b, sizeof b, "%lu.%03lu,%lu.%03lu", V3(out_mV), V3(out_mA));
        put(b);
    } else if (!strcmp(c, "VOLT?") || !strcmp(c, "CURR?")) {
        if (!need_link()) return;
        v = c[0] == 'V' ? st.set_mV : st.set_mA;
        snprintf(b, sizeof b, "%lu.%03lu", V3(v));
        put(b);
    } else if (!strcmp(c, "OUTP?")) {
        if (need_link()) put(st.state ? "ON" : "OFF");
    } else if (!strcmp(c, "REMOTE")) remote_cmd(a, w[2]);
    else if (!strcmp(c, "VOLT") || !strcmp(c, "CURR")) {
        bool volt = c[0] == 'V';
        if (n != 2 || !milli(a, volt ? MDP_MAX_MV : MDP_MAX_MA, &v)) {
            err(E_VALUE, volt ? "the voltage must be 0 to 30.000" : "the current must be 0 to 10.000");
            return;
        }
        if (may_change()) begin(volt ? UC_SET_V : UC_SET_I, v, true);
    } else if (!strcmp(c, "OUTP")) {
        if (n == 2 && !strcmp(a, "OFF")) stop_output(true);     /* always allowed */
        else if (n == 2 && !strcmp(a, "ON")) {
            if (!may_change()) return;
            if (!set_v || !set_i) { err(E_ORDER, "set VOLT and CURR first"); return; }
            begin(UC_OUT_ON, 0, true);
        } else err(E_VALUE, "use OUTP ON or OUTP OFF");
    } else {
        heard_ms = heard_before;        /* noise doesn't count as a PC that is still there */
        err(E_CMD, "unknown command");
    }
}

void remote_rx(char c, uint32_t now)
{
    if (c == '\r' || c == '\n') {
        if (line_long) err(E_CMD, "line too long");
        else if (line_n) { line[line_n] = 0; run(line, now); }
        line_n = 0; line_long = false;
    } else if (line_n < LINE_MAX_LEN) line[line_n++] = c;
    else line_long = true;
}
