/* psprecomp -- sceMpeg: PSP movies (PSMF) for the game's own player.
 *
 * Sources.
 * - The calls, their arguments, SceMpegRingbuffer (packets +0, data +20,
 *   callback +24 and its argument +28, the handle +40), SceMpegAu (PTS and
 *   DTS as MSB / LSB pairs, ES buffer, size), SceMpegAvcMode and the pixel
 *   formats (0 5650, 1 5551, 2 4444, 3 8888): pspsdk src/mpeg/pspmpeg.h (BSD).
 * - Error codes: uOFW include/video/lib_mpeg.h (MIT). PSP2i itself treats
 *   0x80618001 (NOT_COMPLETED) as "no unit yet, try again".
 * - The stream: an ISO/IEC 13818-1 program stream of 2048-byte packs; a PES
 *   packet's PTS belongs to the first access unit that starts in it, and a
 *   missing DTS equals the PTS. H.264 (ISO/IEC 14496-10) access units start
 *   with an access unit delimiter (NAL type 9).
 * - PSMF details, from the game's 40 movies (port/testwork/psmf_check.py):
 *   "PSMF" header with the stream's offset at +8 and size at +12 (big-endian);
 *   every picture starts with a delimiter; untimed pictures follow at 3003
 *   ticks (29.97 fps); audio is private stream 1 (0xBD) whose payload starts
 *   with 4 bytes (the first is the sub-stream), then ATRAC3plus frames, each
 *   behind an 8-byte header 0F D0 xx yy 00 00 00 00 with the frame's size
 *   (yy & 0x3FF) * 8 + 8 and its channel code in bits 10-12 (2 = stereo).
 * - The calls pspsdk does not describe (sceMpegAvc*YCbCr*, AvcCsc, AvcDecode
 *   Flush, the user data calls; names in THIRD_PARTY.md) follow what PSP2i's
 *   player does with them (0x08DA5C04-0x08DA8200): it sizes, initialises and
 *   hands back its own YCbCr buffers, reads the picture's width and height
 *   at +8 / +12 of the AvcDecodeDetail block and passes them to AvcCsc as
 *   the range { x, y, w, h }, drains with AvcDecodeStopYCbCr until it
 *   returns 0, and takes a ring with every packet free as the movie's end.
 * - Own choices: the memory sizes, the YCbCr buffer layout (a 16-byte header
 *   with width and height, then the Y, Cb, Cr planes), opaque alpha (the
 *   game puts the pictures straight into the displayed frame buffer), and
 *   that no decoding time is emulated.
 *
 * The video decoding is the host's (psp_video_codec, hle.h); the audio uses
 * the ATRAC codec (psp_atrac_get_codec). Without them, pictures are black
 * and the sound silent, with the movie's timing kept. */

#include "psprecomp/hle.h"
#include "psprecomp/mem.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MPEG_ERR_NOT_COMPLETED  0x80618001u
#define MPEG_ERR_INVALID_VALUE  0x806101FEu
#define MPEG_ERR_OUT_OF_MEMORY  0x80610022u

#define PACK          2048
#define MPEG_MEM      0x1000            /* sceMpegQueryMemSize (own choice) */
#define STREAM_SLOTS  8                 /* handles at +0x200 of the block */
#define ESBUF_SLOTS   4                 /* handles at +0x400 */
#define VIDEO_STEP    3003              /* 90 kHz ticks per picture */
#define AUDIO_FRAME   2048              /* ATRAC3plus samples per frame */
#define YCC_HEADER    16
#define YCC_MAX       768               /* largest picture side taken (own limit) */

enum { ST_AVC = 0, ST_ATRAC = 1, ST_PCM = 2, ST_DATA = 3 };

typedef struct { uint32_t off, size; int64_t pts, dts; uint64_t seq; } unit;

typedef struct {
    uint8_t *b;
    uint32_t len, cap, base;           /* bytes [base, len) are not yet consumed */
    unit    *u;
    int      n, cap_u, head;           /* units found; next to hand out */
    /* the PTS of the PES packet being read: for a unit starting in [from, to) */
    int64_t  pend_pts, pend_dts;
    uint32_t pend_from, pend_to;
    int      pend;
    uint32_t scan;                     /* search position */
    int64_t  last_pts, last_dts;
    uint64_t since;                    /* units since the last timed one */
    /* packets: the one being added (its bytes from pkt_from), the one before,
     * and the one holding the start of an unfinished audio frame */
    uint64_t seq, prev_seq, part_seq;
    uint32_t pkt_from;
} es_queue;

typedef struct {
    int      used;
    uint32_t data;                     /* the handle: points to "LIBMPEG" */
    uint32_t ring;
    int      pixfmt;
    uint32_t stream_size;              /* from the header (QueryStreamOffset) */
    uint64_t bytes_in;
    int      eof;
    int      reg[STREAM_SLOTS];        /* registered: type + 1 (0 = free) */
    int      esbuf[ESBUF_SLOTS];
    es_queue video, audio;
    unit     cur_video, cur_audio;     /* last handed out by Get*Au */
    uint8_t *cur_video_b, *cur_audio_b;
    uint32_t cur_video_cap, cur_audio_cap;
    int      have_video, have_audio;
    void    *vdec, *adec;
    int      vdec_dead, adec_block, adec_ch;
    uint32_t pictures;
    int      pic_w, pic_h;
} mpeg_ctx;

typedef struct {
    int      used;
    uint32_t addr, packets, data, cb, cb_arg;
    uint64_t seq;                      /* packets put so far */
    mpeg_ctx *mpeg;
} ring_ctx;

static mpeg_ctx g_mpeg[2];
static ring_ctx g_ring[4];
static const psp_video_codec *g_vcodec;

void psp_mpeg_set_video_codec(const psp_video_codec *codec) { g_vcodec = codec; }

static void mlog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("mpeg: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static int64_t pes_ts(const uint8_t *p) {
    return (int64_t)((p[0] >> 1) & 7) << 30 | (int64_t)p[1] << 22 | (int64_t)(p[2] >> 1) << 15 |
           (int64_t)p[3] << 7 | p[4] >> 1;
}

/* ---- element stream queues ----------------------------------------------------- */

static void q_free(es_queue *q) { free(q->b); free(q->u); memset(q, 0, sizeof *q); }

static void q_clear(es_queue *q) {
    q->len = q->base = q->scan = 0;
    q->n = q->head = 0;
    q->pend = 0;
    q->since = 0;
    q->last_pts = q->last_dts = -1;
    q->seq = q->prev_seq = q->part_seq = 0;
    q->pkt_from = 0;
}

/* Drop what has been consumed, before a packet's bytes are added. */
static void q_trim(es_queue *q) {
    if (q->head == q->n && q->base == q->len) {                 /* all consumed: start over */
        q->len = q->base = q->scan = 0;
        q->n = q->head = 0;
        q->pend = 0;
        return;
    }
    if (q->base < (1u << 20)) return;
    uint32_t cut = q->base;
    if (q->head < q->n && q->u[q->head].off < cut) cut = q->u[q->head].off;
    memmove(q->b, q->b + cut, q->len - cut);
    q->len -= cut; q->base -= cut; q->scan = q->scan > cut ? q->scan - cut : 0;
    q->pend = 0;
    memmove(q->u, q->u + q->head, (size_t)(q->n - q->head) * sizeof *q->u);
    q->n -= q->head; q->head = 0;
    for (int i = 0; i < q->n; i++) q->u[i].off -= cut;
}

static void q_append(es_queue *q, const uint8_t *p, uint32_t n) {
    if (q->len + n > q->cap) {
        uint32_t c = q->cap ? q->cap : 1u << 16;
        while (c < q->len + n) c *= 2;
        q->b = realloc(q->b, c);
        q->cap = c;
    }
    memcpy(q->b + q->len, p, n);
    q->len += n;
}

/* A unit starting at `off`; it holds the packet its first byte came in. */
static unit *q_add_unit(es_queue *q, uint32_t off) {
    if (q->n == q->cap_u) {
        q->cap_u = q->cap_u ? q->cap_u * 2 : 64;
        q->u = realloc(q->u, (size_t)q->cap_u * sizeof *q->u);
    }
    unit *u = &q->u[q->n++];
    memset(u, 0, sizeof *u);
    u->off = off;
    u->seq = off >= q->pkt_from ? q->seq : q->prev_seq;
    return u;
}

/* The PTS / DTS of a unit starting at `off`. */
static void q_stamp(es_queue *q, unit *u, int64_t step_num, int64_t step_den) {
    if (q->pend && u->off >= q->pend_from && u->off < q->pend_to) {
        u->pts = q->pend_pts;
        u->dts = q->pend_dts >= 0 ? q->pend_dts : q->pend_pts;
        q->pend = 0;
        q->since = 0;
        q->last_pts = u->pts;
        q->last_dts = u->dts;
        return;
    }
    q->since++;
    const int64_t add = (int64_t)q->since * step_num / step_den;
    u->pts = q->last_pts >= 0 ? q->last_pts + add : 0;
    u->dts = q->last_dts >= 0 ? q->last_dts + add : u->pts;
}

/* Video: a new unit at every access unit delimiter. */
static void video_scan(es_queue *q) {
    uint32_t i = q->scan;
    while (i + 4 <= q->len) {
        const uint8_t *p = q->b + i;
        if (p[0] == 0 && p[1] == 0 && p[2] == 1 && (p[3] & 0x1F) == 9) {
            const uint32_t at = i > q->base && q->b[i - 1] == 0 ? i - 1 : i;
            if (q->n > 0) q->u[q->n - 1].size = at - q->u[q->n - 1].off;
            unit *u = q_add_unit(q, at);
            q_stamp(q, u, VIDEO_STEP, 1);
            i += 4;
            continue;
        }
        i++;
    }
    q->scan = i;
}

/* Audio: 8-byte headers, each followed by its frame. */
static void audio_scan(es_queue *q) {
    for (;;) {
        const uint32_t at = q->scan;
        if (at + 8 > q->len) break;
        if (q->b[at] != 0x0F || q->b[at + 1] != 0xD0) {          /* lost: find the next header */
            uint32_t k = at + 1;
            while (k + 1 < q->len && !(q->b[k] == 0x0F && q->b[k + 1] == 0xD0)) k++;
            mlog("audio: no frame header at %u, skipped %u bytes", at, k - at);
            q->scan = k;
            q->base = k > q->base ? k : q->base;
            continue;
        }
        const uint32_t frame = ((uint32_t)(q->b[at + 2] << 8 | q->b[at + 3]) & 0x3FF) * 8 + 8;
        if (at + 8 + frame > q->len) break;
        unit *u = q_add_unit(q, at);
        if (at < q->pkt_from) u->seq = q->part_seq;
        u->size = 8 + frame;
        q_stamp(q, u, (int64_t)AUDIO_FRAME * 90000, 44100);
        q->scan = at + 8 + frame;
    }
    if (q->scan < q->len && q->scan >= q->pkt_from) q->part_seq = q->seq;
}

/* The units ready to hand out: all but an unfinished last one. */
static int q_ready(const es_queue *q, int is_video, int eof) {
    if (q->head >= q->n) return 0;
    if (is_video && q->head == q->n - 1 && !eof) return 0;
    return 1;
}

/* ---- the program stream ---------------------------------------------------------- */

static int registered(const mpeg_ctx *m, int type) {
    for (int i = 0; i < STREAM_SLOTS; i++) if (m->reg[i] == type + 1) return 1;
    return 0;
}

static void demux_pack(mpeg_ctx *m, const uint8_t *pk, uint64_t seq) {
    uint32_t p = 0;
    while (p + 6 <= PACK) {
        if (pk[p] != 0 || pk[p + 1] != 0 || pk[p + 2] != 1) return;
        const uint8_t id = pk[p + 3];
        if (id == 0xB9) return;                                  /* program end */
        if (id == 0xBA) { p += 14 + (pk[p + 13] & 7); continue; }
        uint32_t len = (uint32_t)pk[p + 4] << 8 | pk[p + 5];
        if (p + 6 + len > PACK) len = PACK - p - 6;
        const uint8_t *b = pk + p + 6;
        p += 6 + len;
        const int video = id == 0xE0, audio = id == 0xBD;
        if (!video && !audio) continue;                          /* 0xBB, 0xBE, 0xBF, others */
        if (len < 3 || len < 3u + b[2]) continue;
        const uint32_t hl = b[2];
        const int64_t pts = (b[1] & 0x80) && hl >= 5 ? pes_ts(b + 3) : -1;
        const int64_t dts = (b[1] & 0x40) && hl >= 10 ? pes_ts(b + 8) : -1;
        const uint8_t *pay = b + 3 + hl;
        uint32_t n = len - 3 - hl;
        es_queue *q;
        if (video) {
            if (!registered(m, ST_AVC)) continue;
            q = &m->video;
        } else {
            if (n < 4 || pay[0] != 0 || !registered(m, ST_ATRAC)) continue;  /* sub-stream 0 */
            pay += 4; n -= 4;
            q = &m->audio;
        }
        q_trim(q);
        if (q->seq != seq) { q->prev_seq = q->seq; q->seq = seq; }
        q->pkt_from = q->len;
        if (pts >= 0) {
            q->pend = 1; q->pend_pts = pts; q->pend_dts = dts;
            q->pend_from = q->len; q->pend_to = q->len + n;
        }
        q_append(q, pay, n);
        if (video) video_scan(q);
        else audio_scan(q);
    }
}

/* Packets the ring still holds: from the oldest one with data a registered
 * stream has not taken. */
static uint32_t ring_used(const ring_ctx *r) {
    const mpeg_ctx *m = r->mpeg;
    if (!m) return 0;
    uint64_t oldest = r->seq;
    const es_queue *qs[2] = { &m->video, &m->audio };
    for (int k = 0; k < 2; k++) {
        const es_queue *q = qs[k];
        if (q->head < q->n) { if (q->u[q->head].seq < oldest) oldest = q->u[q->head].seq; }
        else if (k == 1 && q->scan < q->len && !m->eof && q->part_seq < oldest) oldest = q->part_seq;
    }
    const uint64_t used = r->seq - oldest;
    return used > r->packets ? r->packets : (uint32_t)used;
}

/* ---- handles ---------------------------------------------------------------------- */

/* A handle is passed as the SceMpeg itself or as its address. */
static mpeg_ctx *find_mpeg(uint32_t h) {
    for (int k = 0; k < 2; k++) {
        const uint32_t v = k ? psp_read32(h) : h;
        for (int i = 0; i < 2; i++) if (g_mpeg[i].used && g_mpeg[i].data == v && v) return &g_mpeg[i];
        if (!psp_mem_ptr(h, 4)) break;
    }
    return NULL;
}

static ring_ctx *find_ring(uint32_t addr) {
    for (int i = 0; i < 4; i++) if (g_ring[i].used && g_ring[i].addr == addr) return &g_ring[i];
    return NULL;
}

static void close_codecs(mpeg_ctx *m) {
    if (m->vdec && g_vcodec) g_vcodec->close(m->vdec);
    const psp_atrac_codec *ac = psp_atrac_get_codec();
    if (m->adec && ac) ac->close(m->adec);
    m->vdec = m->adec = NULL;
    m->vdec_dead = 0;
}

static void flush_streams(mpeg_ctx *m) {
    q_clear(&m->video);
    q_clear(&m->audio);
    m->have_video = m->have_audio = 0;
    m->eof = 0;
    m->bytes_in = 0;
}

void psp_mpeg_reset(void) {
    for (int i = 0; i < 2; i++) {
        close_codecs(&g_mpeg[i]);
        q_free(&g_mpeg[i].video);
        q_free(&g_mpeg[i].audio);
        free(g_mpeg[i].cur_video_b);
        free(g_mpeg[i].cur_audio_b);
    }
    memset(g_mpeg, 0, sizeof g_mpeg);
    memset(g_ring, 0, sizeof g_ring);
}

void psp_mpeg_init(void) { psp_mpeg_reset(); }

static void write_au(uint32_t au, const unit *u) {
    psp_write32(au + 0, (uint32_t)((uint64_t)u->pts >> 32));
    psp_write32(au + 4, (uint32_t)u->pts);
    psp_write32(au + 8, (uint32_t)((uint64_t)u->dts >> 32));
    psp_write32(au + 12, (uint32_t)u->dts);
    psp_write32(au + 20, u->size);
}

/* Take the next unit of a queue into the current one. */
static int take_unit(mpeg_ctx *m, es_queue *q, int is_video, unit *cur, uint8_t **cb, uint32_t *cap) {
    if (!q_ready(q, is_video, m->eof)) return 0;
    unit *u = &q->u[q->head];
    if (is_video && q->head == q->n - 1) u->size = q->len - u->off;   /* the last, at the end */
    if (u->size > *cap) { *cap = u->size; *cb = realloc(*cb, *cap); }
    memcpy(*cb, q->b + u->off, u->size);
    *cur = *u;
    q->head++;
    q->base = u->off + u->size;
    return 1;
}

/* ---- the calls ------------------------------------------------------------------- */

static void hle_Init(void)   { psp_ret(0); }
static void hle_Finish(void) { psp_ret(0); }

static void hle_QueryMemSize(void) { psp_ret(MPEG_MEM); }

static void hle_RingbufferQueryMemSize(void) { psp_ret(psp_arg(0) * PACK); }

/* (ring, packets, data, size, callback, callback argument) */
static void hle_RingbufferConstruct(void) {
    const uint32_t ring = psp_arg(0), packets = psp_arg(1), data = psp_arg(2), size = psp_arg(3);
    if (!psp_mem_ptr(ring, 44) || size < packets * PACK || !packets) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    ring_ctx *r = find_ring(ring);
    for (int i = 0; !r && i < 4; i++) if (!g_ring[i].used) r = &g_ring[i];
    if (!r) { psp_ret(MPEG_ERR_OUT_OF_MEMORY); return; }
    memset(r, 0, sizeof *r);
    r->used = 1; r->addr = ring; r->packets = packets; r->data = data;
    r->cb = psp_arg(4); r->cb_arg = psp_arg(5);
    for (uint32_t o = 0; o < 44; o += 4) psp_write32(ring + o, 0);
    psp_write32(ring + 0, packets);
    psp_write32(ring + 20, data);
    psp_write32(ring + 24, r->cb);
    psp_write32(ring + 28, r->cb_arg);
    psp_ret(0);
}

static void hle_RingbufferDestruct(void) {
    ring_ctx *r = find_ring(psp_arg(0));
    if (r) { if (r->mpeg) r->mpeg->ring = 0; memset(r, 0, sizeof *r); }
    psp_ret(0);
}

static void hle_RingbufferAvailableSize(void) {
    ring_ctx *r = find_ring(psp_arg(0));
    if (!r) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    psp_ret(r->packets - ring_used(r));
}

/* (ring, packets wanted, packets free): the game's callback reads them in. */
static void hle_RingbufferPut(void) {
    ring_ctx *r = find_ring(psp_arg(0));
    if (!r) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    uint32_t want = psp_arg(1);
    const uint32_t room = r->packets - ring_used(r);
    if (want > room) want = room;
    if (!want || !r->cb) { psp_ret(0); return; }
    const int32_t got = (int32_t)psp_call_guest(r->cb, r->data, want, r->cb_arg);
    if (got <= 0) { psp_ret((uint32_t)got); return; }
    mpeg_ctx *m = r->mpeg;
    for (int32_t k = 0; k < got && (uint32_t)k < want; k++) {
        const uint8_t *pk = psp_mem_ptr(r->data + (uint32_t)k * PACK, PACK);
        if (m && pk && !m->eof) {
            demux_pack(m, pk, r->seq);
            m->bytes_in += PACK;
            if (m->stream_size && m->bytes_in >= m->stream_size) {
                m->eof = 1;
                mlog("the whole stream is in (%u bytes, %d pictures found)", m->stream_size, m->video.n);
            }
        }
        r->seq++;
    }
    psp_ret((uint32_t)got);
}

/* (*mpeg, data, size, ring, frame width, 0, 0) */
static void hle_Create(void) {
    const uint32_t hp = psp_arg(0), data = psp_arg(1), size = psp_arg(2), ring = psp_arg(3);
    if (size < MPEG_MEM || !psp_mem_ptr(data, MPEG_MEM)) { psp_ret(MPEG_ERR_OUT_OF_MEMORY); return; }
    mpeg_ctx *m = NULL;
    for (int i = 0; i < 2; i++) if (!g_mpeg[i].used) { m = &g_mpeg[i]; break; }
    if (!m) { psp_ret(MPEG_ERR_OUT_OF_MEMORY); return; }
    q_free(&m->video); q_free(&m->audio);
    free(m->cur_video_b); free(m->cur_audio_b);
    memset(m, 0, sizeof *m);
    m->used = 1;
    m->data = data;
    m->ring = ring;
    m->pixfmt = 3;
    flush_streams(m);
    for (uint32_t o = 0; o < MPEG_MEM; o += 4) psp_write32(data + o, 0);
    psp_mem_write_block(data, "LIBMPEG", 8);
    psp_write32(hp, data);
    ring_ctx *r = find_ring(ring);
    if (r) { r->mpeg = m; r->seq = 0; psp_write32(ring + 40, data); }
    psp_ret(0);
}

static void hle_Delete(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    close_codecs(m);
    for (int i = 0; i < 4; i++) if (g_ring[i].mpeg == m) g_ring[i].mpeg = NULL;
    m->used = 0;
    psp_ret(0);
}

/* (mpeg, header, *offset): also where this player learns the stream's size */
static void hle_QueryStreamOffset(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint8_t *h = psp_mem_ptr(psp_arg(1), 16);
    if (!m || !h || memcmp(h, "PSMF", 4)) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    m->stream_size = be32(h + 12);
    psp_write32(psp_arg(2), be32(h + 8));
    psp_ret(0);
}

/* (header, *size) */
static void hle_QueryStreamSize(void) {
    const uint8_t *h = psp_mem_ptr(psp_arg(0), 16);
    if (!h || memcmp(h, "PSMF", 4)) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    psp_write32(psp_arg(1), be32(h + 12));
    psp_ret(0);
}

/* (mpeg, type, number): a handle, or 0 */
static void hle_RegistStream(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint32_t type = psp_arg(1);
    if (!m || type > ST_DATA) { psp_ret(0); return; }
    for (int i = 0; i < STREAM_SLOTS; i++)
        if (!m->reg[i]) { m->reg[i] = (int)type + 1; psp_ret(m->data + 0x200 + (uint32_t)i * 0x20); return; }
    psp_ret(0);
}

static void hle_UnRegistStream(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint32_t s = psp_arg(1);
    if (m && s >= m->data + 0x200 && s < m->data + 0x200 + STREAM_SLOTS * 0x20) m->reg[(s - m->data - 0x200) / 0x20] = 0;
    psp_ret(0);
}

static void hle_MallocAvcEsBuf(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    for (int i = 0; m && i < ESBUF_SLOTS; i++)
        if (!m->esbuf[i]) { m->esbuf[i] = 1; psp_ret(m->data + 0x400 + (uint32_t)i * 0x20); return; }
    psp_ret(0);
}

static void hle_FreeAvcEsBuf(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint32_t b = psp_arg(1);
    if (m && b >= m->data + 0x400 && b < m->data + 0x400 + ESBUF_SLOTS * 0x20) m->esbuf[(b - m->data - 0x400) / 0x20] = 0;
    psp_ret(0);
}

/* (mpeg, es buffer, au): no timestamp yet, no data */
static void hle_InitAu(void) {
    const uint32_t au = psp_arg(2);
    if (!find_mpeg(psp_arg(0)) || !psp_mem_ptr(au, 24)) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    for (uint32_t o = 0; o < 16; o += 4) psp_write32(au + o, 0xFFFFFFFFu);
    psp_write32(au + 16, psp_arg(1));
    psp_write32(au + 20, 0);
    psp_ret(0);
}

/* (mpeg, *es size, *output size): one ATRAC3plus frame behind its header,
 * the largest the size field allows; one frame of stereo s16 out */
static void hle_QueryAtracEsSize(void) {
    psp_write32(psp_arg(1), 8 + 0x3FF * 8 + 8);
    psp_write32(psp_arg(2), AUDIO_FRAME * 4);
    psp_ret(0);
}

static void hle_QueryUserdataEsSize(void) {
    psp_write32(psp_arg(1), PACK);
    psp_write32(psp_arg(2), PACK);
    psp_ret(0);
}

/* (mpeg, stream, au, *attr) */
static void hle_GetAvcAu(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    if (!take_unit(m, &m->video, 1, &m->cur_video, &m->cur_video_b, &m->cur_video_cap)) {
        psp_ret(MPEG_ERR_NOT_COMPLETED);
        return;
    }
    m->have_video = 1;
    write_au(psp_arg(2), &m->cur_video);
    psp_ret(0);
}

static void hle_GetAtracAu(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    if (!take_unit(m, &m->audio, 0, &m->cur_audio, &m->cur_audio_b, &m->cur_audio_cap)) {
        psp_ret(MPEG_ERR_NOT_COMPLETED);
        return;
    }
    m->have_audio = 1;
    write_au(psp_arg(2), &m->cur_audio);
    psp_ret(0);
}

/* No user data is carried. */
static void hle_GetUserdataAu(void) { psp_ret(MPEG_ERR_NOT_COMPLETED); }

/* (mpeg, au, out, init): one frame of interleaved stereo s16 */
static void hle_AtracDecode(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint32_t out = psp_arg(2);
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    int16_t pcm[AUDIO_FRAME * 2];
    memset(pcm, 0, sizeof pcm);
    const psp_atrac_codec *ac = psp_atrac_get_codec();
    if (m->have_audio && ac && m->cur_audio.size > 8) {
        const uint8_t *h = m->cur_audio_b;
        const int block = (int)m->cur_audio.size - 8, ch = ((h[2] << 8 | h[3]) >> 10 & 7) == 1 ? 1 : 2;
        if (m->adec && (block != m->adec_block || ch != m->adec_ch)) { ac->close(m->adec); m->adec = NULL; }
        if (!m->adec && m->adec_block != -1) {
            m->adec = ac->open(1, ch, block, 44100);
            m->adec_block = m->adec ? block : -1;
            m->adec_ch = ch;
            if (!m->adec) mlog("audio: the ATRAC codec cannot open %d-byte frames; silence", block);
        }
        if (m->adec && ac->decode(m->adec, h + 8, block, pcm, AUDIO_FRAME) < 0) {
            mlog("audio: the codec failed; silence from here");
            ac->close(m->adec);
            m->adec = NULL;
            m->adec_block = -1;
        }
    }
    m->have_audio = 0;
    psp_mem_write_block(out, pcm, sizeof pcm);
    psp_ret(0);
}

static void hle_AvcDecodeMode(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    const int32_t fmt = (int32_t)psp_read32(psp_arg(1) + 4);
    if (fmt >= 0 && fmt <= 3) m->pixfmt = fmt;
    else if (fmt != -1) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    psp_ret(0);
}

/* ---- pictures ------------------------------------------------------------------- */

static uint32_t ycc_size(int w, int h) {
    return YCC_HEADER + (uint32_t)(w * h) + 2u * (uint32_t)(((w + 1) / 2) * ((h + 1) / 2));
}

/* (mpeg, mode, width, height, *size) */
static void hle_AvcQueryYCbCrSize(void) {
    const int w = (int)psp_arg(2), h = (int)psp_arg(3);
    if (w <= 0 || h <= 0 || w > YCC_MAX || h > YCC_MAX) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    psp_write32(psp_arg(4), ycc_size(w, h));
    psp_ret(0);
}

static void ycc_black(uint32_t buf, int w, int h) {
    uint8_t *p = psp_mem_ptr(buf + YCC_HEADER, ycc_size(w, h) - YCC_HEADER);
    if (!p) return;
    memset(p, 16, (size_t)(w * h));
    memset(p + w * h, 128, 2u * (size_t)(((w + 1) / 2) * ((h + 1) / 2)));
}

/* (mpeg, mode, width, height, buffer) */
static void hle_AvcInitYCbCr(void) {
    const int w = (int)psp_arg(2), h = (int)psp_arg(3);
    const uint32_t buf = psp_arg(4);
    if (w <= 0 || h <= 0 || w > YCC_MAX || h > YCC_MAX || !psp_mem_ptr(buf, ycc_size(w, h))) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    psp_write32(buf + 0, (uint32_t)w);
    psp_write32(buf + 4, (uint32_t)h);
    psp_write32(buf + 8, 0);
    psp_write32(buf + 12, 0);
    ycc_black(buf, w, h);
    psp_ret(0);
}

/* A YCbCr buffer's size as InitYCbCr wrote it, or 0. */
static int ycc_dims(uint32_t buf, int *w, int *h) {
    if (!psp_mem_ptr(buf, YCC_HEADER)) return 0;
    *w = (int)psp_read32(buf);
    *h = (int)psp_read32(buf + 4);
    return *w > 0 && *h > 0 && *w <= YCC_MAX && *h <= YCC_MAX && psp_mem_ptr(buf, ycc_size(*w, *h)) != NULL;
}

static void ycc_store(mpeg_ctx *m, uint32_t buf, const psp_video_frame *f) {
    int w, h;
    if (!ycc_dims(buf, &w, &h)) return;
    uint8_t *p = psp_mem_ptr(buf + YCC_HEADER, ycc_size(w, h) - YCC_HEADER);
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    const int fw = f->width < w ? f->width : w, fh = f->height < h ? f->height : h;
    for (int y = 0; y < fh; y++) memcpy(p + y * w, f->y + (size_t)y * f->ystride, (size_t)fw);
    for (int y = 0; y < (fh + 1) / 2; y++) {
        memcpy(p + w * h + y * cw, f->u + (size_t)y * f->uvstride, (size_t)((fw + 1) / 2));
        memcpy(p + w * h + cw * ch + y * cw, f->v + (size_t)y * f->uvstride, (size_t)((fw + 1) / 2));
    }
    m->pic_w = f->width;
    m->pic_h = f->height;
}

/* The buffer the game wants this picture in: the first of its list. */
static uint32_t picture_target(uint32_t list) { return psp_mem_ptr(list, 4) ? psp_read32(list) : 0; }

/* (mpeg, au, buffer list, *pictures out) */
static void hle_AvcDecodeYCbCr(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    const uint32_t target = picture_target(psp_arg(2)), pcount = psp_arg(3);
    int got = 0;
    if (m->have_video) {
        m->have_video = 0;
        if (g_vcodec && !m->vdec && !m->vdec_dead) {
            m->vdec = g_vcodec->open();
            if (!m->vdec) { m->vdec_dead = 1; mlog("video: the codec did not open; black pictures"); }
        }
        if (m->vdec) {
            psp_video_frame f;
            const int r = g_vcodec->decode(m->vdec, m->cur_video_b, (int)m->cur_video.size, m->cur_video.pts, &f);
            if (r == 1) { ycc_store(m, target, &f); got = 1; }
            else if (r < 0) {
                mlog("video: the codec failed; black pictures from here");
                g_vcodec->close(m->vdec);
                m->vdec = NULL;
                m->vdec_dead = 1;
            }
        } else {
            int w, h;
            if (ycc_dims(target, &w, &h)) { ycc_black(target, w, h); m->pic_w = w; m->pic_h = h; }
            got = 1;
        }
    }
    m->pictures += (uint32_t)got;
    if (pcount) psp_write32(pcount, (uint32_t)got);
    psp_ret(0);
}

/* (mpeg, buffer list, *pictures out): the codec's last held-back picture */
static void hle_AvcDecodeStopYCbCr(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    int got = 0;
    if (m->vdec) {
        psp_video_frame f;
        if (g_vcodec->decode(m->vdec, NULL, 0, 0, &f) == 1) { ycc_store(m, picture_target(psp_arg(1)), &f); got = 1; }
    }
    m->pictures += (uint32_t)got;
    if (psp_arg(2)) psp_write32(psp_arg(2), (uint32_t)got);
    psp_ret(0);
}

/* (mpeg, detail): pictures so far at +4, the picture's width +8, height +12 */
static void hle_AvcDecodeDetail(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint32_t d = psp_arg(1);
    if (!m || !psp_mem_ptr(d, 16)) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    psp_write32(d + 0, 0);
    psp_write32(d + 4, m->pictures);
    psp_write32(d + 8, (uint32_t)m->pic_w);
    psp_write32(d + 12, (uint32_t)m->pic_h);
    psp_ret(0);
}

static void hle_AvcDecodeFlush(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    if (m->vdec) { g_vcodec->close(m->vdec); m->vdec = NULL; }
    m->have_video = 0;
    psp_ret(0);
}

static void hle_FlushAllStream(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    if (!m) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    flush_streams(m);
    psp_ret(0);
}

static uint8_t sat8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

/* One pixel, BT.601 studio range (Y 16..235, C 16..240 around 128) in 10-bit
 * fixed point, packed as the GE's colour format `fmt` with alpha opaque.
 * The factors follow from ITU-R BT.601's Kr = 0.299, Kb = 0.114 with Y scaled
 * by 255/219 and C by 255/224, times 1024: 1.1644 -> 1192, 1.5960 -> 1634,
 * 0.3918 -> 401, 0.8130 -> 832, 2.0172 -> 2066. Returns the bytes written. */
static int put_pixel(uint8_t *o, int fmt, int luma, int cb, int cr) {
    const int l = (luma - 16) * 1192, u = cb - 128, v = cr - 128;
    const uint8_t r = sat8((l + 1634 * v + 512) >> 10);
    const uint8_t g = sat8((l - 401 * u - 832 * v + 512) >> 10);
    const uint8_t b = sat8((l + 2066 * u + 512) >> 10);
    uint16_t px;
    if (fmt == 3) { o[0] = r; o[1] = g; o[2] = b; o[3] = 0xFF; return 4; }
    if (fmt == 0)      px = (uint16_t)(r >> 3 | (g >> 2) << 5 | (b >> 3) << 11);
    else if (fmt == 1) px = (uint16_t)(r >> 3 | (g >> 3) << 5 | (b >> 3) << 10 | 0x8000);
    else               px = (uint16_t)(r >> 4 | (g >> 4) << 4 | (b >> 4) << 8 | 0xF000);
    o[0] = (uint8_t)px;
    o[1] = (uint8_t)(px >> 8);
    return 2;
}

/* (mpeg, YCbCr buffer, range {x, y, w, h}, frame width, destination): the
 * range of the picture into the frame at the same place. */
static void hle_AvcCsc(void) {
    mpeg_ctx *m = find_mpeg(psp_arg(0));
    const uint32_t buf = psp_arg(1), range = psp_arg(2), stride = psp_arg(3), dest = psp_arg(4);
    int w, h;
    if (!m || !psp_mem_ptr(range, 16) || !ycc_dims(buf, &w, &h)) { psp_ret(MPEG_ERR_INVALID_VALUE); return; }
    const int left = (int)psp_read32(range), top = (int)psp_read32(range + 4);
    const int right = left + (int)psp_read32(range + 8), bottom = top + (int)psp_read32(range + 12);
    if (left < 0 || top < 0 || left >= right || top >= bottom || right > w || bottom > h) {
        psp_ret(MPEG_ERR_INVALID_VALUE);
        return;
    }
    const uint8_t *planes = psp_mem_ptr(buf + YCC_HEADER, ycc_size(w, h) - YCC_HEADER);
    const int half = (w + 1) / 2, bytes = m->pixfmt == 3 ? 4 : 2;
    const uint8_t *cb_plane = planes + w * h, *cr_plane = cb_plane + half * ((h + 1) / 2);
    uint8_t line[YCC_MAX * 4];
    for (int row = top; row < bottom; row++) {
        const uint8_t *yl = planes + row * w, *ul = cb_plane + (row >> 1) * half, *vl = cr_plane + (row >> 1) * half;
        uint8_t *o = line;
        for (int col = left; col < right; col++) o += put_pixel(o, m->pixfmt, yl[col], ul[col >> 1], vl[col >> 1]);
        psp_mem_write_block(dest + ((uint32_t)row * stride + (uint32_t)left) * (uint32_t)bytes, line, (uint32_t)(o - line));
    }
    psp_ret(0);
}

void psp_mpeg_register(void) {
    psp_hle_register(0x682A619B, "sceMpeg", "sceMpegInit",                    hle_Init);
    psp_hle_register(0x874624D6, "sceMpeg", "sceMpegFinish",                  hle_Finish);
    psp_hle_register(0xC132E22F, "sceMpeg", "sceMpegQueryMemSize",            hle_QueryMemSize);
    psp_hle_register(0xD7A29F46, "sceMpeg", "sceMpegRingbufferQueryMemSize",  hle_RingbufferQueryMemSize);
    psp_hle_register(0x37295ED8, "sceMpeg", "sceMpegRingbufferConstruct",     hle_RingbufferConstruct);
    psp_hle_register(0x13407F13, "sceMpeg", "sceMpegRingbufferDestruct",      hle_RingbufferDestruct);
    psp_hle_register(0xB5F6DC87, "sceMpeg", "sceMpegRingbufferAvailableSize", hle_RingbufferAvailableSize);
    psp_hle_register(0xB240A59E, "sceMpeg", "sceMpegRingbufferPut",           hle_RingbufferPut);
    psp_hle_register(0xD8C5F121, "sceMpeg", "sceMpegCreate",                  hle_Create);
    psp_hle_register(0x606A4649, "sceMpeg", "sceMpegDelete",                  hle_Delete);
    psp_hle_register(0x21FF80E4, "sceMpeg", "sceMpegQueryStreamOffset",       hle_QueryStreamOffset);
    psp_hle_register(0x611E9E11, "sceMpeg", "sceMpegQueryStreamSize",         hle_QueryStreamSize);
    psp_hle_register(0x42560F23, "sceMpeg", "sceMpegRegistStream",            hle_RegistStream);
    psp_hle_register(0x591A4AA2, "sceMpeg", "sceMpegUnRegistStream",          hle_UnRegistStream);
    psp_hle_register(0xA780CF7E, "sceMpeg", "sceMpegMallocAvcEsBuf",          hle_MallocAvcEsBuf);
    psp_hle_register(0xCEB870B1, "sceMpeg", "sceMpegFreeAvcEsBuf",            hle_FreeAvcEsBuf);
    psp_hle_register(0x167AFD9E, "sceMpeg", "sceMpegInitAu",                  hle_InitAu);
    psp_hle_register(0xF8DCB679, "sceMpeg", "sceMpegQueryAtracEsSize",        hle_QueryAtracEsSize);
    psp_hle_register(0xC45C99CC, "sceMpeg", "sceMpegQueryUserdataEsSize",     hle_QueryUserdataEsSize);
    psp_hle_register(0xFE246728, "sceMpeg", "sceMpegGetAvcAu",                hle_GetAvcAu);
    psp_hle_register(0xE1CE83A7, "sceMpeg", "sceMpegGetAtracAu",              hle_GetAtracAu);
    psp_hle_register(0x01977054, "sceMpeg", "sceMpegGetUserdataAu",           hle_GetUserdataAu);
    psp_hle_register(0xF0EB1125, "sceMpeg", "sceMpegAvcDecodeYCbCr",          hle_AvcDecodeYCbCr);
    psp_hle_register(0xF2930C9C, "sceMpeg", "sceMpegAvcDecodeStopYCbCr",      hle_AvcDecodeStopYCbCr);
    psp_hle_register(0x0F6C18D7, "sceMpeg", "sceMpegAvcDecodeDetail",         hle_AvcDecodeDetail);
    psp_hle_register(0xA11C7026, "sceMpeg", "sceMpegAvcDecodeMode",           hle_AvcDecodeMode);
    psp_hle_register(0x4571CC64, "sceMpeg", "sceMpegAvcDecodeFlush",          hle_AvcDecodeFlush);
    psp_hle_register(0x67179B1B, "sceMpeg", "sceMpegAvcInitYCbCr",            hle_AvcInitYCbCr);
    psp_hle_register(0x211A057C, "sceMpeg", "sceMpegAvcQueryYCbCrSize",       hle_AvcQueryYCbCrSize);
    psp_hle_register(0x31BD0272, "sceMpeg", "sceMpegAvcCsc",                  hle_AvcCsc);
    psp_hle_register(0x800C44DF, "sceMpeg", "sceMpegAtracDecode",             hle_AtracDecode);
    psp_hle_register(0x707B7629, "sceMpeg", "sceMpegFlushAllStream",          hle_FlushAllStream);
}
