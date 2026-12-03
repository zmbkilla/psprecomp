/* psprecomp — the network, PSN and NP matching: not available; ad hoc calls
 * PSP2i never makes (PDP, scan, create / join) likewise. Ad hoc play itself is
 * adhoc.c.
 *
 * This toolkit carries no network, PSN, matching or ad hoc implementation. A
 * game still imports those libraries, and an unanswered import returns 0
 * (which a game takes for success and then waits on), so each one is
 * answered here the way a PSP without those services answers: starting and
 * stopping a library succeeds, every request fails with
 * SCE_KERNEL_ERROR_ERROR (pspsdk pspkerror.h).
 *
 * The WLAN switch reads on (sceWlanGetSwitchState: "0 if off, 1 if on",
 * pspsdk pspwlan.h): PSP2i checks it before "open website", which needs no
 * network here (the host shows the page; misc.c LoadExec). Anything that
 * goes on to connect opens the network dialog (sceUtilityNetconf*), which
 * adhoc.c answers: the ad hoc action connects through the ad hoc link, any
 * other ends with an error, so the game is never left waiting.
 *
 * The NIDs are the ones games import (PSP2i's import table); a name is given
 * only where pspsdk's library stubs carry it, else NULL. */

#include "psprecomp/hle.h"

#include <stdio.h>

#define SCE_KERNEL_ERROR_ERROR 0x80020001u

static void ok(void)   { psp_ret(0); }
static void fail(void) { psp_ret(SCE_KERNEL_ERROR_ERROR); }

/* name: the firmware name where pspsdk has it, else NULL. */
static const struct { uint32_t nid; const char *lib, *name; int succeeds; } STUBS[] = {
    /* NP, NP auth, NP service, NP commerce 2, the PSN dialog */
    { 0x857B47D3, "sceNp", NULL, 1 }, { 0x37E1E274, "sceNp", NULL, 1 },
    { 0x633B5F71, "sceNp", NULL, 0 }, { 0xBB069A87, "sceNp", NULL, 0 }, { 0x1D60AE4B, "sceNp", NULL, 0 },
    { 0x0F8F5821, "sceNpService", NULL, 1 }, { 0x00ACFAC3, "sceNpService", NULL, 1 },
    { 0x0E9956E3, "sceNpCommerce2", NULL, 1 }, { 0xA5A34EA4, "sceNpCommerce2", NULL, 1 },
    { 0xA1DE86F8, "sceNpAuth", NULL, 1 }, { 0x4EC1F667, "sceNpAuth", NULL, 1 },
    { 0xCD86A656, "sceNpAuth", NULL, 0 }, { 0x3F1C1F70, "sceNpAuth", NULL, 0 },
    { 0xD99455DD, "sceNpAuth", NULL, 0 }, { 0x72BB0467, "sceNpAuth", NULL, 0 },
    { 0xA7BB7C67, "sceUtility", NULL, 0 },
    { 0x094198B8, "sceUtility", NULL, 0 },
    { 0x0940A1B9, "sceUtility", NULL, 0 },
    { 0xC130D441, "sceUtility", NULL, 0 },
    /* NP matching 2 */
    { 0x2E61F6E1, "sceNpMatching2", NULL, 1 }, { 0x8BF37D8C, "sceNpMatching2", NULL, 1 },
    { 0x5030CC53, "sceNpMatching2", NULL, 0 }, { 0x3DE70241, "sceNpMatching2", NULL, 0 },
    { 0x190FF903, "sceNpMatching2", NULL, 0 }, { 0x2B3892FC, "sceNpMatching2", NULL, 0 },
    { 0xF47342FC, "sceNpMatching2", NULL, 0 }, { 0x4EE3A8EC, "sceNpMatching2", NULL, 0 },
    { 0xA53E7C69, "sceNpMatching2", NULL, 0 }, { 0xA3C298D1, "sceNpMatching2", NULL, 0 },
    { 0x6D6D0C75, "sceNpMatching2", NULL, 0 }, { 0xFADBA9DB, "sceNpMatching2", NULL, 0 },
    { 0xAAD0946A, "sceNpMatching2", NULL, 0 }, { 0x7BBFC427, "sceNpMatching2", NULL, 0 },
    { 0xC870535A, "sceNpMatching2", NULL, 0 }, { 0x81C13E6D, "sceNpMatching2", NULL, 0 },
    { 0x12C5A111, "sceNpMatching2", NULL, 0 }, { 0xD7D4AEB2, "sceNpMatching2", NULL, 0 },
    { 0xE6C93DBD, "sceNpMatching2", NULL, 0 }, { 0xF940D9AD, "sceNpMatching2", NULL, 0 },
    { 0x97529ECC, "sceNpMatching2", NULL, 0 }, { 0xC8FC5D41, "sceNpMatching2", NULL, 0 },
    /* ad hoc */
    { 0x6F92741B, "sceNetAdhoc", "sceNetAdhocPdpCreate", 0 }, { 0xABED3790, "sceNetAdhoc", "sceNetAdhocPdpSend", 0 },
    { 0xDFE53E03, "sceNetAdhoc", "sceNetAdhocPdpRecv", 0 }, { 0x7F27BB5E, "sceNetAdhoc", "sceNetAdhocPdpDelete", 0 },
    { 0xC7C1FC57, "sceNetAdhoc", "sceNetAdhocGetPdpStat", 0 }, 
    
    
    
    { 0x0AD043ED, "sceNetAdhocctl", "sceNetAdhocctlConnect", 0 },
    { 0xEC0635C1, "sceNetAdhocctl", "sceNetAdhocctlCreate", 0 }, { 0x5E7F79C9, "sceNetAdhocctl", "sceNetAdhocctlJoin", 0 },
    { 0x08FFF7A0, "sceNetAdhocctl", "sceNetAdhocctlScan", 0 }, { 0x75ECD386, "sceNetAdhocctl", "sceNetAdhocctlGetState", 0 },
    { 0xDED9D28E, "sceNetAdhocctl", "sceNetAdhocctlGetParameter", 0 }, { 0x362CBE8F, "sceNetAdhocctl", "sceNetAdhocctlGetAdhocId", 0 },
    { 0x81AEE1BE, "sceNetAdhocctl", "sceNetAdhocctlGetScanInfo", 0 }, 
    { 0x8916C003, "sceNetAdhocctl", "sceNetAdhocctlGetNameByAddr", 0 },
    
    
    { 0xA423A21B, "sceNetAdhocDiscover", NULL, 0 },
    
    
    
    { 0xEA3C6108, "sceNetAdhocMatching", "sceNetAdhocMatchingCancelTarget", 0 },
    { 0xB5D96C2A, "sceNetAdhocMatching", "sceNetAdhocMatchingGetHelloOpt", 0 },
    
    /* the WLAN driver and the power check games make before using it */
    /* sceNet core, Inet (addresses and sockets), Apctl, Resolver, UPnP */
    { 0x39AF39A6, "sceNet", "sceNetInit", 1 }, { 0x281928A9, "sceNet", "sceNetTerm", 1 },
    { 0x50647530, "sceNet", "sceNetFreeThreadinfo", 1 },
    { 0x89360950, "sceNet", "sceNetEtherNtostr", 0 }, { 0xD27961C9, "sceNet", "sceNetEtherStrton", 0 },
    { 0x17943399, "sceNetInet", "sceNetInetInit", 1 }, { 0xA9ED66B9, "sceNetInet", "sceNetInetTerm", 1 },
    { 0xB75D5B0A, "sceNetInet", "sceNetInetInetAddr", 0 }, { 0xD0792666, "sceNetInet", "sceNetInetInetNtop", 0 },
    { 0x8B7B220F, "sceNetInet", "sceNetInetSocket", 0 }, { 0x1A33F9AE, "sceNetInet", "sceNetInetBind", 0 },
    { 0xD10A1A7A, "sceNetInet", "sceNetInetListen", 0 }, { 0xDB094E1B, "sceNetInet", "sceNetInetAccept", 0 },
    { 0x410B34AA, "sceNetInet", "sceNetInetConnect", 0 }, { 0x7AA671BC, "sceNetInet", "sceNetInetSend", 0 },
    { 0x05038FC7, "sceNetInet", "sceNetInetSendto", 0 }, { 0xCDA85C99, "sceNetInet", "sceNetInetRecv", 0 },
    { 0xC91142E4, "sceNetInet", "sceNetInetRecvfrom", 0 }, { 0x8D7284EA, "sceNetInet", "sceNetInetClose", 0 },
    { 0x2FE71FE7, "sceNetInet", "sceNetInetSetsockopt", 0 }, { 0x4A114C7C, "sceNetInet", "sceNetInetGetsockopt", 0 },
    { 0x4CFE4E56, "sceNetInet", "sceNetInetShutdown", 0 }, { 0x5BE8D595, "sceNetInet", "sceNetInetSelect", 0 },
    { 0x80A21ABD, "sceNetInet", "sceNetInetSocketAbort", 0 }, { 0xFBABE411, "sceNetInet", "sceNetInetGetErrno", 0 },
    { 0x8CA3A97E, "sceNetInet", NULL, 0 },
    { 0xE2F91F9B, "sceNetApctl", "sceNetApctlInit", 1 }, { 0xB3EDD0EC, "sceNetApctl", "sceNetApctlTerm", 1 },
    /* sceNetApctlAddHandler / DelHandler / Disconnect: adhoc.c (the handler is told "disconnected") */
    { 0x2BEFDF23, "sceNetApctl", "sceNetApctlGetInfo", 0 },
    { 0xF3370E61, "sceNetResolver", "sceNetResolverInit", 1 }, { 0x6138194A, "sceNetResolver", "sceNetResolverTerm", 1 },
    { 0x244172AF, "sceNetResolver", "sceNetResolverCreate", 0 }, { 0x94523E09, "sceNetResolver", "sceNetResolverDelete", 0 },
    { 0x224C5F44, "sceNetResolver", "sceNetResolverStartNtoA", 0 },
    { 0xE24220B5, "sceNetUpnp", NULL, 1 }, { 0x3432B2E5, "sceNetUpnp", NULL, 1 },
    { 0x3E32ED9E, "sceNetUpnp", NULL, 1 }, { 0x540491EF, "sceNetUpnp", NULL, 1 },
    { 0x27045362, "sceNetUpnp", NULL, 0 },
    /* HTTP and SSL */
    { 0xAB1ABE07, "sceHttp", "sceHttpInit", 1 }, { 0xD1C8945E, "sceHttp", "sceHttpEnd", 1 },
    { 0xE4D21302, "sceHttp", "sceHttpsInit", 1 }, { 0xF9D8EB63, "sceHttp", "sceHttpsEnd", 1 },
    { 0xBAC31BF1, "sceHttp", "sceHttpsEnableOption", 1 }, { 0xB3FAF831, "sceHttp", "sceHttpsDisableOption", 1 },
    { 0x9B1F1F36, "sceHttp", "sceHttpCreateTemplate", 0 }, { 0x47940436, "sceHttp", "sceHttpSetResolveTimeOut", 0 },
    { 0x03D9526F, "sceHttp", "sceHttpSetResolveRetry", 0 }, { 0x8ACD1F73, "sceHttp", "sceHttpSetConnectTimeOut", 0 },
    { 0x9988172D, "sceHttp", "sceHttpSetSendTimeOut", 0 }, { 0x1F0FC3E3, "sceHttp", "sceHttpSetRecvTimeOut", 0 },
    { 0xAE948FEE, "sceHttp", "sceHttpDisableAuth", 0 }, { 0x0B12ABFB, "sceHttp", "sceHttpDisableCookie", 0 },
    { 0x0809C831, "sceHttp", "sceHttpEnableRedirect", 0 }, { 0x8EEFD953, "sceHttp", "sceHttpCreateConnection", 0 },
    { 0x47347B50, "sceHttp", "sceHttpCreateRequest", 0 }, { 0xA5512E01, "sceHttp", "sceHttpDeleteRequest", 0 },
    { 0x5152773B, "sceHttp", "sceHttpDeleteConnection", 0 }, { 0xBB70706F, "sceHttp", "sceHttpSendRequest", 0 },
    { 0x4CC7D78F, "sceHttp", "sceHttpGetStatusCode", 0 }, { 0x0282A3BD, "sceHttp", "sceHttpGetContentLength", 0 },
    { 0xEDEEB999, "sceHttp", "sceHttpReadData", 0 },
    { 0x957ECBE2, "sceSsl", "sceSslInit", 1 }, { 0x191CDEFF, "sceSsl", "sceSslEnd", 1 },
};

/* sceWlanGetSwitchState: on (the website needs it; see the top of this file). */
static void wlan_switch(void) { psp_ret(1); }

/* scePower 0xA85880D0, the check a game makes before using the WLAN: 1 = it
 * may (PSP2i's 0x08B8AE2C counts only exactly 1 as allowed; 0, answered
 * before, made its ad hoc menu fail at once). */
static void wlan_power_ok(void) { psp_ret(1); }

void psp_offline_register(void) {
    for (size_t i = 0; i < sizeof STUBS / sizeof STUBS[0]; i++)
        psp_hle_register(STUBS[i].nid, STUBS[i].lib, STUBS[i].name, STUBS[i].succeeds ? ok : fail);
    psp_hle_register(0xD7763699, "sceWlanDrv", "sceWlanGetSwitchState", wlan_switch);
    psp_hle_register(0xA85880D0, "scePower", NULL, wlan_power_ok);
}
