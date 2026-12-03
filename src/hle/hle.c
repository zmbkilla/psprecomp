/* psprecomp — HLE dispatch. See include/psprecomp/hle.h. */

#include "psprecomp/hle.h"
#include "psprecomp/dispatch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HLE_MAX 512

static psp_hle_entry g_entry[HLE_MAX];
static psp_hle_fn    g_fn[HLE_MAX];
static int           g_count;

void psp_hle_register(uint32_t nid, const char *lib, const char *name, psp_hle_fn fn) {
    /* Re-registering replaces, so a game repo can override one function
     * without forking the table. */
    for (int i = 0; i < g_count; i++) {
        if (g_entry[i].nid == nid) { g_fn[i] = fn; g_entry[i].name = name; return; }
    }
    if (g_count >= HLE_MAX) return;
    g_entry[g_count].nid = nid;
    g_entry[g_count].lib = lib;
    g_entry[g_count].name = name;
    g_fn[g_count] = fn;
    g_count++;
}

/* Register a NID whose name is genuinely unknown.
 *
 * Every named entry is verified against SHA-1 of its own name, which is what
 * makes the table self-checking -- and which correctly refuses a made-up name.
 * But a firmware entry point can be *observed* without being *identified*: the
 * game calls it, the NID is exact, and no plausible name hashes to it.
 *
 * The wrong response is to invent a name so the entry can be registered. That
 * produces a table which runs, looks right, and lies about what it implements.
 * The right response is to make "unidentified" representable: registered and
 * callable, marked as unnamed, and skipped by the NID check by construction
 * rather than by exception. */
void psp_hle_register_unnamed(uint32_t nid, const char *lib, psp_hle_fn fn) {
    psp_hle_register(nid, lib, NULL, fn);
}

/* Swap the handler of a registered NID; the one it had comes back (NULL, and
 * nothing changes, when the NID is not registered). */
psp_hle_fn psp_hle_replace(uint32_t nid, psp_hle_fn fn) {
    for (int i = 0; i < g_count; i++)
        if (g_entry[i].nid == nid) { psp_hle_fn old = g_fn[i]; g_fn[i] = fn; return old; }
    return NULL;
}

int psp_hle_is_named(int index) {
    return index >= 0 && index < g_count && g_entry[index].name != NULL;
}

const char *psp_hle_name(uint32_t nid) {
    for (int i = 0; i < g_count; i++)
        if (g_entry[i].nid == nid) return g_entry[i].name;
    return NULL;
}

int psp_hle_count(void) { return g_count; }

const psp_hle_entry *psp_hle_entries(int *count) {
    if (count) *count = g_count;
    return g_entry;
}

/* A short history of firmware calls that returned zero.
 *
 * Zero is the value a game most often treats as an address, so a stubbed or
 * failing call returning it tends to surface far away as a wild pointer --
 * typically a table walk starting near address 0. When that happens the useful
 * question is "which call handed the game a null?", and by then the call is
 * long gone. Keeping the last few makes the answer immediate instead of
 * requiring a second run with different instrumentation. */
#define ZERO_HISTORY 16
static struct { uint32_t nid; const char *name; } g_zero[ZERO_HISTORY];
static int g_zero_n;

static void note_zero(uint32_t nid, const char *name) {
    g_zero[g_zero_n % ZERO_HISTORY].nid = nid;
    g_zero[g_zero_n % ZERO_HISTORY].name = name;
    g_zero_n++;
}

void psp_hle_dump_recent(FILE *out) {
    if (!g_zero_n) {
        fprintf(out, "  (no firmware call returned zero)\n");
        return;
    }
    int n = g_zero_n < ZERO_HISTORY ? g_zero_n : ZERO_HISTORY;
    /* Read this list with care: SCE_KERNEL_ERROR_OK is also zero, so a
     * successful call that returns nothing appears here exactly like a
     * handle-returning call that failed. The entries worth suspecting are the
     * ones whose name implies an address or an id -- GetBlockHeadAddr,
     * GetModuleId, the Create/Alloc family. The rest are noise.
     *
     * That ambiguity is a limitation of this instrument, not of the runtime:
     * distinguishing the two needs per-function knowledge of what the return
     * value means, which the table does not currently carry. */
    fprintf(out, "  last %d firmware calls that returned zero, newest first\n"
                 "  (note: success is also zero -- see the comment in hle.c):\n", n);
    for (int i = 1; i <= n; i++) {
        int k = (g_zero_n - i) % ZERO_HISTORY;
        fprintf(out, "    0x%08X  %s\n", g_zero[k].nid,
                g_zero[k].name ? g_zero[k].name : "(unimplemented)");
    }
}

/* Unimplemented NIDs, counted. A game polling an unimplemented call every
 * frame would otherwise bury every other message; the first few calls of
 * each are reported as they happen and the totals at exit. */
#define UNIMPL_MAX 256
static struct { uint32_t nid; uint64_t count; } g_unimpl[UNIMPL_MAX];
static int g_unimpl_n;

static void note_unimplemented(uint32_t nid) {
    int i;
    for (i = 0; i < g_unimpl_n; i++) if (g_unimpl[i].nid == nid) break;
    if (i == g_unimpl_n) {
        if (g_unimpl_n == UNIMPL_MAX) return;
        g_unimpl[i].nid = nid;
        g_unimpl[i].count = 0;
        g_unimpl_n++;
    }
    if (++g_unimpl[i].count <= 3)
        fprintf(stderr, "psprecomp: unimplemented firmware call 0x%08X%s\n", nid,
                g_unimpl[i].count == 3 ? " (further calls counted, not shown)" : "");
}

void psp_hle_dump_unimplemented(FILE *out) {
    if (!g_unimpl_n) { fprintf(out, "  (no unimplemented firmware calls)\n"); return; }
    fprintf(out, "  unimplemented firmware calls (NID, times called):\n");
    for (int i = 0; i < g_unimpl_n; i++)
        fprintf(out, "    0x%08X  x%llu\n", g_unimpl[i].nid, (unsigned long long)g_unimpl[i].count);
}

/* Calls per registered function: what a game's main loop is actually doing
 * is the first question when it runs but does not progress. */
static uint64_t g_calls[HLE_MAX];

void psp_hle_dump_calls(FILE *out, int top) {
    int idx[HLE_MAX], n = 0;
    for (int i = 0; i < g_count; i++) if (g_calls[i]) idx[n++] = i;
    for (int i = 1; i < n; i++) {
        int k = idx[i], j = i - 1;
        while (j >= 0 && g_calls[idx[j]] < g_calls[k]) { idx[j + 1] = idx[j]; j--; }
        idx[j + 1] = k;
    }
    fprintf(out, "  firmware calls (most frequent first):\n");
    for (int i = 0; i < n && i < top; i++)
        fprintf(out, "    %-36s x%llu\n", g_entry[idx[i]].name ? g_entry[idx[i]].name : "(unnamed)",
                (unsigned long long)g_calls[idx[i]]);
}

/* A short trace of every firmware call (name, arguments, answer) to stderr,
 * for ms after psp_hle_trace_for: what a game asked just before it gave up. */
static uint64_t g_trace_until;
static const char *g_trace_prefix;
void psp_hle_trace_for(uint32_t ms) {
    g_trace_until = psp_sched_now_us() + (uint64_t)ms * 1000;
    g_trace_prefix = NULL;
    fprintf(stderr, "hle: tracing every firmware call for %u ms\n", ms);
}

void psp_hle_trace_lib_for(const char *lib_prefix, uint32_t ms) {
    g_trace_until = psp_sched_now_us() + (uint64_t)ms * 1000;
    g_trace_prefix = lib_prefix;
    fprintf(stderr, "hle: tracing %s* calls for %u ms\n", lib_prefix, ms);
}

static void trace(uint32_t nid, const char *lib, const char *name, const uint32_t a[4]) {
    if (g_trace_prefix) {
        if (!lib || strncmp(lib, g_trace_prefix, strlen(g_trace_prefix))) return;
        static struct { uint32_t nid, a0, ret; } last[64];
        const int k = (int)((nid + a[0] * 7u) % 64);
        const uint32_t ret = psp_cpu.r[PSP_REG_V0];
        if (last[k].nid == nid && last[k].a0 == a[0] && last[k].ret == ret) return;
        last[k].nid = nid; last[k].a0 = a[0]; last[k].ret = ret;
    }
    fprintf(stderr, "hle: %s %s (0x%08X)(%08X, %08X, %08X, %08X) -> %08X  [game: %08X]\n", lib ? lib : "?",
            name ? name : "-", nid, a[0], a[1], a[2], a[3], psp_cpu.r[PSP_REG_V0], psp_cpu.r[PSP_REG_RA] - 8);
}

void psp_hle_call(uint32_t nid) {
    const int tr = g_trace_until && psp_sched_now_us() < g_trace_until;
    const uint32_t a[4] = { psp_cpu.r[PSP_REG_A0], psp_cpu.r[PSP_REG_A0 + 1], psp_cpu.r[PSP_REG_A0 + 2], psp_cpu.r[PSP_REG_A0 + 3] };
    for (int i = 0; i < g_count; i++) {
        if (g_entry[i].nid == nid) {
            g_calls[i]++;
            g_fn[i]();
            if (tr) trace(nid, g_entry[i].lib, g_entry[i].name, a);
            if (psp_cpu.r[PSP_REG_V0] == 0) note_zero(nid, g_entry[i].name);
            /* Firmware calls are where a higher-priority thread made ready by
             * this call (or by an event that fell due) takes over. */
            psp_sched_after_hle();
            return;
        }
    }
    note_zero(nid, NULL);

    /* Unimplemented. Naming the function is the whole point — bringing a game
     * up is largely the process of watching this message stop appearing, and
     * "0x237DBD4F" is far less use than "sceKernelAllocPartitionMemory".
     *
     * Returning 0 rather than aborting is deliberate: many firmware calls are
     * advisory (version reporting, profiling hooks) and a game will run past
     * them happily. One that genuinely needed the result will fail visibly
     * soon after, with this line already in the log. */
    note_unimplemented(nid);
    psp_ret(0);
    if (tr) trace(nid, NULL, "(unimplemented)", a);
    psp_sched_after_hle();
}

const char *psp_str(uint32_t addr, char *dst, size_t cap) {
    size_t n = 0;
    if (cap == 0) return dst;
    while (n + 1 < cap) {
        uint8_t c = psp_read8(addr + (uint32_t)n);
        if (!c) break;
        dst[n++] = (char)c;
    }
    dst[n] = '\0';
    return dst;
}

static void miss_context(void) { psp_trace_dump(); psp_hle_dump_recent(stderr); }

void psp_hle_init(void) {
    psp_set_miss_context(miss_context);
    psp_sysmem_init();
    psp_sysmem_register();
    psp_threadman_init();
    psp_threadman_register();
    psp_display_init();
    psp_display_register();
    psp_ge_init();
    psp_ge_register();
    psp_sas_init();
    psp_sas_register();
    psp_io_init();
    psp_io_register();
    psp_misc_init();
    psp_misc_register();
    psp_system_init();
    psp_system_register();
    psp_font_init();
    psp_font_register();
    psp_utility_init();
    psp_utility_register();
    psp_atrac_init();
    psp_atrac_register();
    psp_mpeg_init();
    psp_mpeg_register();
    psp_modules_init();
    psp_modules_register();
    psp_offline_register();
    psp_adhoc_register();              /* after offline.c: its answers win */
}
