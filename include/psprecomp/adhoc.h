/* psprecomp -- ad hoc play over a host-supplied link (src/hle/adhoc.c).
 *
 * A game's ad hoc calls (sceNetAdhoc PTP streams, sceNetAdhocctl,
 * sceNetAdhocMatching, sceNetAdhocDiscover) are answered by the runtime and
 * carried as messages between players over one link the host provides: how
 * the players find each other and what the link runs on (one TCP connection
 * per player, a relay, ...) is the host's. The runtime only needs to send a
 * message to a player (or everyone), receive the next one addressed to this
 * player, and know who is in the session.
 *
 * Players are named by a 6-byte address the host hands out (the game sees
 * it as the console's MAC); FF:FF:FF:FF:FF:FF is everyone. */
#ifndef PSPRECOMP_ADHOC_H
#define PSPRECOMP_ADHOC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t mac[6];
    char    nickname[128];
} psp_adhoc_peer;

/* The link's state, as begin() / poll it: */
enum {
    PSP_ADHOC_LINK_IDLE = 0,        /* not in a session */
    PSP_ADHOC_LINK_ASKING,          /* asking the player / connecting */
    PSP_ADHOC_LINK_UP,              /* in a session (as host: listening, alone or not) */
    PSP_ADHOC_LINK_FAILED           /* cancelled or could not connect */
};

/* What begin() is for: the game said which (its matching mode), or not. */
enum {
    PSP_ADHOC_ROLE_ASK = 0,         /* ask the player: host or join */
    PSP_ADHOC_ROLE_HOST,            /* host: no question */
    PSP_ADHOC_ROLE_JOIN             /* join: ask only the host's address */
};

typedef struct {
    /* Start a session in a role (PSP_ADHOC_ROLE_*), asking the player what
     * it needs, then connect. Returns at once; state() follows it. */
    void (*begin)(int role);
    int  (*state)(void);
    /* Leave the session. */
    void (*end)(void);
    /* This player's address and nickname. */
    void (*self)(uint8_t mac[6], char nickname[128]);
    /* The other players now in the session; returns how many (<= max). */
    int  (*peers)(psp_adhoc_peer *out, int max);
    /* Send one message to `to` (or everyone). 0 on success. */
    int  (*send)(const uint8_t to[6], const uint8_t *data, uint32_t len);
    /* The next message for this player, if any: its length (0: none), the
     * sender in `from`. A message longer than cap is dropped (-1). */
    int  (*recv)(uint8_t from[6], uint8_t *buf, uint32_t cap);
} psp_adhoc_link;

/* The link to use (NULL: ad hoc is unavailable, every session fails). */
void psp_adhoc_set_link(const psp_adhoc_link *link);

/* Called on the host when a player joins after the start (the room this
 * layer keeps open once the game's matching stops; joined 1, with the data
 * its JOIN carried) and when a player leaves the session (joined 0, no
 * data): the game-specific part, adding or removing the player where the
 * game keeps its party. */
void psp_adhoc_set_late_member(void (*fn)(const uint8_t mac[6], int joined, const uint8_t *join, uint32_t joinlen));

/* Asked when the game, as a matching client, picks a host to join
 * (sceNetAdhocMatchingSelectTarget), and again each poll while it answers 0:
 * 1 = send the JOIN, 0 = hold it (the host is asking the player something,
 * e.g. a room password), -1 = do not join (the game gets the host's REJECT).
 * NULL: always 1. */
void psp_adhoc_set_join_gate(int (*gate)(const uint8_t host[6]));

#ifdef __cplusplus
}
#endif

#endif
