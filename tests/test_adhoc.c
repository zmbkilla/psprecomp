/* Ad hoc tests (src/hle/adhoc.c) against a fake link that plays the other
 * player: the connect step, the address and peer list, and PTP streams --
 * connect (refused, then accepted), send, receive, accept. No network. */

#include "psprecomp/hle.h"
#include "psprecomp/adhoc.h"
#include "psprecomp/mem.h"
#include "psprecomp/cpu.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                                       \
    do {                                                       \
        if (!(cond)) {                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);        \
            printf(__VA_ARGS__);                               \
            printf("\n");                                      \
            failures++;                                        \
        }                                                      \
    } while (0)

static uint32_t call(uint32_t nid, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3,
                     uint32_t t0, uint32_t t1, uint32_t t2, uint32_t t3) {
    psp_cpu.r[PSP_REG_A0] = a0; psp_cpu.r[PSP_REG_A1] = a1;
    psp_cpu.r[PSP_REG_A2] = a2; psp_cpu.r[PSP_REG_A3] = a3;
    psp_cpu.r[PSP_REG_T0] = t0; psp_cpu.r[PSP_REG_T0 + 1] = t1;
    psp_cpu.r[PSP_REG_T0 + 2] = t2; psp_cpu.r[PSP_REG_T0 + 3] = t3;
    psp_hle_call(nid);
    return psp_cpu.r[PSP_REG_V0];
}
#define CALL(nid, ...) call(nid, __VA_ARGS__)

/* ---- the fake link: one other player, messages queued both ways ---- */
static const uint8_t ME[6] = { 0x02, 0x50, 0x32, 0x69, 0x00, 0x01 };
static const uint8_t PEER[6] = { 0x02, 0x50, 0x32, 0x69, 0x00, 0x02 };
static int g_state;
static struct { uint8_t d[512]; int n; } g_out[64], g_in[64];
static int g_nout, g_nin, g_inpos;

static int g_role = -1;
static void l_begin(int role) { g_role = role; g_state = PSP_ADHOC_LINK_ASKING; }
static int  l_state(void) { return g_state; }
static void l_end(void) { g_state = PSP_ADHOC_LINK_IDLE; }
static void l_self(uint8_t mac[6], char nick[128]) { memcpy(mac, ME, 6); strcpy(nick, "ME"); }
static int  l_peers(psp_adhoc_peer *out, int max) {
    if (max < 1) return 0;
    memcpy(out[0].mac, PEER, 6);
    strcpy(out[0].nickname, "PEER");
    return 1;
}
static int l_send(const uint8_t to[6], const uint8_t *d, uint32_t n) {
    (void)to;
    if (g_nout < 64 && n <= 512) { memcpy(g_out[g_nout].d, d, n); g_out[g_nout].n = (int)n; g_nout++; }
    return 0;
}
static int l_recv(uint8_t from[6], uint8_t *buf, uint32_t cap) {
    if (g_inpos >= g_nin) return 0;
    memcpy(from, PEER, 6);
    const int n = g_in[g_inpos].n;
    if ((uint32_t)n > cap) { g_inpos++; return -1; }
    memcpy(buf, g_in[g_inpos].d, (size_t)n);
    g_inpos++;
    return n;
}
static const psp_adhoc_link LINK = { l_begin, l_state, l_end, l_self, l_peers, l_send, l_recv };

/* a message from the peer: kind, ports, data */
static void peer_says(int kind, uint16_t p1, uint16_t p2, const char *data) {
    uint8_t *d = g_in[g_nin].d;
    const int n = data ? (int)strlen(data) : 0;
    d[0] = (uint8_t)kind; d[1] = (uint8_t)p1; d[2] = (uint8_t)(p1 >> 8); d[3] = (uint8_t)p2; d[4] = (uint8_t)(p2 >> 8);
    if (n) memcpy(d + 5, data, (size_t)n);
    g_in[g_nin].n = 5 + n;
    g_nin++;
}
static int last_kind(void) { return g_nout ? g_out[g_nout - 1].d[0] : 0; }

enum { M_PTP_SYN = 1, M_PTP_ACK, M_PTP_RST, M_PTP_DATA, M_PTP_FIN };
#define NOT_YET 0x80410709u
#define REFUSED 0x80410718u

int main(void) {
    CHECK(psp_mem_init() == 0, "memory init");
    psp_cpu_reset();
    psp_cpu.r[PSP_REG_SP] = 0x08810000u;
    psp_hle_init();
    psp_adhoc_set_link(&LINK);

    /* the connect step (sceNetAdhocDiscover): running while the player picks, then done */
    const uint32_t BLOCK = 0x08900000u;
    for (uint32_t i = 0; i < 0x40; i += 4) psp_write32(BLOCK + i, 0xEEEEEEEEu);
    CHECK(CALL(0x941B3877, BLOCK, 0, 0, 0, 0, 0, 0, 0) == 0, "Discover InitStart");
    CHECK(g_state == PSP_ADHOC_LINK_ASKING, "the link asks the player");
    CHECK(CALL(0x944DDBC6, 0xFFFFFFFFu, 0, 0, 0, 0, 0, 0, 0) == 1, "running while asking");
    g_state = PSP_ADHOC_LINK_UP;
    CHECK(CALL(0x944DDBC6, 0xFFFFFFFFu, 0, 0, 0, 0, 0, 0, 0) == 2, "done once the link is up");
    CHECK(psp_read32(BLOCK + 0x20) == 0, "result 0 at block + 0x20 (0x%08X)", psp_read32(BLOCK + 0x20));

    /* the address and the peer list */
    const uint32_t MAC = 0x08900100u;
    CHECK(CALL(0x0C622081, MAC, 0, 0, 0, 0, 0, 0, 0) == 0 && psp_read8(MAC + 5) == 0x01, "sceWlanGetEtherAddr gives this player's address");
    const uint32_t LEN = 0x08900200u, BUF = 0x08900300u;
    CHECK(CALL(0xE162CB14, LEN, 0, 0, 0, 0, 0, 0, 0) == 0 && psp_read32(LEN) == 152, "peer list size: one peer, 152 bytes");
    CHECK(CALL(0xE162CB14, LEN, BUF, 0, 0, 0, 0, 0, 0) == 0 && psp_read8(BUF + 132 + 5) == 0x02, "the peer's address in the list");

    /* PTP: connect -- the first try is refused (no one listening yet), then accepted */
    const uint32_t PMAC = 0x08900400u;
    for (int i = 0; i < 6; i++) psp_write8(PMAC + (uint32_t)i, PEER[i]);
    uint32_t s = CALL(0x877F6D66, MAC, 0, PMAC, 1, 2792, 200000, 300, 0);
    CHECK(s >= 1, "PtpOpen gives a socket (%u)", s);
    CHECK(CALL(0xFC6FC07B, s, 0, 1, 0, 0, 0, 0, 0) == NOT_YET && last_kind() == M_PTP_SYN, "Connect sends SYN and answers not-yet");
    const uint16_t lport = (uint16_t)(g_out[g_nout - 1].d[1] | g_out[g_nout - 1].d[2] << 8);
    peer_says(M_PTP_RST, 1, lport, NULL);
    CHECK(CALL(0xFC6FC07B, s, 0, 1, 0, 0, 0, 0, 0) == REFUSED, "a refused connect answers 0x80410718");
    CHECK(CALL(0xFC6FC07B, s, 0, 1, 0, 0, 0, 0, 0) == NOT_YET && last_kind() == M_PTP_SYN, "a new try sends SYN again");
    peer_says(M_PTP_ACK, 1, lport, NULL);
    CHECK(CALL(0xFC6FC07B, s, 0, 1, 0, 0, 0, 0, 0) == 0, "Connect completes on the ACK");

    /* send and receive */
    const uint32_t DATA = 0x08900500u, DLEN = 0x08900600u;
    psp_mem_write_block(DATA, "hello", 5);
    psp_write32(DLEN, 5);
    CHECK(CALL(0x4DA4C788, s, DATA, DLEN, 0, 1, 0, 0, 0) == 0 && last_kind() == M_PTP_DATA, "Send sends DATA");
    CHECK(g_out[g_nout - 1].n == 10 && !memcmp(g_out[g_nout - 1].d + 5, "hello", 5), "with the bytes");
    psp_write32(DLEN, 64);
    CHECK(CALL(0x8BEA2B3E, s, DATA, DLEN, 0, 1, 0, 0, 0) == NOT_YET, "Recv with nothing: not-yet");
    peer_says(M_PTP_DATA, 1, lport, "abcdefgh");
    psp_write32(DLEN, 3);
    CHECK(CALL(0x8BEA2B3E, s, DATA, DLEN, 0, 1, 0, 0, 0) == 0 && psp_read32(DLEN) == 3 && psp_read8(DATA) == 'a', "Recv takes what fits");
    psp_write32(DLEN, 64);
    CHECK(CALL(0x8BEA2B3E, s, DATA, DLEN, 0, 1, 0, 0, 0) == 0 && psp_read32(DLEN) == 5 && psp_read8(DATA) == 'd', "then the rest");
    peer_says(M_PTP_FIN, 1, lport, NULL);
    CHECK(CALL(0x8BEA2B3E, s, DATA, DLEN, 0, 1, 0, 0, 0) != NOT_YET, "after the peer closes: an error, not not-yet");
    CHECK(CALL(0x157E6225, s, 0, 0, 0, 0, 0, 0, 0) == 0, "Close");

    /* accept: a SYN to a listening port becomes a socket, answered with ACK */
    const uint32_t l = CALL(0xE08BDAC1, MAC, 1, 2792, 200000, 300, 1, 0, 0);
    CHECK(l >= 1, "PtpListen");
    const uint32_t AMAC = 0x08900700u, APORT = 0x08900710u;
    CHECK(CALL(0x9DF81198, l, AMAC, APORT, 0, 1, 0, 0, 0) == NOT_YET, "Accept with no one: not-yet");
    peer_says(M_PTP_SYN, 0x4321, 1, NULL);
    const uint32_t a = CALL(0x9DF81198, l, AMAC, APORT, 0, 1, 0, 0, 0);
    CHECK(a >= 1 && a != l && last_kind() == M_PTP_ACK, "Accept gives a socket and sends ACK");
    CHECK(psp_read8(AMAC + 5) == 0x02 && psp_read16(APORT) == 0x4321, "with the peer's address and port");
    peer_says(M_PTP_SYN, 0x1111, 9, NULL);
    psp_write32(DLEN, 64);
    CALL(0x8BEA2B3E, a, DATA, DLEN, 0, 1, 0, 0, 0);          /* pumps the link */
    CHECK(last_kind() == M_PTP_RST, "a SYN to a port no one listens on is refused");

    /* the network dialog with the ad hoc action: ends with result 0 at once,
     * no question -- matching starts the link in the game's role */
    g_state = PSP_ADHOC_LINK_IDLE;
    const uint32_t NC = 0x08900800u;
    for (uint32_t i = 0; i < 0x44; i += 4) psp_write32(NC + i, 0);
    psp_write32(NC + 0x30, 2);                               /* PSP_NETCONF_ACTION_CONNECT_ADHOC */
    psp_write32(NC + 0x1C, 0xEEEEEEEEu);
    const uint32_t NC_INIT = 0x4DB1E739, NC_STATUS = 0x6332AA39, NC_UPDATE = 0x91E70E35, NC_SHUT = 0xF88155F6;
    g_role = -1;
    CHECK(CALL(NC_INIT, NC, 0, 0, 0, 0, 0, 0, 0) == 0 && g_state == PSP_ADHOC_LINK_IDLE, "the ad hoc dialog asks nothing");
    CHECK(CALL(NC_STATUS, 0, 0, 0, 0, 0, 0, 0, 0) == 1, "INIT");
    CHECK(CALL(NC_STATUS, 0, 0, 0, 0, 0, 0, 0, 0) == 3, "QUIT at once");
    CHECK(psp_read32(NC + 0x1C) == 0, "with result 0 (0x%08X)", psp_read32(NC + 0x1C));
    CHECK(CALL(NC_SHUT, 0, 0, 0, 0, 0, 0, 0, 0) == 0 && CALL(NC_STATUS, 0, 0, 0, 0, 0, 0, 0, 0) == 4, "FINISHED");
    CHECK(CALL(NC_STATUS, 0, 0, 0, 0, 0, 0, 0, 0) == 0, "then NONE");

    /* matching starts the link in the game's role: mode 2 joins (the address is asked) */
    CHECK(CALL(0xCA5EDA6F, 2, 4, 7, 1024, 0, 0, 0, 0) >= 1 && g_role == PSP_ADHOC_ROLE_JOIN && g_state == PSP_ADHOC_LINK_ASKING,
          "MatchingCreate as client: the link joins (role %d)", g_role);
    g_state = PSP_ADHOC_LINK_UP;

    /* MAC addresses as text and back (PSP2i hands the host's address over as text) */
    const uint32_t MACIN = 0x08901000u, TEXT = 0x08901100u, MACOUT = 0x08901200u;
    const uint8_t mac[6] = { 0x02, 0x50, 0x32, 0x69, 0xAB, 0x0C };
    char text[18];
    for (int i = 0; i < 6; i++) psp_write8(MACIN + (uint32_t)i, mac[i]);
    CHECK(CALL(0x89360950, MACIN, TEXT, 0, 0, 0, 0, 0, 0) == 0, "Ntostr");
    psp_str(TEXT, text, sizeof text);
    CHECK(!strcmp(text, "02:50:32:69:ab:0c"), "as text (%s)", text);
    CHECK(CALL(0xD27961C9, TEXT, MACOUT, 0, 0, 0, 0, 0, 0) == 0, "Strton");
    int same = 1;
    for (int i = 0; i < 6; i++) same &= psp_read8(MACOUT + (uint32_t)i) == mac[i];
    CHECK(same, "and back to the same address");

    /* a stream to oneself (PSP2i's host is a client of its own party) */
    const uint32_t SELF = 0x08901300u, PEERMAC = 0x08901310u, PEERPORT = 0x08901320u;
    for (int i = 0; i < 6; i++) psp_write8(SELF + (uint32_t)i, ME[i]);
    const int nout = g_nout;
    const uint32_t lis = CALL(0xE08BDAC1, SELF, 13009, 0x2000, 0, 0, 0, 0, 0);
    const uint32_t cli = CALL(0x877F6D66, SELF, 0, SELF, 13009, 0x2000, 0, 0, 0);
    CHECK(CALL(0xFC6FC07B, cli, 0, 1, 0, 0, 0, 0, 0) == 0x80410709u, "connect to oneself: not yet");
    const uint32_t acc = CALL(0x9DF81198, lis, PEERMAC, PEERPORT, 0, 1, 0, 0, 0);
    CHECK(acc > 0 && acc < 0x80000000u, "accepted (0x%08X)", acc);
    CHECK(CALL(0xFC6FC07B, cli, 0, 1, 0, 0, 0, 0, 0) == 0, "and connected");
    CHECK(g_nout == nout, "without touching the link");

    if (failures) { printf("test_adhoc: %d failed\n", failures); return 1; }
    printf("test_adhoc: all passed\n");
    return 0;
}
