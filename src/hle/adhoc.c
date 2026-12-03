/* psprecomp -- ad hoc play over the host's link (psprecomp/adhoc.h).
 *
 * The game's ad hoc calls are answered here and carried as small messages
 * over one link per player (the host's: port/host/adhoc_link.c runs it over
 * one TCP connection, the host relaying). Nothing of the PSP's wireless
 * protocol is emulated: the calls keep the meaning pspsdk documents for them
 * (BSD: src/net/pspnet_adhoc.h, pspnet_adhocctl.h, pspnet_adhocmatching.h),
 * and the rest follows what PSP2i's own code expects (port/ADHOC.md).
 *
 * - sceUtilityNetconf with the ad hoc action (PSP2i's Host / Join): starts
 *   the link, which asks the player Host or Join; the dialog ends with 0
 *   once in the session. sceNetAdhocDiscover (no pspsdk names) likewise,
 *   its result word at block + 0x20.
 * - sceNetAdhocctl: the session; the control handler hears "connected"
 *   (event 2 in PSP2i's handler) when the link comes up. Peers are the
 *   link's players.
 * - sceNetAdhocPtp*: reliable streams, one per (player, port pair), as
 *   SYN / ACK / RST / DATA / FIN messages; non-blocking calls answer
 *   0x80410709 ("not yet": PSP2i retries) and a refused connect 0x80410718
 *   (PSP2i reopens and retries), by the game's own handling of them.
 * - sceNetAdhocMatching: host / client matching over HELLO / JOIN /
 *   ACCEPT / COMPLETE / CANCEL / DATA / LEFT messages; the game's callback
 *   gets pspsdk's pspAdhocMatchingEvents, delivered at vblank.
 *
 * Errors without a source are SCE_KERNEL_ERROR_ERROR (pspsdk pspkerror.h). */

#include "psprecomp/hle.h"
#include "psprecomp/adhoc.h"
#include "psprecomp/mem.h"
#include "psprecomp/dispatch.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ERR_ERROR      0x80020001u    /* SCE_KERNEL_ERROR_ERROR */
#define ERR_NOT_YET    0x80410709u    /* PSP2i: retry the same call later */
#define ERR_REFUSED    0x80410718u    /* PSP2i: close, wait, reopen */

static const psp_adhoc_link *g_link;
void psp_adhoc_set_link(const psp_adhoc_link *link) { g_link = link; }

static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

#define MACTAG(m) (m)[4], (m)[5]
static void adlog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("adhoc: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static void mac_str(const uint8_t *m, char *out) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void get_mac(uint32_t addr, uint8_t out[6]) {
    for (int i = 0; i < 6; i++) out[i] = addr ? psp_read8(addr + (uint32_t)i) : 0;
}
static void put_mac(uint32_t addr, const uint8_t m[6]) {
    if (addr) for (int i = 0; i < 6; i++) psp_write8(addr + (uint32_t)i, m[i]);
}

static void self_mac(uint8_t m[6]) {
    char nick[128];
    if (g_link) g_link->self(m, nick);
    else memset(m, 0, 6);
}

/* ---- messages ------------------------------------------------------------------
 * byte 0 the kind; PTP: u16 source port, u16 destination port, then data;
 * matching: u16 port, then the option data. */
enum { M_PTP_SYN = 1, M_PTP_ACK, M_PTP_RST, M_PTP_DATA, M_PTP_FIN,
       M_HELLO = 16, M_JOIN, M_ACCEPT, M_REJECT, M_CANCEL, M_COMPLETE, M_DATA, M_DATA_ACK, M_LEFT };

#define MSG_MAX 0x4000

/* Messages a player sends to itself: PSP2i's host serves the party and is
 * also one of its clients, connecting to its own MAC. They never touch the
 * link; net_pump takes them first. */
typedef struct loopmsg { struct loopmsg *next; uint32_t n; uint8_t d[]; } loopmsg;
static loopmsg *g_loop_head, *g_loop_tail;

static void loop_clear(void) {
    while (g_loop_head) { loopmsg *n = g_loop_head->next; free(g_loop_head); g_loop_head = n; }
    g_loop_tail = NULL;
}

static int send_msg(const uint8_t to[6], int kind, uint16_t p1, uint16_t p2, const uint8_t *data, uint32_t len) {
    if (!g_link || g_link->state() != PSP_ADHOC_LINK_UP) return -1;
    uint8_t buf[MSG_MAX];
    if (len > MSG_MAX - 5) return -1;
    buf[0] = (uint8_t)kind;
    buf[1] = (uint8_t)p1; buf[2] = (uint8_t)(p1 >> 8);
    buf[3] = (uint8_t)p2; buf[4] = (uint8_t)(p2 >> 8);
    if (len) memcpy(buf + 5, data, len);
    uint8_t me[6];
    self_mac(me);
    if (!memcmp(to, me, 6)) {
        loopmsg *m = (loopmsg *)malloc(sizeof *m + 5 + len);
        if (!m) return -1;
        m->next = NULL;
        m->n = 5 + len;
        memcpy(m->d, buf, m->n);
        if (g_loop_tail) g_loop_tail->next = m; else g_loop_head = m;
        g_loop_tail = m;
        return 0;
    }
    return g_link->send(to, buf, 5 + len);
}

/* ---- guest scratch for event data ------------------------------------------------ */

#define SCRATCH 0x10000u
static uint32_t g_scratch, g_scratch_pos;

static uint32_t scratch(const void *data, uint32_t len) {
    if (!g_scratch) g_scratch = psp_sysmem_alloc(SCRATCH, 1);
    if (!g_scratch) return 0;
    len = (len + 15) & ~15u;
    if (len > SCRATCH / 4) return 0;
    if (g_scratch_pos + len > SCRATCH) g_scratch_pos = 0;
    const uint32_t a = g_scratch + g_scratch_pos;
    g_scratch_pos += len;
    if (data) psp_mem_write_block(a, data, len);
    return a;
}

/* ---- events into the game, delivered at vblank (psp_sched_call_interrupt5) ------- */

#define MAX_EVENTS 64
static struct { uint32_t func; uint32_t a[5]; uint8_t mac[6]; uint8_t *opt; uint32_t optlen; int kind; } g_ev[MAX_EVENTS];
static int g_nev;

/* kind 0: the control handler (event, error, arg); 1: a matching callback
 * (id, event, &mac, optlen, &opt). */
static void queue_event(int kind, uint32_t func, uint32_t a0, uint32_t a1, uint32_t a2,
                        const uint8_t *mac, const uint8_t *opt, uint32_t optlen) {
    if (!func || g_nev >= MAX_EVENTS) return;
    g_ev[g_nev].kind = kind;
    g_ev[g_nev].func = func;
    g_ev[g_nev].a[0] = a0; g_ev[g_nev].a[1] = a1; g_ev[g_nev].a[2] = a2;
    if (mac) memcpy(g_ev[g_nev].mac, mac, 6);
    g_ev[g_nev].opt = NULL;
    g_ev[g_nev].optlen = 0;
    if (opt && optlen) {
        g_ev[g_nev].opt = (uint8_t *)malloc(optlen);
        if (g_ev[g_nev].opt) { memcpy(g_ev[g_nev].opt, opt, optlen); g_ev[g_nev].optlen = optlen; }
    }
    g_nev++;
}

static void deliver_events(void) {
    const int n = g_nev;
    g_nev = 0;
    for (int i = 0; i < n; i++) {
        if (!psp_lookup(g_ev[i].func)) {
            adlog("callback %08X is not a game function: event dropped", g_ev[i].func);
        } else if (g_ev[i].kind == 0) {
            psp_sched_call_interrupt(g_ev[i].func, g_ev[i].a[0], g_ev[i].a[1]);
        } else if (g_ev[i].kind == 2) {                  /* access point handler: (old, new, event, error, arg) */
            uint32_t a[5] = { g_ev[i].a[0], g_ev[i].a[1], g_ev[i].a[2], 0, g_ev[i].optlen };
            psp_sched_call_interrupt5(g_ev[i].func, a);
        } else {
            uint32_t a[5] = { g_ev[i].a[0], g_ev[i].a[1], scratch(g_ev[i].mac, 6), g_ev[i].optlen, 0 };
            if (g_ev[i].optlen) a[4] = scratch(g_ev[i].opt, g_ev[i].optlen);
            psp_sched_call_interrupt5(g_ev[i].func, a);
        }
        free(g_ev[i].opt);
    }
}

/* ---- MAC addresses as text: PSP2i passes the host's address to the
 * players as "xx:xx:xx:xx:xx:xx" and turns it back before connecting ---- */

/* (const uint8_t *mac, char *out) */
static void ether_ntostr(void) {
    uint8_t m[6];
    char s[18];
    get_mac(psp_arg(0), m);
    snprintf(s, sizeof s, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    for (int i = 0; i < 18; i++) psp_write8(psp_arg(1) + (uint32_t)i, (uint8_t)s[i]);
    psp_ret(0);
}

/* A hex digit's value (either case), or -1: its position in the digit list. */
static int hexval(uint8_t c) {
    static const char DIGITS[] = "0123456789abcdef";
    const uint8_t lower = (uint8_t)(c | 0x20);           /* 'A'..'F' -> 'a'..'f'; digits keep their value */
    const char *at = c ? strchr(DIGITS, lower) : NULL;
    return at && (c == lower || lower >= 'a') ? (int)(at - DIGITS) : -1;
}

/* (const char *text, uint8_t *mac): six hex bytes, ':' between them. */
static void ether_strton(void) {
    const uint32_t s = psp_arg(0);
    uint8_t m[6];
    uint32_t p = 0;
    for (int i = 0; i < 6; i++) {
        int v = 0, digits = 0, h;
        while (digits < 2 && (h = hexval(psp_read8(s + p))) >= 0) { v = v * 16 + h; p++; digits++; }
        if (!digits) { psp_ret(ERR_ERROR); return; }
        m[i] = (uint8_t)v;
        if (i < 5 && psp_read8(s + p) == ':') p++;
    }
    put_mac(psp_arg(1), m);
    psp_ret(0);
}

/* ---- sceNetAdhocctl ------------------------------------------------------------------ */

#define MAX_HANDLERS 4
static struct { uint32_t func, arg; } g_handler[MAX_HANDLERS];
static int g_ctl_connected;

/* Session-control events, as PSP2i's handler (0x08B87BF0) sorts them: after
 * leaving it waits for 2 (0x08B88224 leaves, 0x08B88260 polls the flag 2
 * sets); 1 is joining, 0 an error. */
enum { CTL_ERROR = 0, CTL_CONNECTED = 1, CTL_DISCONNECTED = 2 };
static void ctl_event(int event, uint32_t error) {
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (g_handler[i].func) queue_event(0, g_handler[i].func, (uint32_t)event, error, g_handler[i].arg, NULL, NULL, 0);
}

static void ok(void) { psp_ret(0); }
static void adhoc_init(void) { adlog("the game starts ad hoc"); psp_hle_trace_for(10000); psp_ret(0); }
static void adhoc_term(void) { adlog("the game ends ad hoc"); psp_ret(0); }
static void ctl_init(void) { adlog("session control started"); psp_ret(0); }

static void ctl_add_handler(void) {
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (!g_handler[i].func) {
            g_handler[i].func = psp_arg(0);
            g_handler[i].arg = psp_arg(1);
            psp_ret((uint32_t)i);
            return;
        }
    psp_ret(ERR_ERROR);
}

static void ctl_del_handler(void) {
    const uint32_t id = psp_arg(0);
    if (id < MAX_HANDLERS) g_handler[id].func = 0;
    psp_ret(0);
}

/* ---- the access point (sceNetApctl): never connected here ----
 * The handler is (old state, new state, event, error, arg), the states and
 * events as pspsdk pspnet_apctl.h names them: state 0 DISCONNECTED, event 5
 * DISCONNECT_REQUEST. PSP2i's (0x08B87848), after its PSN attempt is refused,
 * calls Disconnect and waits on a semaphore that only its handler signals, on
 * "now disconnected" -- with no call it waited for ever (going back to mode
 * select hung). */
#define APCTL_STATE_DISCONNECTED 0
#define APCTL_EVENT_DISCONNECT_REQUEST 5
static struct { uint32_t func, arg; } g_ap_handler[MAX_HANDLERS];

static void apctl_add_handler(void) {
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (!g_ap_handler[i].func) {
            g_ap_handler[i].func = psp_arg(0);
            g_ap_handler[i].arg = psp_arg(1);
            psp_ret((uint32_t)i);
            return;
        }
    psp_ret(ERR_ERROR);
}

static void apctl_del_handler(void) {
    const uint32_t id = psp_arg(0);
    if (id < MAX_HANDLERS) g_ap_handler[id].func = 0;
    psp_ret(0);
}

static void apctl_disconnect(void) {
    int n = 0;
    for (int i = 0; i < MAX_HANDLERS; i++)
        if (g_ap_handler[i].func) {
            /* kind 2: a[0..2] old, new, event; the handler's arg rides in optlen */
            const int before = g_nev;
            queue_event(2, g_ap_handler[i].func, APCTL_STATE_DISCONNECTED, APCTL_STATE_DISCONNECTED,
                        APCTL_EVENT_DISCONNECT_REQUEST, NULL, NULL, 0);
            if (g_nev > before) { g_ev[g_nev - 1].optlen = g_ap_handler[i].arg; n++; }
        }
    adlog("access point: the game disconnects (never connected); %d handler(s) told \"disconnected\"", n);
    psp_ret(0);
}

static void ctl_disconnect(void);
static void ctl_term(void);

/* Leaving the session does not close the link at once: PSP2i leaves its
 * matching group once the party is formed and carries on, so the link
 * lingers this long and the game taking ad hoc up again (the network
 * dialog, matching, a PTP socket) keeps it. */
#define LINGER_US 300000000ull          /* 5 minutes: players far apart load at their own pace */
static uint64_t g_end_at;
static void keep_link(void) { g_end_at = 0; }

/* SceNetAdhocctlPeerInfo as PSP2i asks for it (152 bytes; pspsdk: next,
 * nickname[128], mac[6], 6 bytes, then the timestamp, here 64-bit). */
#define PEER_INFO 152
static void put_peer(uint32_t a, uint32_t next, const psp_adhoc_peer *p) {
    for (uint32_t i = 0; i < PEER_INFO; i += 4) psp_write32(a + i, 0);
    psp_write32(a, next);
    for (int i = 0; i < 127 && p->nickname[i]; i++) psp_write8(a + 4 + (uint32_t)i, (uint8_t)p->nickname[i]);
    put_mac(a + 132, p->mac);
    const uint64_t t = psp_sched_now_us();
    psp_write32(a + 144, (uint32_t)t);
    psp_write32(a + 148, (uint32_t)(t >> 32));
}

#define MAX_PEERS 16
static int peers(psp_adhoc_peer *out) {
    return g_link && g_link->state() == PSP_ADHOC_LINK_UP ? g_link->peers(out, MAX_PEERS) : 0;
}

/* (int *length, buf): with buf NULL the bytes needed, else as many entries
 * as fit, linked by next; *length the bytes written. */
static void ctl_get_peer_list(void) {
    const uint32_t lenp = psp_arg(0), buf = psp_arg(1);
    psp_adhoc_peer p[MAX_PEERS];
    const int n = peers(p);
    if (!lenp) { psp_ret(ERR_ERROR); return; }
    if (!buf) { psp_write32(lenp, (uint32_t)n * PEER_INFO); psp_ret(0); return; }
    const int fit = (int)(psp_read32(lenp) / PEER_INFO);
    const int k = n < fit ? n : fit;
    for (int i = 0; i < k; i++)
        put_peer(buf + (uint32_t)i * PEER_INFO, i + 1 < k ? buf + (uint32_t)(i + 1) * PEER_INFO : 0, &p[i]);
    psp_write32(lenp, (uint32_t)k * PEER_INFO);
    psp_ret(0);
}

/* (mac, size, info) */
static void ctl_get_peer_info(void) {
    uint8_t m[6];
    get_mac(psp_arg(0), m);
    const uint32_t info = psp_arg(2);
    psp_adhoc_peer p[MAX_PEERS];
    const int n = peers(p);
    for (int i = 0; i < n; i++)
        if (!memcmp(p[i].mac, m, 6)) { if (info) put_peer(info, 0, &p[i]); psp_ret(0); return; }
    psp_ret(ERR_ERROR);
}

/* sceWlanGetEtherAddr (out): this player's address. */
static void wlan_ether_addr(void) {
    uint8_t m[6];
    self_mac(m);
    put_mac(psp_arg(0), m);
    psp_ret(0);
}

/* ---- sceNetAdhocDiscover: the connect step, where the player picks Host / Join -------- */

enum { DS_NONE = 0, DS_RUNNING = 1, DS_DONE = 2 };
#define DS_RESULT 0x20
static uint32_t g_ds_block;
static int g_ds_state;

static void ds_init_start(void) {
    g_ds_block = psp_arg(0);
    g_ds_state = DS_RUNNING;
    if (g_link) {
        if (g_link->state() == PSP_ADHOC_LINK_IDLE || g_link->state() == PSP_ADHOC_LINK_FAILED) g_link->begin(PSP_ADHOC_ROLE_ASK);
        adlog("connect: asking the player (host or join)");
    } else {
        adlog("connect: no link -- ad hoc is unavailable");
    }
    psp_ret(0);
}

static void ds_poll(void) {
    if (g_ds_state != DS_RUNNING) return;
    const int st = g_link ? g_link->state() : PSP_ADHOC_LINK_FAILED;
    if (st == PSP_ADHOC_LINK_ASKING) return;
    const int up = st == PSP_ADHOC_LINK_UP;
    if (g_ds_block) psp_write32(g_ds_block + DS_RESULT, up ? 0 : ERR_ERROR);
    g_ds_state = DS_DONE;
    adlog("connect: %s", up ? "in the session" : "cancelled or failed");
    if (up && !g_ctl_connected) { g_ctl_connected = 1; ctl_event(CTL_CONNECTED, 0); }
}

static void ds_get_status(void) {
    ds_poll();
    psp_ret((uint32_t)g_ds_state);
}

static void ds_term(void) { if (g_ds_state == DS_DONE) g_ds_state = DS_NONE; psp_ret(0); }
static void ds_stop(void) { g_ds_state = DS_NONE; psp_ret(0); }

static void leave(const char *what) {
    adlog("the game leaves the session (%s, game %08X): the link stays %llu s", what,
          psp_cpu.r[PSP_REG_RA] - 8, LINGER_US / 1000000);
    psp_hle_trace_lib_for("sceNet", 180000);         /* the whole load: network calls only */
    if (g_link && g_link->state() != PSP_ADHOC_LINK_IDLE && !g_end_at) g_end_at = psp_sched_now_us() + LINGER_US;
    if (g_ctl_connected) ctl_event(CTL_DISCONNECTED, 0);
    g_ctl_connected = 0;
    psp_ret(0);
}
static void ctl_disconnect(void) { leave("disconnect"); }
static void ctl_term(void) { leave("term"); }

/* ---- the network dialog (sceUtilityNetconf): PSP2i's Host opens it with the ad hoc action ----
 * pspsdk psputility_netconf.h: action at +0x30 (after pspUtilityDialogCommon),
 * PSP_NETCONF_ACTION_CONNECT_ADHOC = 2; the dialog states of psputility.h,
 * as PSP2i polls them (INIT, VISIBLE, QUIT, ShutdownStart, FINISHED, NONE);
 * base.result at +0x1C. The ad hoc action asks the player Host / Join (the
 * link) and ends with 0 once in the session; any other action (the
 * infrastructure network) ends with an error after a few updates. */
enum { NC_NONE = 0, NC_INIT, NC_VISIBLE, NC_QUIT, NC_FINISHED };
#define NC_ACTION 0x30
#define NC_RESULT 0x1C
#define NC_CONNECT_ADHOC 2
/* After matching, PSP2i's host opens the dialog with action 4 and the
 * players with 5 (the party's own group, made and joined): the same link. */
#define NC_PARTY_HOST 4
#define NC_PARTY_JOIN 5
static uint32_t g_nc_param;
static int g_nc_state, g_nc_adhoc, g_nc_updates, g_nc_first;

static void nc_finish(uint32_t result) {
    if (g_nc_param) psp_write32(g_nc_param + NC_RESULT, result);
    g_nc_state = NC_QUIT;
}

static void nc_init_start(void) {
    if (g_nc_state != NC_NONE) { psp_ret(ERR_ERROR); return; }
    g_nc_param = psp_arg(0);
    const uint32_t action = g_nc_param ? psp_read32(g_nc_param + NC_ACTION) : 0;
    g_nc_adhoc = action == NC_CONNECT_ADHOC || action == NC_PARTY_HOST || action == NC_PARTY_JOIN;
    g_nc_state = NC_INIT;
    g_nc_updates = 0;
    if (g_nc_adhoc) keep_link();
    else psp_hle_trace_for(30000);              /* PSN / access point refused: what the game does next (going back hung) */
    g_nc_first = action == NC_CONNECT_ADHOC;
    const int linked = g_link && g_link->state() == PSP_ADHOC_LINK_UP;
    adlog("network dialog: action %u%s", action, !g_nc_adhoc ? " (not ad hoc: unavailable)"
          : linked ? " (ad hoc): the link is already up"
          : g_nc_first ? " (ad hoc): done; the link starts with matching (host, or join: the address)" : " (ad hoc): no link");
    psp_ret(0);
}

static void nc_poll(void) {
    if (g_nc_state != NC_VISIBLE) return;
    if (!g_nc_adhoc) {
        if (++g_nc_updates >= 3) nc_finish(ERR_ERROR);
        return;
    }
    const int st = g_link ? g_link->state() : PSP_ADHOC_LINK_FAILED;
    if (st == PSP_ADHOC_LINK_ASKING) return;
    /* The first dialog (action 2) comes before the game says host or join:
     * it ends at once, and matching starts the link in the game's role. */
    const int up = st == PSP_ADHOC_LINK_UP || (g_nc_first && g_link);
    adlog("network dialog: %s", up ? "in the session" : "cancelled or failed");
    nc_finish(up ? 0 : ERR_ERROR);
    if (up && !g_ctl_connected) { g_ctl_connected = 1; ctl_event(CTL_CONNECTED, 0); }
}

static void nc_update(void) { if (!g_nc_adhoc) nc_poll(); psp_ret(0); }

static void nc_get_status(void) {
    if (g_nc_adhoc) nc_poll();
    const int s = g_nc_state;
    if (g_nc_state == NC_INIT) g_nc_state = NC_VISIBLE;
    else if (g_nc_state == NC_FINISHED) g_nc_state = NC_NONE;
    psp_ret((uint32_t)s);
}

static void nc_shutdown_start(void) {
    if (g_nc_state == NC_QUIT || g_nc_state == NC_VISIBLE) g_nc_state = NC_FINISHED;
    psp_ret(0);
}

/* ---- PTP: reliable streams ------------------------------------------------------------- */

enum { P_FREE = 0, P_LISTEN, P_CLOSED, P_SYN_SENT, P_OPEN, P_PEER_CLOSED };
#define MAX_PTP 32
#define MAX_BACKLOG 8
typedef struct {
    int state;
    uint16_t lport, rport;
    uint8_t rmac[6];
    uint8_t *rx;
    uint32_t rx_len, rx_cap;
    uint32_t sent, rcvd;
    int refused, said;
    int nback;                                  /* listen: SYNs waiting for Accept */
    struct { uint8_t mac[6]; uint16_t port; } back[MAX_BACKLOG];
} ptp;
static ptp g_ptp[MAX_PTP];                      /* id = index + 1 */
static uint16_t g_next_port = 0x4000;

static ptp *ptp_get(uint32_t id) {
    return id >= 1 && id <= MAX_PTP && g_ptp[id - 1].state != P_FREE ? &g_ptp[id - 1] : NULL;
}

static int ptp_new(void) {
    for (int i = 0; i < MAX_PTP; i++)
        if (g_ptp[i].state == P_FREE) { memset(&g_ptp[i], 0, sizeof g_ptp[i]); return i + 1; }
    return 0;
}

static void ptp_free(ptp *s) { free(s->rx); memset(s, 0, sizeof *s); }

static void net_pump(void);

/* (srcmac, srcport, destmac, destport, bufsize, delay, count, unk) */
static void ptp_open(void) {
    keep_link();
    const int id = ptp_new();
    if (!id) { psp_ret(ERR_ERROR); return; }
    ptp *s = &g_ptp[id - 1];
    s->state = P_CLOSED;
    s->lport = (uint16_t)psp_arg(1);
    if (!s->lport) s->lport = g_next_port++;
    get_mac(psp_arg(2), s->rmac);
    s->rport = (uint16_t)psp_arg(3);
    adlog("stream %d: to %02X:%02X port %u (from port %u)", id, MACTAG(s->rmac), s->rport, s->lport);
    psp_ret((uint32_t)id);
}

/* (id, timeout, nonblock) */
static void ptp_connect(void) {
    ptp *s = ptp_get(psp_arg(0));
    if (!s) { psp_ret(ERR_ERROR); return; }
    net_pump();
    if (s->state == P_OPEN) { if (!s->said) { s->said = 1; adlog("stream %d: connected", (int)(s - g_ptp) + 1); } psp_ret(0); return; }
    if (s->refused) { s->refused = 0; s->state = P_CLOSED; adlog("stream %d: refused (nobody listening on port %u)", (int)(s - g_ptp) + 1, s->rport); psp_ret(ERR_REFUSED); return; }
    if (s->state == P_CLOSED) {
        if (send_msg(s->rmac, M_PTP_SYN, s->lport, s->rport, NULL, 0) != 0) {
            adlog("stream %d: refused (%02X:%02X is not in the session)", (int)(s - g_ptp) + 1, MACTAG(s->rmac));
            psp_ret(ERR_REFUSED);
            return;
        }
        s->state = P_SYN_SENT;
    }
    psp_ret(ERR_NOT_YET);
}

/* (srcmac, srcport, bufsize, delay, count, queue, unk) */
static void ptp_listen(void) {
    keep_link();
    const int id = ptp_new();
    if (!id) { psp_ret(ERR_ERROR); return; }
    g_ptp[id - 1].state = P_LISTEN;
    g_ptp[id - 1].lport = (uint16_t)psp_arg(1);
    adlog("stream %d: listening on port %u", id, g_ptp[id - 1].lport);
    psp_ret((uint32_t)id);
}

/* (id, &mac, &port, timeout, nonblock) */
static void ptp_accept(void) {
    ptp *l = ptp_get(psp_arg(0));
    if (!l || l->state != P_LISTEN) { psp_ret(ERR_ERROR); return; }
    net_pump();
    if (!l->nback) { psp_ret(ERR_NOT_YET); return; }
    const int id = ptp_new();
    if (!id) { psp_ret(ERR_ERROR); return; }
    ptp *s = &g_ptp[id - 1];
    s->state = P_OPEN;
    s->lport = l->lport;
    memcpy(s->rmac, l->back[0].mac, 6);
    s->rport = l->back[0].port;
    memmove(&l->back[0], &l->back[1], sizeof l->back[0] * (size_t)(l->nback - 1));
    l->nback--;
    send_msg(s->rmac, M_PTP_ACK, s->lport, s->rport, NULL, 0);
    adlog("stream %d: accepted %02X:%02X (port %u) on port %u", id, MACTAG(s->rmac), s->rport, s->lport);
    put_mac(psp_arg(1), s->rmac);
    if (psp_arg(2)) psp_write16(psp_arg(2), s->rport);
    psp_ret((uint32_t)id);
}

/* (id, data, &len, timeout, nonblock) */
static void ptp_send(void) {
    ptp *s = ptp_get(psp_arg(0));
    const uint32_t data = psp_arg(1), lenp = psp_arg(2);
    if (!s || !lenp) { psp_ret(ERR_ERROR); return; }
    net_pump();
    if (s->state == P_SYN_SENT) { psp_ret(ERR_NOT_YET); return; }
    if (s->state != P_OPEN) { psp_ret(ERR_ERROR); return; }
    const uint32_t len = psp_read32(lenp);
    uint8_t chunk[MSG_MAX - 5];
    for (uint32_t done = 0; done < len;) {
        uint32_t n = len - done < sizeof chunk ? len - done : (uint32_t)sizeof chunk;
        psp_mem_read_block(chunk, data + done, n);
        if (send_msg(s->rmac, M_PTP_DATA, s->lport, s->rport, chunk, n) != 0) { psp_ret(ERR_ERROR); return; }
        done += n;
    }
    s->sent += len;
    psp_ret(0);
}

/* (id, buf, &len, timeout, nonblock) */
static void ptp_recv(void) {
    ptp *s = ptp_get(psp_arg(0));
    const uint32_t buf = psp_arg(1), lenp = psp_arg(2);
    if (!s || !lenp) { psp_ret(ERR_ERROR); return; }
    net_pump();
    if (!s->rx_len) {
        if (s->state == P_PEER_CLOSED || s->state == P_CLOSED) { psp_ret(ERR_ERROR); return; }
        psp_ret(ERR_NOT_YET);
        return;
    }
    const uint32_t want = psp_read32(lenp), n = want < s->rx_len ? want : s->rx_len;
    psp_mem_write_block(buf, s->rx, n);
    memmove(s->rx, s->rx + n, s->rx_len - n);
    s->rx_len -= n;
    s->rcvd += n;
    psp_write32(lenp, n);
    psp_ret(0);
}

/* (id, unk) */
static void ptp_close(void) {
    ptp *s = ptp_get(psp_arg(0));
    if (s) {
        if (s->state != P_CLOSED || s->sent || s->rcvd)
            adlog("stream %d: closed (sent %u, received %u bytes)", (int)(s - g_ptp) + 1, s->sent, s->rcvd);
        if (s->state == P_OPEN || s->state == P_SYN_SENT) send_msg(s->rmac, M_PTP_FIN, s->lport, s->rport, NULL, 0);
        ptp_free(s);
    }
    psp_ret(0);
}

/* (int *size, buf): pspsdk ptpStatStruct, 36 bytes each (next, id, mac,
 * peermac, port, peerport, sent, received, then a state word whose values
 * have no source: 4 for an open stream here). */
#define PTP_STAT 36
static void ptp_get_stat(void) {
    const uint32_t sizep = psp_arg(0), buf = psp_arg(1);
    if (!sizep) { psp_ret(ERR_ERROR); return; }
    int n = 0;
    for (int i = 0; i < MAX_PTP; i++) if (g_ptp[i].state != P_FREE) n++;
    if (!buf) { psp_write32(sizep, (uint32_t)n * PTP_STAT); psp_ret(0); return; }
    const int fit = (int)(psp_read32(sizep) / PTP_STAT);
    uint8_t me[6];
    self_mac(me);
    int k = 0;
    for (int i = 0; i < MAX_PTP && k < fit; i++) {
        const ptp *s = &g_ptp[i];
        if (s->state == P_FREE) continue;
        const uint32_t a = buf + (uint32_t)k * PTP_STAT;
        for (uint32_t j = 0; j < PTP_STAT; j += 4) psp_write32(a + j, 0);
        psp_write32(a, k + 1 < n && k + 1 < fit ? a + PTP_STAT : 0);
        psp_write32(a + 4, (uint32_t)(i + 1));
        put_mac(a + 8, me);
        put_mac(a + 14, s->rmac);
        psp_write16(a + 20, s->lport);
        psp_write16(a + 22, s->rport);
        psp_write32(a + 24, s->sent);
        psp_write32(a + 28, s->rcvd);
        psp_write32(a + 32, s->state == P_OPEN ? 4u : s->state == P_LISTEN ? 1u : s->state == P_SYN_SENT ? 2u : 0u);
        k++;
    }
    psp_write32(sizep, (uint32_t)k * PTP_STAT);
    psp_ret(0);
}

static void ptp_message(const uint8_t from[6], int kind, uint16_t sport, uint16_t dport, const uint8_t *data, uint32_t len) {
    if (kind == M_PTP_SYN) {
        for (int i = 0; i < MAX_PTP; i++) {
            ptp *l = &g_ptp[i];
            if (l->state != P_LISTEN || l->lport != dport) continue;
            if (l->nback < MAX_BACKLOG) {
                memcpy(l->back[l->nback].mac, from, 6);
                l->back[l->nback].port = sport;
                l->nback++;
            }
            return;
        }
        send_msg(from, M_PTP_RST, dport, sport, NULL, 0);
        return;
    }
    for (int i = 0; i < MAX_PTP; i++) {
        ptp *s = &g_ptp[i];
        if (s->state == P_FREE || s->state == P_LISTEN || s->lport != dport || s->rport != sport || memcmp(s->rmac, from, 6)) continue;
        if (kind == M_PTP_ACK && s->state == P_SYN_SENT) s->state = P_OPEN;
        else if (kind == M_PTP_RST) { s->refused = 1; s->state = P_CLOSED; }
        else if (kind == M_PTP_FIN) { s->state = P_PEER_CLOSED; adlog("stream %d: the other side closed it", i + 1); }
        else if (kind == M_PTP_DATA && len) {
            if (s->rx_len + len > s->rx_cap) {
                uint32_t cap = s->rx_cap ? s->rx_cap : 4096;
                while (cap < s->rx_len + len) cap *= 2;
                uint8_t *n = (uint8_t *)realloc(s->rx, cap);
                if (!n) return;
                s->rx = n;
                s->rx_cap = cap;
            }
            memcpy(s->rx + s->rx_len, data, len);
            s->rx_len += len;
        }
        return;
    }
    if (kind == M_PTP_DATA) send_msg(from, M_PTP_RST, dport, sport, NULL, 0);
}

/* ---- matching ------------------------------------------------------------------------------ */

enum { MODE_HOST = 1, MODE_CLIENT = 2, MODE_P2P = 3 };
enum { EV_HELLO = 1, EV_JOIN, EV_LEFT, EV_REJECT, EV_CANCEL, EV_ACCEPT, EV_COMPLETE, EV_TIMEOUT,
       EV_ERROR, EV_DISCONNECT, EV_DATA, EV_DATA_CONFIRM, EV_DATA_TIMEOUT };   /* pspsdk */
enum { MB_NONE = 0, MB_REQUESTED, MB_ACCEPTED, MB_DONE };
#define MAX_MATCH 4
#define MAX_MEMBERS 16
typedef struct {
    int used, running, mode, maxpeers;
    uint16_t port;
    uint32_t hello_us, callback;
    uint64_t next_hello;
    uint8_t hello[1024];
    uint32_t hello_len;
    struct { int state; uint8_t mac[6]; } mb[MAX_MEMBERS];
    int join_held;                             /* a client's JOIN waiting for the join gate */
    uint8_t join_mac[6];
    uint8_t join_opt[MSG_MAX];
    uint32_t join_len;
} matching;
static matching g_mt[MAX_MATCH];               /* id = index + 1 */

/* The host's say on a client's JOIN (psp_adhoc_set_join_gate). */
static int (*g_join_gate)(const uint8_t host[6]);
void psp_adhoc_set_join_gate(int (*gate)(const uint8_t host[6])) { g_join_gate = gate; }

static matching *mt_get(uint32_t id) {
    return id >= 1 && id <= MAX_MATCH && g_mt[id - 1].used ? &g_mt[id - 1] : NULL;
}

static int mt_member(matching *m, const uint8_t mac[6], int add) {
    for (int i = 0; i < MAX_MEMBERS; i++) if (m->mb[i].state && !memcmp(m->mb[i].mac, mac, 6)) return i;
    if (!add) return -1;
    for (int i = 0; i < MAX_MEMBERS; i++)
        if (!m->mb[i].state) { memcpy(m->mb[i].mac, mac, 6); m->mb[i].state = MB_REQUESTED; return i; }
    return -1;
}

static void mt_event(matching *m, int event, const uint8_t mac[6], const uint8_t *opt, uint32_t optlen) {
    static const char *const names[] = { "?", "hello", "join", "left", "reject", "cancel", "accept", "complete",
                                         "timeout", "error", "disconnect", "data", "data confirm", "data timeout" };
    if (event != EV_HELLO) {
        char hex[3 * 32 + 1] = "";
        for (uint32_t i = 0; i < optlen && i < 32; i++) snprintf(hex + 3 * i, 4, " %02X", opt[i]);
        adlog("matching %d: event to the game: %s from %02X:%02X, %u bytes:%s", (int)(m - g_mt) + 1,
              event >= 0 && event <= EV_DATA_TIMEOUT ? names[event] : "?", MACTAG(mac), optlen, hex);
    }
    queue_event(1, m->callback, (uint32_t)(m - g_mt) + 1, (uint32_t)event, 0, mac, opt, optlen);
}

/* ---- joining after the start ----
 * At "Begin party play" PSP2i's host stops matching, so its room leaves the
 * other players' lists. While its link stays up, this layer keeps the room:
 * it goes on announcing the host's last HELLO, and answers a late JOIN as
 * the host's matching did for the first players -- the same ACCEPT data,
 * the same matching DATA (the start), then LEFT -- and tells the port
 * (psp_adhoc_set_late_member), which adds the player where the game keeps
 * its party. */
#define SCRIPT_MAX 8
typedef struct { int kind; uint32_t len; uint8_t d[2048]; } scripted;   /* PSP2i's party data: 728 bytes */
static struct {
    int active, members, maxpeers;
    uint16_t port;
    uint8_t hello[1024];
    uint32_t hello_len;
    uint64_t next_hello;
    scripted msg[SCRIPT_MAX];                  /* what the host's matching sent a player, in order */
    int nmsg;
    /* the replay to a late player, paced as a first player sees it: the
     * accept at once, the party a moment later, "the party starts" once its
     * game sits in the waiting room (all at once, it never got there) */
    uint8_t late[6];
    int next;
    uint64_t next_at;
} g_room;
#define LATE_PARTY_US 500000u
#define LATE_START_US 4000000u
static void (*g_late_member)(const uint8_t mac[6], int joined, const uint8_t *join, uint32_t joinlen);
void psp_adhoc_set_late_member(void (*fn)(const uint8_t mac[6], int joined, const uint8_t *join, uint32_t joinlen)) { g_late_member = fn; }

/* PSP2i's party data (its matching DATA, 728 bytes): u32 type (0 the party,
 * 1 "the party starts"), u32 count, then 4 entries of 180 bytes -- the host
 * first, each the JOIN data its player sent, the MAC at +2. Replayed to a
 * late player, the list is the party as it is now: the host, the players
 * still on the link, and the late one (its JOIN data). */
#define PARTY_DATA 728
#define PARTY_ENTRY 180
#define PARTY_MAX 4
static int on_link(const uint8_t mac[6]) {
    psp_adhoc_peer p[MAX_PEERS];
    const int n = peers(p);
    for (int i = 0; i < n; i++) if (!memcmp(p[i].mac, mac, 6)) return 1;
    return 0;
}

static void party_rebuild(uint8_t *d, const uint8_t late[6], const uint8_t *join, uint32_t joinlen) {
    uint8_t out[PARTY_DATA];
    memcpy(out, d, 8);
    memset(out + 8, 0, PARTY_DATA - 8);
    uint32_t count = d[4] | d[5] << 8 | d[6] << 16 | (uint32_t)d[7] << 24, n = 0;
    if (count > PARTY_MAX) count = PARTY_MAX;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = d + 8 + i * PARTY_ENTRY;
        if (i > 0 && (!on_link(e + 2) || !memcmp(e + 2, late, 6))) continue;   /* gone, or this player before */
        memcpy(out + 8 + n++ * PARTY_ENTRY, e, PARTY_ENTRY);
    }
    if (joinlen == PARTY_ENTRY && n < PARTY_MAX) memcpy(out + 8 + n++ * PARTY_ENTRY, join, PARTY_ENTRY);
    out[4] = (uint8_t)n; out[5] = out[6] = out[7] = 0;
    memcpy(d, out, PARTY_DATA);
}

/* The host's matching sends a player something: kept for late players. */
static void room_record(int kind, const uint8_t *d, uint32_t len) {
    if (kind == M_ACCEPT) g_room.nmsg = 0;     /* each accept starts a player's sequence */
    if (len > sizeof g_room.msg[0].d) { adlog("room: a %u-byte message is too long to keep", len); return; }
    if (g_room.nmsg >= SCRIPT_MAX) {           /* full: the oldest data goes, the accept stays */
        memmove(&g_room.msg[1], &g_room.msg[2], sizeof g_room.msg[0] * (SCRIPT_MAX - 2));
        g_room.nmsg--;
    }
    scripted *s = &g_room.msg[g_room.nmsg++];
    s->kind = kind;
    s->len = len;
    if (len) memcpy(s->d, d, len);
    char hex[3 * 96 + 1] = "";
    for (uint32_t i = 0; i < len && i < 96; i++) snprintf(hex + 3 * i, 4, " %02X", d[i]);
    adlog("room: kept for late players: %s, %u bytes:%s", kind == M_ACCEPT ? "accept" : kind == M_LEFT ? "release" : "data", len, hex);
}

/* The host started alone: nothing was sent to a player, so the messages are
 * made here -- an accept like PSP2i's ("MLT" and 5 letters or digits), and
 * the party data with the host's own entry, found in its HELLO data (the
 * 180 bytes from 2 before its MAC). */
static int room_make(void) {
    uint8_t me[6];
    self_mac(me);
    int at = -1;
    for (uint32_t i = 2; i + 6 <= g_room.hello_len && at < 0; i++)
        if (!memcmp(g_room.hello + i, me, 6) && i - 2 + PARTY_ENTRY <= g_room.hello_len) at = (int)i - 2;
    if (at < 0) { adlog("room: the host's entry is not in its HELLO data: nothing to replay"); return 0; }
    static const char AN[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    scripted *s = &g_room.msg[0];
    s->kind = M_ACCEPT;
    s->len = 8;
    memcpy(s->d, "MLT", 3);
    for (int i = 3; i < 8; i++) s->d[i] = (uint8_t)AN[(psp_sched_now_us() / (uint64_t)(i * 7 + 1)) % (sizeof AN - 1)];
    for (int t = 0; t < 2; t++) {
        scripted *p = &g_room.msg[1 + t];
        p->kind = M_DATA;
        p->len = PARTY_DATA;
        memset(p->d, 0, PARTY_DATA);
        p->d[0] = (uint8_t)t;                          /* 0 the party, 1 it starts */
        p->d[4] = 1;
        memcpy(p->d + 8, g_room.hello + at, PARTY_ENTRY);
    }
    g_room.nmsg = 3;
    adlog("room: made the accept and the party data (the host's entry at HELLO +%d)", at);
    return 1;
}

static void room_late_join(const uint8_t from[6], const uint8_t *join, uint32_t joinlen) {
    int present = 1;                                       /* the host and the players still on the link */
    for (int i = 0; i < g_room.nmsg; i++)
        if (g_room.msg[i].kind == M_DATA && g_room.msg[i].len == PARTY_DATA) {
            const uint8_t *d = g_room.msg[i].d;
            const uint32_t c = d[4] | d[5] << 8;
            present = 1;
            for (uint32_t k = 1; k < c && k < PARTY_MAX; k++)
                if (on_link(d + 8 + k * PARTY_ENTRY + 2) && memcmp(d + 8 + k * PARTY_ENTRY + 2, from, 6)) present++;
        }
    g_room.members = present;
    if (g_room.members >= g_room.maxpeers) {
        adlog("room: %02X:%02X asks to join late: the party is full", MACTAG(from));
        send_msg(from, M_REJECT, g_room.port, 0, NULL, 0);
        return;
    }
    int have_data = 0;
    for (int i = 0; i < g_room.nmsg; i++) have_data |= g_room.msg[i].kind == M_DATA && g_room.msg[i].len == PARTY_DATA;
    if (!have_data) room_make();                          /* the host started alone */
    adlog("room: %02X:%02X joins late (%d message(s) replayed)", MACTAG(from), g_room.nmsg);
    if (!g_room.nmsg || g_room.msg[0].kind != M_ACCEPT)
        send_msg(from, M_ACCEPT, g_room.port, 0, NULL, 0);
    for (int i = 0; i < g_room.nmsg; i++)       /* the party as it is now; kept so, for the next late player */
        if (g_room.msg[i].kind == M_DATA && g_room.msg[i].len == PARTY_DATA) party_rebuild(g_room.msg[i].d, from, join, joinlen);
    memcpy(g_room.late, from, 6);
    g_room.next = 0;
    g_room.next_at = 0;                                   /* the accept: at once (room_pace) */
    g_room.members++;
    if (g_late_member) g_late_member(from, 1, join, joinlen);
}

/* Sends the late player's next message when it is due (each vblank). */
static void room_pace(void) {
    if (!g_room.active || g_room.next >= g_room.nmsg || psp_sched_now_us() < g_room.next_at) return;
    const scripted *s = &g_room.msg[g_room.next++];
    send_msg(g_room.late, s->kind, g_room.port, 0, s->d, s->len);
    adlog("room: to %02X:%02X: %s", MACTAG(g_room.late),
          s->kind == M_ACCEPT ? "accept" : s->len == PARTY_DATA && s->d[0] == 1 ? "the party starts" : "the party");
    if (g_room.next < g_room.nmsg) {
        const scripted *n = &g_room.msg[g_room.next];
        g_room.next_at = psp_sched_now_us() + (n->len == PARTY_DATA && n->d[0] == 1 ? LATE_START_US : LATE_PARTY_US);
    }
}

static void mt_init(void) { psp_ret(0); }
static void mt_term(void) { memset(g_mt, 0, sizeof g_mt); psp_ret(0); }

/* (mode, maxpeers, port, bufsize, hellodelay, pingdelay, initcount, msgdelay, callback) */
static void mt_create(void) {
    for (int i = 0; i < MAX_MATCH; i++)
        if (!g_mt[i].used) {
            memset(&g_mt[i], 0, sizeof g_mt[i]);
            g_mt[i].used = 1;
            g_mt[i].mode = (int)psp_arg(0);
            g_mt[i].maxpeers = (int)psp_arg(1);
            g_mt[i].port = (uint16_t)psp_arg(2);
            g_mt[i].hello_us = psp_arg(4);
            g_mt[i].callback = psp_arg(8);
            keep_link();
            if (g_mt[i].mode == MODE_HOST) memset(&g_room, 0, sizeof g_room);
            /* The game's role, from its matching mode: the link starts here
             * (host: at once; join: the host's address is asked). */
            if (g_link && (g_link->state() == PSP_ADHOC_LINK_IDLE || g_link->state() == PSP_ADHOC_LINK_FAILED))
                g_link->begin(g_mt[i].mode == MODE_HOST ? PSP_ADHOC_ROLE_HOST : PSP_ADHOC_ROLE_JOIN);
            adlog("matching %d: %s, up to %d players, port %u", i + 1,
                 g_mt[i].mode == MODE_HOST ? "host" : g_mt[i].mode == MODE_CLIENT ? "client" : "peer to peer",
                 g_mt[i].maxpeers, g_mt[i].port);
            psp_ret((uint32_t)i + 1);
            return;
        }
    psp_ret(ERR_ERROR);
}

static void set_hello(matching *m, uint32_t len, uint32_t data) {
    if (len > sizeof m->hello) len = sizeof m->hello;
    m->hello_len = data ? len : 0;
    if (m->hello_len) psp_mem_read_block(m->hello, data, len);
    char hex[3 * 64 + 1] = "";
    for (uint32_t i = 0; i < m->hello_len && i < 64; i++) snprintf(hex + 3 * i, 4, " %02X", m->hello[i]);
    adlog("matching %d: HELLO data now %u bytes:%s", (int)(m - g_mt) + 1, m->hello_len, hex);
    for (uint32_t row = 64; row < m->hello_len; row += 64) {
        char h2[3 * 64 + 1] = "";
        for (uint32_t i = row; i < m->hello_len && i < row + 64; i++) snprintf(h2 + 3 * (i - row), 4, " %02X", m->hello[i]);
        adlog("  HELLO +%u:%s", row, h2);
    }
}

/* (id, evthpri, evthstack, inthpri, inthstack, optlen, optdata) */
static void mt_start(void) {
    matching *m = mt_get(psp_arg(0));
    if (!m) { psp_ret(ERR_ERROR); return; }
    set_hello(m, psp_arg(5), psp_arg(6));
    m->running = 1;
    m->next_hello = 0;
    psp_ret(0);
}

static void mt_stop(void) {
    matching *m = mt_get(psp_arg(0));
    if (m && m->running && m->mode == MODE_HOST) {
        int n = 1;                                         /* the host */
        for (int i = 0; i < MAX_MEMBERS; i++) if (m->mb[i].state == MB_DONE) n++;
        g_room.active = 1;
        g_room.members = n;
        g_room.maxpeers = m->maxpeers;
        g_room.port = m->port;
        g_room.hello_len = m->hello_len;
        memcpy(g_room.hello, m->hello, m->hello_len);
        g_room.next_hello = 0;
        g_room.next = SCRIPT_MAX;                          /* no late player yet: nothing to send */
        adlog("room: kept open for late players (%d of %d, %d message(s) to replay)", n, m->maxpeers, g_room.nmsg);
    }
    if (m && m->running) {
        for (int i = 0; i < MAX_MEMBERS; i++)
            if (m->mb[i].state) send_msg(m->mb[i].mac, M_LEFT, m->port, 0, NULL, 0);
        memset(m->mb, 0, sizeof m->mb);
        m->join_held = 0;
        m->running = 0;
    }
    psp_ret(0);
}

static void mt_delete(void) {
    matching *m = mt_get(psp_arg(0));
    if (m) memset(m, 0, sizeof *m);
    psp_ret(0);
}

/* (id, optlen, optdata) */
static void mt_set_hello_opt(void) {
    matching *m = mt_get(psp_arg(0));
    if (!m) { psp_ret(ERR_ERROR); return; }
    set_hello(m, psp_arg(1), psp_arg(2));
    psp_ret(0);
}

static void read_opt(uint32_t len, uint32_t data, uint8_t *out, uint32_t *n) {
    *n = data && len <= MSG_MAX - 5 ? len : 0;
    if (*n) psp_mem_read_block(out, data, *n);
}

/* (id, mac, optlen, optdata): a client asks the host to join; the host
 * accepts a client. */
static void mt_select_target(void) {
    matching *m = mt_get(psp_arg(0));
    if (!m) { psp_ret(ERR_ERROR); return; }
    adlog("matching %d: %s", (int)(m - g_mt) + 1, m->mode == MODE_HOST ? "accepting a player" : "asking to join");
    uint8_t mac[6], opt[MSG_MAX];
    uint32_t n;
    get_mac(psp_arg(1), mac);
    read_opt(psp_arg(2), psp_arg(3), opt, &n);
    const int k = mt_member(m, mac, 1);
    if (k < 0) { psp_ret(ERR_ERROR); return; }
    if (m->mode == MODE_HOST) { m->mb[k].state = MB_ACCEPTED; send_msg(mac, M_ACCEPT, m->port, 0, opt, n); room_record(M_ACCEPT, opt, n); }
    else {
        m->mb[k].state = MB_REQUESTED;
        const int g = g_join_gate ? g_join_gate(mac) : 1;
        if (g > 0) send_msg(mac, M_JOIN, m->port, 0, opt, n);
        else {                                  /* held (asking), or turned down at the next poll */
            m->join_held = 1;
            memcpy(m->join_mac, mac, 6);
            memcpy(m->join_opt, opt, n);
            m->join_len = n;
            adlog("matching %d: the join waits for the host's room password", (int)(m - g_mt) + 1);
        }
    }
    psp_ret(0);
}

/* Held JOINs: sent once the gate opens; a closed gate is the host's REJECT. */
static void joins_held(void) {
    for (int i = 0; i < MAX_MATCH; i++) {
        matching *m = &g_mt[i];
        if (!m->used || !m->join_held) continue;
        const int g = g_join_gate ? g_join_gate(m->join_mac) : 1;
        if (g == 0) continue;
        m->join_held = 0;
        const int k = mt_member(m, m->join_mac, 0);
        if (g > 0) {
            adlog("matching %d: room password accepted: asking to join", i + 1);
            send_msg(m->join_mac, M_JOIN, m->port, 0, m->join_opt, m->join_len);
        } else {
            adlog("matching %d: no room password: the join is turned down", i + 1);
            if (k >= 0) m->mb[k].state = MB_NONE;
            mt_event(m, EV_REJECT, m->join_mac, NULL, 0);
        }
    }
}

/* (id, mac, optlen, optdata): withdraw a request, or turn a client down. */
static void mt_cancel_target(void) {
    matching *m = mt_get(psp_arg(0));
    if (!m) { psp_ret(ERR_ERROR); return; }
    uint8_t mac[6], opt[MSG_MAX];
    uint32_t n;
    get_mac(psp_arg(1), mac);
    read_opt(psp_arg(2), psp_arg(3), opt, &n);
    if (m->join_held && !memcmp(m->join_mac, mac, 6)) m->join_held = 0;   /* never sent: nothing to withdraw */
    const int k = mt_member(m, mac, 0);
    if (k >= 0) {
        const int done = m->mb[k].state == MB_DONE;
        send_msg(mac, done ? M_LEFT : m->mode == MODE_HOST ? M_REJECT : M_CANCEL, m->port, 0, opt, n);
        if (done && m->mode == MODE_HOST) room_record(M_LEFT, opt, n);   /* "the party starts" (PSP2i) */
        m->mb[k].state = MB_NONE;
    }
    psp_ret(0);
}

/* (id, mac, datalen, data) */
static void mt_send_data(void) {
    matching *m = mt_get(psp_arg(0));
    if (!m) { psp_ret(ERR_ERROR); return; }
    uint8_t mac[6], opt[MSG_MAX];
    uint32_t n;
    get_mac(psp_arg(1), mac);
    read_opt(psp_arg(2), psp_arg(3), opt, &n);
    if (m->mode == MODE_HOST) room_record(M_DATA, opt, n);
    psp_ret(send_msg(mac, M_DATA, m->port, 0, opt, n) == 0 ? 0 : ERR_ERROR);
}

static void mt_abort_send(void) { psp_ret(0); }

static void mt_message(const uint8_t from[6], int kind, uint16_t port, const uint8_t *opt, uint32_t optlen) {
    int taken = 0;
    for (int i = 0; i < MAX_MATCH; i++) if (g_mt[i].used && g_mt[i].running && g_mt[i].port == port) taken = 1;
    if (!taken && kind == M_JOIN && g_room.active && g_room.port == port) { room_late_join(from, opt, optlen); return; }
    for (int i = 0; i < MAX_MATCH; i++) {
        matching *m = &g_mt[i];
        if (!m->used || !m->running || m->port != port) continue;
        int k = mt_member(m, from, 0);
        static const char *const names[] = { "hello", "join", "accept", "reject", "cancel", "complete", "data", "data ack", "left" };
        if (kind != M_HELLO && kind != M_DATA && kind != M_DATA_ACK && kind >= M_HELLO && kind <= M_LEFT)
            adlog("matching %d: %s from %02X:%02X", i + 1, names[kind - M_HELLO], from[4], from[5]);
        switch (kind) {
        case M_HELLO:
            if (m->mode == MODE_CLIENT && (k < 0 || m->mb[k].state != MB_DONE)) mt_event(m, EV_HELLO, from, opt, optlen);
            break;
        case M_JOIN:
            if (m->mode != MODE_CLIENT && (k = mt_member(m, from, 1)) >= 0) {
                m->mb[k].state = MB_REQUESTED;
                mt_event(m, EV_JOIN, from, opt, optlen);
            }
            break;
        case M_ACCEPT:                              /* the host took us: tell it we are in */
            if ((k = mt_member(m, from, 1)) >= 0) {
                m->mb[k].state = MB_DONE;
                mt_event(m, EV_ACCEPT, from, opt, optlen);
                mt_event(m, EV_COMPLETE, from, NULL, 0);
                send_msg(from, M_COMPLETE, m->port, 0, NULL, 0);
            }
            break;
        case M_COMPLETE:
            if (k >= 0) { m->mb[k].state = MB_DONE; mt_event(m, EV_COMPLETE, from, NULL, 0); }
            break;
        case M_REJECT:
            if (k >= 0) { m->mb[k].state = MB_NONE; mt_event(m, EV_REJECT, from, opt, optlen); }
            break;
        case M_CANCEL:
            if (k >= 0) { m->mb[k].state = MB_NONE; mt_event(m, EV_CANCEL, from, opt, optlen); }
            break;
        case M_LEFT:
            if (k >= 0) { m->mb[k].state = MB_NONE; mt_event(m, EV_LEFT, from, NULL, 0); }
            break;
        case M_DATA:
            mt_event(m, EV_DATA, from, opt, optlen);
            send_msg(from, M_DATA_ACK, m->port, 0, NULL, 0);
            break;
        case M_DATA_ACK:
            mt_event(m, EV_DATA_CONFIRM, from, NULL, 0);
            break;
        }
        return;
    }
}

/* Players who left the link: their matching membership and streams end. */
static void peers_check(void) {
    psp_adhoc_peer p[MAX_PEERS + 1];
    int n = peers(p);
    static psp_adhoc_peer was[MAX_PEERS];
    static int nwas;
    for (int i = 0; i < nwas; i++) {                       /* gone since the last check */
        int there = 0;
        for (int q = 0; q < n && !there; q++) there = !memcmp(p[q].mac, was[i].mac, 6);
        if (!there && g_room.active && g_late_member) g_late_member(was[i].mac, 0, NULL, 0);
    }
    memcpy(was, p, sizeof was[0] * (size_t)n);
    nwas = n;
    self_mac(p[n].mac);                            /* streams to oneself never leave */
    n++;
    for (int i = 0; i < MAX_MATCH; i++) {
        matching *m = &g_mt[i];
        if (!m->used) continue;
        for (int j = 0; j < MAX_MEMBERS; j++) {
            if (!m->mb[j].state) continue;
            int there = 0;
            for (int q = 0; q < n && !there; q++) there = !memcmp(p[q].mac, m->mb[j].mac, 6);
            if (!there) { mt_event(m, EV_DISCONNECT, m->mb[j].mac, NULL, 0); m->mb[j].state = MB_NONE; }
        }
    }
    for (int i = 0; i < MAX_PTP; i++) {
        ptp *s = &g_ptp[i];
        if (s->state != P_OPEN && s->state != P_SYN_SENT) continue;
        int there = 0;
        for (int q = 0; q < n && !there; q++) there = !memcmp(p[q].mac, s->rmac, 6);
        if (!there) s->state = P_PEER_CLOSED;
    }
}

/* Every few seconds while streams are open: each one's ports, bytes each
 * way and bytes waiting unread -- which side a stalled exchange waits on. */
static void ptp_status(void) {
    char line[1024];
    int n = 0, open = 0;
    for (int i = 0; i < MAX_PTP && n < (int)sizeof line - 80; i++) {
        const ptp *s = &g_ptp[i];
        if (s->state != P_OPEN && s->state != P_PEER_CLOSED) continue;
        open++;
        n += snprintf(line + n, sizeof line - (size_t)n, " [%d %u->%02X:%02X:%u sent %u got %u unread %u%s]", i + 1,
                      s->lport, MACTAG(s->rmac), s->rport, s->sent, s->rcvd, s->rx_len,
                      s->state == P_PEER_CLOSED ? " closed by them" : "");
    }
    if (open) adlog("streams:%s", line);
}

/* ---- the link: messages in, timers ----------------------------------------------------- */

static void handle_msg(const uint8_t from[6], const uint8_t *buf, uint32_t n) {
    if (n < 5) return;
    const uint16_t p1 = (uint16_t)(buf[1] | buf[2] << 8), p2 = (uint16_t)(buf[3] | buf[4] << 8);
    if (buf[0] < M_HELLO) ptp_message(from, buf[0], p1, p2, buf + 5, n - 5);
    else mt_message(from, buf[0], p1, buf + 5, n - 5);
}

static void net_pump(void) {
    if (!g_link || g_link->state() != PSP_ADHOC_LINK_UP) { loop_clear(); return; }
    uint8_t from[6], buf[MSG_MAX];
    if (g_loop_head) {
        loopmsg *m = g_loop_head;                  /* taken whole: handling may queue more */
        g_loop_head = g_loop_tail = NULL;
        self_mac(from);
        while (m) { loopmsg *n = m->next; handle_msg(from, m->d, m->n); free(m); m = n; }
    }
    for (int guard = 0; guard < 256; guard++) {
        const int n = g_link->recv(from, buf, sizeof buf);
        if (n == 0) break;
        handle_msg(from, buf, (uint32_t)n);
    }
}

static void adhoc_vblank(void) {
    if (g_end_at && psp_sched_now_us() >= g_end_at) {
        g_end_at = 0;
        adlog("the game left the session %llu s ago: the link ends", LINGER_US / 1000000);
        if (g_link && g_link->state() != PSP_ADHOC_LINK_IDLE) g_link->end();
    }
    ds_poll();
    net_pump();
    if (g_link && g_link->state() == PSP_ADHOC_LINK_UP) {
        const uint64_t now = psp_sched_now_us();
        for (int i = 0; i < MAX_MATCH; i++) {
            matching *m = &g_mt[i];
            if (!m->used || !m->running || m->mode == MODE_CLIENT || now < m->next_hello) continue;
            send_msg(BCAST, M_HELLO, m->port, 0, m->hello, m->hello_len);
            m->next_hello = now + (m->hello_us ? m->hello_us : 1000000);
        }
        int hosting = 0;
        for (int i = 0; i < MAX_MATCH; i++) if (g_mt[i].used && g_mt[i].running && g_mt[i].mode == MODE_HOST) hosting = 1;
        room_pace();
        if (g_room.active && !hosting && now >= g_room.next_hello) {
            send_msg(BCAST, M_HELLO, g_room.port, 0, g_room.hello, g_room.hello_len);
            g_room.next_hello = now + 1000000;
        }
        static uint64_t next_check;
        if (now >= next_check) { peers_check(); next_check = now + 500000; }
        joins_held();
        static uint64_t next_status;
        if (now >= next_status) { ptp_status(); next_status = now + 5000000; }
    }
    deliver_events();
}

/* ---- registration ------------------------------------------------------------------------ */

void psp_adhoc_reset(void) {
    for (int i = 0; i < MAX_PTP; i++) if (g_ptp[i].state) ptp_free(&g_ptp[i]);
    for (int i = 0; i < g_nev; i++) free(g_ev[i].opt);
    g_nev = 0;
    memset(g_mt, 0, sizeof g_mt);
    memset(g_handler, 0, sizeof g_handler);
    g_ctl_connected = 0;
    g_ds_state = DS_NONE;
    g_ds_block = 0;
    g_nc_param = 0;
    g_nc_state = NC_NONE;
    g_nc_adhoc = 0;
    g_end_at = 0;
    memset(&g_room, 0, sizeof g_room);
    loop_clear();
    g_scratch = 0;                      /* the guest heap is new after a reboot */
    g_scratch_pos = 0;
}

void psp_adhoc_register(void) {
    /* names: pspsdk's library stubs; the Discover calls have none there */
    psp_hle_register(0x0C622081, "sceWlanDrv", "sceWlanGetEtherAddr", wlan_ether_addr);
    psp_hle_register(0xE1D621D7, "sceNetAdhoc", "sceNetAdhocInit", adhoc_init);
    psp_hle_register(0xA62C6F57, "sceNetAdhoc", "sceNetAdhocTerm", adhoc_term);
    psp_hle_register(0x877F6D66, "sceNetAdhoc", "sceNetAdhocPtpOpen", ptp_open);
    psp_hle_register(0xFC6FC07B, "sceNetAdhoc", "sceNetAdhocPtpConnect", ptp_connect);
    psp_hle_register(0xE08BDAC1, "sceNetAdhoc", "sceNetAdhocPtpListen", ptp_listen);
    psp_hle_register(0x9DF81198, "sceNetAdhoc", "sceNetAdhocPtpAccept", ptp_accept);
    psp_hle_register(0x4DA4C788, "sceNetAdhoc", "sceNetAdhocPtpSend", ptp_send);
    psp_hle_register(0x8BEA2B3E, "sceNetAdhoc", "sceNetAdhocPtpRecv", ptp_recv);
    psp_hle_register(0x9AC2EEAC, "sceNetAdhoc", "sceNetAdhocPtpFlush", ok);
    psp_hle_register(0x157E6225, "sceNetAdhoc", "sceNetAdhocPtpClose", ptp_close);
    psp_hle_register(0xB9685118, "sceNetAdhoc", "sceNetAdhocGetPtpStat", ptp_get_stat);
    psp_hle_register(0x73BFD52D, "sceNetAdhoc", "sceNetAdhocSetSocketAlert", ok);
    psp_hle_register(0x89360950, "sceNet", "sceNetEtherNtostr", ether_ntostr);
    psp_hle_register(0xD27961C9, "sceNet", "sceNetEtherStrton", ether_strton);
    psp_hle_register(0xE26F226E, "sceNetAdhocctl", "sceNetAdhocctlInit", ctl_init);
    psp_hle_register(0x9D689E13, "sceNetAdhocctl", "sceNetAdhocctlTerm", ctl_term);
    psp_hle_register(0x20B317A0, "sceNetAdhocctl", "sceNetAdhocctlAddHandler", ctl_add_handler);
    psp_hle_register(0x8ABADD51, "sceNetApctl", "sceNetApctlAddHandler", apctl_add_handler);
    psp_hle_register(0x5963991B, "sceNetApctl", "sceNetApctlDelHandler", apctl_del_handler);
    psp_hle_register(0x24FE91A1, "sceNetApctl", "sceNetApctlDisconnect", apctl_disconnect);
    psp_hle_register(0x6402490B, "sceNetAdhocctl", "sceNetAdhocctlDelHandler", ctl_del_handler);
    psp_hle_register(0x34401D65, "sceNetAdhocctl", "sceNetAdhocctlDisconnect", ctl_disconnect);
    psp_hle_register(0xE162CB14, "sceNetAdhocctl", "sceNetAdhocctlGetPeerList", ctl_get_peer_list);
    psp_hle_register(0x8DB83FDC, "sceNetAdhocctl", "sceNetAdhocctlGetPeerInfo", ctl_get_peer_info);
    psp_hle_register(0x4DB1E739, "sceUtility", "sceUtilityNetconfInitStart", nc_init_start);
    psp_hle_register(0x91E70E35, "sceUtility", "sceUtilityNetconfUpdate", nc_update);
    psp_hle_register(0x6332AA39, "sceUtility", "sceUtilityNetconfGetStatus", nc_get_status);
    psp_hle_register(0xF88155F6, "sceUtility", "sceUtilityNetconfShutdownStart", nc_shutdown_start);
    psp_hle_register(0x941B3877, "sceNetAdhocDiscover", NULL, ds_init_start);
    psp_hle_register(0x944DDBC6, "sceNetAdhocDiscover", NULL, ds_get_status);
    psp_hle_register(0x52DE1B97, "sceNetAdhocDiscover", NULL, ok);
    psp_hle_register(0xA2246614, "sceNetAdhocDiscover", NULL, ds_term);
    psp_hle_register(0xF7D13214, "sceNetAdhocDiscover", NULL, ds_stop);
    psp_hle_register(0x2A2A1E07, "sceNetAdhocMatching", "sceNetAdhocMatchingInit", mt_init);
    psp_hle_register(0x7945ECDA, "sceNetAdhocMatching", "sceNetAdhocMatchingTerm", mt_term);
    psp_hle_register(0xCA5EDA6F, "sceNetAdhocMatching", "sceNetAdhocMatchingCreate", mt_create);
    psp_hle_register(0x93EF3843, "sceNetAdhocMatching", "sceNetAdhocMatchingStart", mt_start);
    psp_hle_register(0x32B156B3, "sceNetAdhocMatching", "sceNetAdhocMatchingStop", mt_stop);
    psp_hle_register(0xF16EAF4F, "sceNetAdhocMatching", "sceNetAdhocMatchingDelete", mt_delete);
    psp_hle_register(0xB58E61B7, "sceNetAdhocMatching", "sceNetAdhocMatchingSetHelloOpt", mt_set_hello_opt);
    psp_hle_register(0x5E3D4B79, "sceNetAdhocMatching", "sceNetAdhocMatchingSelectTarget", mt_select_target);
    psp_hle_register(0x8F58BEDF, "sceNetAdhocMatching", "sceNetAdhocMatchingCancelTargetWithOpt", mt_cancel_target);
    psp_hle_register(0xF79472D7, "sceNetAdhocMatching", "sceNetAdhocMatchingSendData", mt_send_data);
    psp_hle_register(0xEC19337D, "sceNetAdhocMatching", "sceNetAdhocMatchingAbortSendData", mt_abort_send);
    psp_sched_set_hle_vblank(adhoc_vblank);
    psp_adhoc_reset();
}
