/* psprecomp -- sceAtrac3plus: ATRAC3 / ATRAC3plus playback from a game's buffer.
 *
 * The library's model is uOFW's reimplementation of Sony's module (MIT:
 * https://github.com/uofw/uofw, src/kd/libatrac3plus/libatrac3plus.c, commit
 * 28306bb5bd4f; notice in THIRD_PARTY.md): the ID slots the module starts
 * with, the WAVE header rules, how a buffer is classed (whole file, partly
 * loaded, streamed with or without a loop), the frame arithmetic (the codec's
 * start-up delay of 368 / 69 samples, the frames decoded and dropped before
 * a position), how a streaming buffer is read and refilled, what
 * GetRemainFrame / GetStreamDataInfo report, and the error codes. The call
 * names and PspBufferInfo are also pspsdk's pspatrac3.h (BSD).
 *
 * The decoding itself is the host's (psp_atrac_codec, hle.h): one frame in,
 * interleaved stereo s16 out. Without a codec the frames decode to silence.
 * The output is always stereo (PSP2i only uses the stereo-output calls). */

#include "psprecomp/hle.h"
#include "psprecomp/mem.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* error codes (uOFW libatrac3plus.c) */
#define AT_ERR_DECODE        0x80630002u   /* the codec failed */
#define AT_ERR_NO_ID         0x80630003u   /* no free ID for this codec */
#define AT_ERR_BAD_ID        0x80630005u
#define AT_ERR_UNKNOWN_FMT   0x80630006u
#define AT_ERR_BAD_DATA      0x80630008u
#define AT_ERR_ALL_LOADED    0x80630009u   /* AddStreamData on a whole file */
#define AT_ERR_NO_DATA_SET   0x80630010u
#define AT_ERR_SIZE_TOO_SMALL 0x80630011u
#define AT_ERR_SECOND_BUF    0x80630012u   /* needs sceAtracSetSecondBuffer */
#define AT_ERR_SIZE          0x80630013u
#define AT_ERR_ALIGN         0x80630014u
#define AT_ERR_BAD_SAMPLE    0x80630015u
#define AT_ERR_FIRST_BUF     0x80630016u
#define AT_ERR_SECOND_BUF_W  0x80630017u
#define AT_ERR_ADD_TOO_MUCH  0x80630018u
#define AT_ERR_NO_LOOP       0x80630021u
#define AT_ERR_NO_DATA       0x80630023u   /* the buffer ran dry */
#define AT_ERR_ALL_DECODED   0x80630024u
#define AT_ERR_LOW_LEVEL     0x80630031u
#define AT_ERR_BUSY          0x80630040u

enum { AT3PLUS = 0x1000, AT3 = 0x1001 };

/* What the buffer holds (uOFW's state numbers; -1 free, 0 no slot). */
enum {
    ST_FREE = -1, ST_NONE = 0, ST_RESERVED = 1,
    ST_WHOLE = 2,        /* the whole file is in the buffer */
    ST_HALFWAY = 3,      /* the file from its start, still being loaded */
    ST_STREAM = 4,       /* a ring of frames, no loop */
    ST_STREAM_LOOP = 5,  /* a ring, looping at the end of the data */
    ST_STREAM_LOOP2 = 6, /* a ring, looping before the end: needs a second buffer */
    ST_LOW_LEVEL = 8, ST_BUSY = 16
};

#define NSLOTS 6

typedef struct {
    int      state, codec;
    uint32_t buf, buf_size;            /* the game's buffer */
    uint32_t data_off, data_end;       /* the data chunk, as file offsets */
    uint32_t block;                    /* bytes per frame */
    int      channels;
    uint32_t start;                    /* first sample: file offset + codec delay */
    uint32_t pos, end;                 /* next sample to output, last sample */
    uint32_t loop_start, loop_end;     /* 0, 0 = no loop */
    int      loop_num;                 /* -1 = forever */
    int      skip;                     /* frames to decode and drop first */
    uint32_t file_pos;                 /* file offset of the next frame */
    uint32_t held;                     /* bytes in the buffer, not yet decoded */
    uint32_t rd;                       /* ring offset of the next frame */
    void    *dec;
    int      dry;                      /* reported running dry (log once) */
} at_slot;

static at_slot g_at[NSLOTS];
static const psp_atrac_codec *g_codec;
static void (*g_log)(const char *line);

void psp_atrac_set_codec(const psp_atrac_codec *codec) { g_codec = codec; }
const psp_atrac_codec *psp_atrac_get_codec(void) { return g_codec; }
void psp_atrac_set_log(void (*fn)(const char *line)) { g_log = fn; }

static void at_log(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (g_log) g_log(line);
    else fprintf(stderr, "atrac: %s\n", line);
}

/* ---- frame arithmetic ------------------------------------------------------ */

static int      frame_shift(const at_slot *s) { return s->codec == AT3 ? 10 : 11; }
static uint32_t frame_len(const at_slot *s)   { return 1u << frame_shift(s); }
static uint32_t codec_delay(const at_slot *s) { return s->codec == AT3 ? 69 : 368; }

/* Frames to decode and drop before `sample` comes out: one, or two when it
 * lies within the codec delay of its frame. */
static int frames_before(const at_slot *s, uint32_t sample) {
    return (sample & (frame_len(s) - 1)) < codec_delay(s) ? 2 : 1;
}

/* The file offset decoding starts at to output `sample`. */
static uint32_t offset_for(const at_slot *s, uint32_t sample) {
    uint32_t frame = sample >> frame_shift(s);
    uint32_t back = (uint32_t)frames_before(s, sample);
    return s->data_off + (frame > back ? frame - back : 0) * s->block;
}

/* The last byte of the frame holding `sample`. */
static uint32_t frame_last_byte(const at_slot *s, uint32_t sample) {
    return s->data_off + ((sample >> frame_shift(s)) + 1) * s->block - 1;
}

/* Samples the next output frame gives: the rest of the current frame, cut
 * at the end of the track. */
static uint32_t samples_next(const at_slot *s) {
    const uint32_t len = frame_len(s), mask = len - 1;
    const uint32_t frame_end = (s->pos & ~mask) + mask;
    const uint32_t over = s->end < frame_end ? frame_end - s->end : 0;
    const uint32_t used = (s->pos & mask) + over;
    return used >= len ? 0 : len - used;
}

/* A streaming state looping before the end acts as a plain loop until the
 * loop end is passed, then as a plain stream (no second buffer is kept). */
static int stream_kind(const at_slot *s) {
    if (s->state == ST_STREAM_LOOP2) return s->pos > s->loop_end ? ST_STREAM : ST_STREAM_LOOP;
    return s->state;
}

/* The ring's end: whole frames from the read offset. */
static uint32_t ring_limit(const at_slot *s) {
    if (s->rd >= s->buf_size) return s->buf_size;
    return s->rd + (s->buf_size - s->rd) / s->block * s->block;
}

static uint32_t ring_write_offset(const at_slot *s) {
    const uint32_t w = s->rd + s->held, lim = ring_limit(s);
    if (w < lim) return w;
    return lim >= s->held ? w - lim : 0;
}

static uint32_t ring_free(const at_slot *s) {
    const uint32_t lim = ring_limit(s);
    if (s->rd + s->held < lim) return lim - (s->rd + s->held);
    return lim >= s->held ? lim - s->held : 0;
}

/* Bytes of the file still to come into the ring. */
static uint32_t still_to_load(const at_slot *s) {
    const uint32_t have = s->file_pos + s->held;
    if (stream_kind(s) == ST_STREAM) return have < s->data_end ? s->data_end - have : 0;
    const uint32_t last = frame_last_byte(s, s->loop_end);
    if (have < last + 1) return last + 1 - have;
    const uint32_t loop_len = last - offset_for(s, s->loop_start) + 1;
    return loop_len - (have - last - 1) % loop_len;
}

/* The file offset of the next byte the game should load. */
static uint32_t load_offset(const at_slot *s) {
    const uint32_t have = s->file_pos + s->held;
    if (stream_kind(s) == ST_STREAM)
        return have < s->data_end && s->held < s->buf_size ? have : 0;
    if (s->held >= s->buf_size) return 0;
    const uint32_t last = frame_last_byte(s, s->loop_end), first = offset_for(s, s->loop_start);
    if (have < last + 1) return have;
    return first + (have - last - 1) % (last - first + 1);
}

/* Frames ready to output (uOFW's count for a looping ring). */
static int frames_ready_loop(const at_slot *s) {
    const uint32_t last = frame_last_byte(s, s->loop_end), have = s->file_pos + s->held;
    int n;
    if (last + 1 < have) {
        const uint32_t over = have - last - 1;
        const uint32_t drop = (uint32_t)frames_before(s, s->loop_start);
        const uint32_t loop_len = last - offset_for(s, s->loop_start) + 1;
        n = (int)((last - s->file_pos + 1) / s->block + over / loop_len * (loop_len / s->block - drop));
        if (drop * s->block < over % loop_len) n += (int)((over % loop_len) / s->block - drop);
    } else {
        n = (int)(s->held / s->block);
    }
    n -= s->skip;
    return n > 0 ? n : 0;
}

/* sceAtracGetRemainFrame's answer: frames in the buffer ready to decode, or
 * -1 whole file / -2 all of a stream loaded / -3 all the loops loaded. */
static int remain_frames(const at_slot *s) {
    switch (s->state) {
    case ST_WHOLE: return -1;
    case ST_HALFWAY: {
        const uint32_t have = s->data_off + s->held;
        if (s->file_pos >= have) return 0;
        const int n = (int)((have - s->file_pos) / s->block) - s->skip;
        return n > 0 ? n : 0;
    }
    case ST_STREAM: case ST_STREAM_LOOP: case ST_STREAM_LOOP2:
        break;
    default: return 0;
    }
    if (stream_kind(s) == ST_STREAM) {
        if (s->held >= s->data_end - s->file_pos) return -2;
        const int n = (int)(s->held / s->block) - s->skip;
        return n > 0 ? n : 0;
    }
    const int n = frames_ready_loop(s);
    if (s->loop_num < 0) return n;
    const uint32_t last = frame_last_byte(s, s->loop_end), have = s->file_pos + s->held;
    const uint32_t loop_len = last - offset_for(s, s->loop_start) + 1;
    if (have >= last + 1 && (int)((have - last - 1) / loop_len) >= s->loop_num) return -3;
    return n;
}

/* ---- decoding ---------------------------------------------------------------- */

/* Decode the next frame. A frame still to be dropped gives nothing; the
 * others put their samples at `out` (guest, may be 0). */
static uint32_t decode_frame(at_slot *s, uint32_t out, uint32_t *samples, int *finished) {
    *samples = 0;
    *finished = 0;
    const uint32_t n = samples_next(s);
    if (s->file_pos + s->block > s->data_end || s->pos > s->end) {
        *finished = 1;
        return AT_ERR_ALL_DECODED;
    }
    const int streaming = s->state >= ST_STREAM && s->state <= ST_STREAM_LOOP2;
    if ((streaming && s->held < s->block) ||
        (s->state == ST_HALFWAY && s->data_off + s->held < s->file_pos + s->block)) {
        if (!s->dry) at_log("ID %d ran dry at file offset 0x%X", (int)(s - g_at), s->file_pos);
        s->dry = 1;
        return AT_ERR_NO_DATA;
    }
    s->dry = 0;

    int16_t pcm[2048 * 2];
    memset(pcm, 0, sizeof pcm);
    const uint8_t *frame = psp_mem_ptr(s->buf + (streaming ? s->rd : s->file_pos), s->block);
    if (frame && g_codec && s->dec) {
        if (g_codec->decode(s->dec, frame, (int)s->block, pcm, (int)frame_len(s)) < 0) {
            at_log("ID %d: the codec failed at file offset 0x%X; silence from here", (int)(s - g_at), s->file_pos);
            g_codec->close(s->dec);
            s->dec = NULL;
        }
    }
    s->file_pos += s->block;

    if (s->skip == 0) {
        *samples = n;
        *finished = s->end < s->pos + n && s->loop_num == 0;
        if (out && n) {
            const uint32_t from = s->pos & (frame_len(s) - 1);
            psp_mem_write_block(out, pcm + from * 2, n * 4);
        }
        s->pos += n;
        if (s->loop_end && s->loop_num != 0 && s->pos > s->loop_end) {
            s->file_pos = offset_for(s, s->loop_start);
            s->skip = frames_before(s, s->loop_start);
            s->pos = s->loop_start;
            if (s->loop_num > 0) s->loop_num--;
        }
    } else {
        s->skip--;
    }
    if (streaming) {
        s->held -= s->block;
        s->rd += s->block;
        if (s->buf_size < s->rd + s->block) s->rd = 0;
    }
    return 0;
}

/* Decode (and drop) the frames before the current position. */
static uint32_t prime(at_slot *s) {
    uint32_t got;
    int fin;
    while (s->skip > 0) {
        const uint32_t r = decode_frame(s, 0, &got, &fin);
        if (r) return r;
    }
    return 0;
}

/* ---- the WAVE header --------------------------------------------------------- */

typedef struct {
    int      channels;
    uint32_t block, data_off, data_size;
    uint32_t fact_samples;             /* fact chunk: the track's samples (0 = none) */
    int32_t  offset;                   /* fact chunk: the encoder's start offset */
    int32_t  loop_start, loop_end;     /* smpl chunk, -1 = none */
} at_wave;

static const uint8_t AT3PLUS_GUID[16] = {
    0xBF, 0xAA, 0x23, 0xE9, 0x58, 0xCB, 0x71, 0x44, 0xA1, 0x19, 0xFF, 0xFA, 0x01, 0xE4, 0xCE, 0x62
};

static uint32_t le(const uint8_t *p, int n) {
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

/* RIFF / WAVE with fmt (ATRAC3plus: WAVE_FORMAT_EXTENSIBLE with its GUID;
 * ATRAC3: format 0x270), fact, smpl and data chunks. Returns the codec, or
 * an error when the header is wrong or not all of it is in the bytes given. */
static int32_t parse_wave(const uint8_t *b, uint32_t size, at_wave *w) {
    memset(w, 0, sizeof *w);
    w->loop_start = w->loop_end = -1;
    int32_t codec = (int32_t)AT_ERR_UNKNOWN_FMT;
    int has_fact_offset2 = 0;
    uint32_t p = 0;
    for (;;) {                                     /* the RIFF of form type WAVE */
        if (size < p + 12) return (int32_t)AT_ERR_SIZE_TOO_SMALL;
        if (memcmp(b + p, "RIFF", 4)) return (int32_t)AT_ERR_UNKNOWN_FMT;
        const uint32_t len = le(b + p + 4, 4) - 4;
        const int wave = !memcmp(b + p + 8, "WAVE", 4);
        p += 12;
        if (wave) break;
        if (size < p + len + (len & 1)) return (int32_t)AT_ERR_SIZE_TOO_SMALL;
        p += len + (len & 1);
    }
    while (p + 8 < size) {
        const uint8_t *id = b + p;
        uint32_t len = le(b + p + 4, 4);
        len += len & 1;
        p += 8;
        if (!memcmp(id, "data", 4)) {
            w->data_off = p;
            w->data_size = len;
            if (w->offset == 0) w->offset = codec == AT3 ? 1024 : 2048;
            if (has_fact_offset2 && codec == AT3PLUS) {
                w->offset -= 184;
                if (w->loop_end != -1) { w->loop_start -= 184; w->loop_end -= 184; }
            }
            return codec;
        }
        if (size < p + len) return (int32_t)AT_ERR_SIZE_TOO_SMALL;
        const uint8_t *c = b + p;
        if (!memcmp(id, "fmt ", 4)) {
            if (codec != (int32_t)AT_ERR_UNKNOWN_FMT || len < 32) return (int32_t)AT_ERR_UNKNOWN_FMT;
            const uint32_t tag = le(c, 2);
            w->channels = (int)le(c + 2, 2);
            w->block = le(c + 12, 2);
            if (w->channels < 1 || w->channels > 2 || le(c + 4, 4) != 44100 || w->block == 0)
                return (int32_t)AT_ERR_UNKNOWN_FMT;
            if (tag == 0x270) {
                if (le(c + 18, 2) != 1 || le(c + 24, 2) != le(c + 26, 2) || le(c + 28, 4) != 1)
                    return (int32_t)AT_ERR_UNKNOWN_FMT;
                codec = AT3;
            } else if (tag == 0xFFFE) {
                if (len < 52 || memcmp(c + 24, AT3PLUS_GUID, 16)) return (int32_t)AT_ERR_UNKNOWN_FMT;
                if (((c + 42)[0] >> 2 & 7) != w->channels) return (int32_t)AT_ERR_UNKNOWN_FMT;
                codec = AT3PLUS;
            } else {
                return (int32_t)AT_ERR_UNKNOWN_FMT;
            }
        } else if (!memcmp(id, "fact", 4)) {
            if (len < 4) return (int32_t)AT_ERR_UNKNOWN_FMT;
            w->fact_samples = le(c, 4);
            if (len >= 12) { has_fact_offset2 = 1; w->offset = (int32_t)le(c + 8, 4); }
            else if (len >= 8) w->offset = (int32_t)le(c + 4, 4);
        } else if (!memcmp(id, "smpl", 4)) {
            if (w->loop_start < 0) {
                if (len < 32) return (int32_t)AT_ERR_UNKNOWN_FMT;
                if (le(c + 28, 4) != 0) {
                    if (len < 52) return (int32_t)AT_ERR_UNKNOWN_FMT;
                    w->loop_start = (int32_t)le(c + 44, 4);
                    w->loop_end = (int32_t)le(c + 48, 4);
                    if (w->loop_start >= w->loop_end) return (int32_t)AT_ERR_BAD_DATA;
                }
            }
        }
        p += len;
    }
    return (int32_t)AT_ERR_SIZE_TOO_SMALL;
}

/* Fill a slot from a parsed header and the buffer; classify the buffer. */
static uint32_t configure(at_slot *s, uint32_t buf, uint32_t read_size, uint32_t buf_size, const at_wave *w) {
    s->channels = w->channels;
    s->block = w->block;
    s->start = (uint32_t)w->offset + codec_delay(s);
    s->end = (w->fact_samples ? w->fact_samples + s->start : w->data_size / s->block << frame_shift(s)) - 1;
    s->pos = s->start;
    s->loop_num = 0;
    s->skip = (int)(s->start >> frame_shift(s));
    if (w->loop_start < 0) s->loop_start = s->loop_end = 0;
    else { s->loop_start = (uint32_t)w->loop_start + codec_delay(s); s->loop_end = (uint32_t)w->loop_end + codec_delay(s); }
    s->buf = buf;
    s->buf_size = buf_size;
    s->held = read_size - w->data_off;
    s->file_pos = s->data_off = w->data_off;
    s->data_end = w->data_off + w->data_size;
    s->rd = w->data_off;
    s->dry = 0;
    if (s->end < s->loop_end || (s->end >> frame_shift(s)) * s->block >= w->data_size) return AT_ERR_BAD_DATA;

    if (buf_size >= s->data_end) {
        s->state = read_size >= s->data_end ? ST_WHOLE : ST_HALFWAY;
        return 0;
    }
    if (s->held < s->block * 3) return AT_ERR_SIZE_TOO_SMALL;
    if (s->loop_end == 0) s->state = ST_STREAM;
    else if (s->loop_end == s->end) s->state = ST_STREAM_LOOP;
    else {
        s->state = ST_STREAM_LOOP2;
        const uint32_t to_loop_end = frame_last_byte(s, s->loop_end) - s->data_off + 1;
        if (s->held > to_loop_end) s->held = to_loop_end;
    }
    return 0;
}

/* ---- IDs --------------------------------------------------------------------- */

void psp_atrac_reset(void) {
    for (int i = 0; i < NSLOTS; i++)
        if (g_at[i].dec && g_codec) g_codec->close(g_at[i].dec);
    memset(g_at, 0, sizeof g_at);
    /* the module's start: two ATRAC3plus IDs, then two ATRAC3 */
    for (int i = 0; i < 4; i++) { g_at[i].state = ST_FREE; g_at[i].codec = i < 2 ? AT3PLUS : AT3; }
}

void psp_atrac_init(void) { psp_atrac_reset(); }

static void release(at_slot *s) {
    if (s->dec && g_codec) g_codec->close(s->dec);
    s->dec = NULL;
    s->state = ST_FREE;
}

/* The slot for an ID in use with data, or NULL with the error in *err. */
static at_slot *slot_with_data(uint32_t id, uint32_t *err) {
    if (id >= NSLOTS || g_at[id].state <= 0) { *err = AT_ERR_BAD_ID; return NULL; }
    at_slot *s = &g_at[id];
    if (s->state == ST_LOW_LEVEL) { *err = AT_ERR_LOW_LEVEL; return NULL; }
    if (s->state == ST_RESERVED)  { *err = AT_ERR_NO_DATA_SET; return NULL; }
    if (s->state == ST_BUSY)      { *err = AT_ERR_BUSY; return NULL; }
    return s;
}

/* ---- the calls ------------------------------------------------------------------ */

/* sceAtracSetDataAndGetID(buffer, size): the buffer holds the file's first
 * `size` bytes, and is that big. */
static void hle_SetDataAndGetID(void) {
    const uint32_t buf = psp_arg(0), size = psp_arg(1);
    const uint8_t *b = psp_mem_ptr(buf, size);
    if (!b) { psp_ret(SCE_KERNEL_ERROR_ILLEGAL_ADDR); return; }
    at_wave w;
    const int32_t codec = parse_wave(b, size, &w);
    if (codec < 0) { at_log("SetDataAndGetID: header refused (%08X)", (uint32_t)codec); psp_ret((uint32_t)codec); return; }
    int id = -1;
    for (int i = 0; i < NSLOTS; i++)
        if (g_at[i].codec == codec && g_at[i].state == ST_FREE) { id = i; break; }
    if (id < 0) { at_log("SetDataAndGetID: no free %s ID", codec == AT3 ? "ATRAC3" : "ATRAC3plus"); psp_ret(AT_ERR_NO_ID); return; }
    at_slot *s = &g_at[id];
    s->state = ST_RESERVED;
    uint32_t r = configure(s, buf, size, size, &w);
    if (!r) {
        s->dec = g_codec ? g_codec->open(codec == AT3PLUS, s->channels, (int)s->block, 44100) : NULL;
        if (g_codec && !s->dec) at_log("ID %d: the codec cannot decode this stream; silence", id);
        r = prime(s);
    }
    if (r) { at_log("SetDataAndGetID: %08X", r); release(s); psp_ret(r); return; }
    if (s->state >= ST_STREAM) {
        /* the ring is whole frames from the data's start: the part frame at
         * the buffer's end goes to its start, where loading continues */
        const uint32_t whole = s->data_off + (size - s->data_off) / s->block * s->block;
        if (size > whole) {
            uint8_t tail[0x2000];
            const uint32_t n = size - whole < sizeof tail ? size - whole : (uint32_t)sizeof tail;
            psp_mem_read_block(tail, buf + whole, n);
            psp_mem_write_block(buf, tail, n);
        }
    }
    at_log("ID %d: %s, %d ch, %u-byte frames, samples %u..%u, loop %u..%u, buffer %u of %u bytes, state %d",
           id, codec == AT3 ? "ATRAC3" : "ATRAC3plus", s->channels, s->block, s->start, s->end,
           s->loop_start, s->loop_end, size, s->data_end, s->state);
    psp_ret((uint32_t)id);
}

static void hle_ReleaseAtracID(void) {
    const uint32_t id = psp_arg(0);
    if (id >= NSLOTS || g_at[id].state <= 0 || g_at[id].state == ST_BUSY) { psp_ret(AT_ERR_BAD_ID); return; }
    release(&g_at[id]);
    at_log("ID %u released", id);
    psp_ret(0);
}

/* sceAtracDecodeData(id, out, *samples, *finished, *remain) */
static void hle_DecodeData(void) {
    const uint32_t id = psp_arg(0), out = psp_arg(1), psamples = psp_arg(2), pfin = psp_arg(3), premain = psp_arg(4);
    uint32_t err;
    at_slot *s = slot_with_data(id, &err);
    if (!s) { psp_ret(err); return; }
    if (out & 1) { psp_ret(AT_ERR_ALIGN); return; }
    if (s->state == ST_STREAM_LOOP2) { psp_ret(AT_ERR_SECOND_BUF); return; }
    uint32_t got = 0, r;
    int fin = 0;
    const int frames = s->skip + 1;              /* the dropped ones, then one out */
    for (int i = 0; i < frames; i++) {
        r = decode_frame(s, out, &got, &fin);
        if (r) {
            if (psamples) psp_write32(psamples, 0);
            if (pfin) psp_write32(pfin, (uint32_t)fin);
            psp_ret(r);
            return;
        }
    }
    if (psamples) psp_write32(psamples, got);
    if (pfin) psp_write32(pfin, (uint32_t)fin);
    if (premain) psp_write32(premain, (uint32_t)remain_frames(s));
    psp_ret(0);
}

static void hle_GetRemainFrame(void) {
    uint32_t err;
    at_slot *s = slot_with_data(psp_arg(0), &err);
    if (!s) { psp_ret(err); return; }
    if (psp_arg(1)) psp_write32(psp_arg(1), (uint32_t)remain_frames(s));
    psp_ret(0);
}

/* sceAtracGetSoundSample(id, *end, *loop_start, *loop_end), in the file's samples */
static void hle_GetSoundSample(void) {
    uint32_t err;
    at_slot *s = slot_with_data(psp_arg(0), &err);
    if (!s) { psp_ret(err); return; }
    psp_write32(psp_arg(1), s->end - s->start);
    psp_write32(psp_arg(2), s->loop_end ? s->loop_start - s->start : 0xFFFFFFFFu);
    psp_write32(psp_arg(3), s->loop_end ? s->loop_end - s->start : 0xFFFFFFFFu);
    psp_ret(0);
}

static void hle_SetLoopNum(void) {
    uint32_t err;
    at_slot *s = slot_with_data(psp_arg(0), &err);
    if (!s) { psp_ret(err); return; }
    if (s->loop_end == 0 || (s->loop_num == 0 && s->loop_end < s->pos)) { psp_ret(AT_ERR_NO_LOOP); return; }
    s->loop_num = (int)psp_arg(1);
    psp_ret(0);
}

/* sceAtracGetStreamDataInfo(id, *write_ptr, *writable, *file_offset) */
static void hle_GetStreamDataInfo(void) {
    uint32_t err;
    at_slot *s = slot_with_data(psp_arg(0), &err);
    if (!s) { psp_ret(err); return; }
    uint32_t ptr, n, from;
    if (s->state == ST_WHOLE) {
        ptr = s->buf; n = 0; from = 0;
    } else if (s->state == ST_HALFWAY) {
        from = s->data_off + s->held;
        ptr = s->buf + from;
        n = s->buf_size - from;
    } else {
        from = load_offset(s);
        n = 0;
        if (stream_kind(s) != ST_STREAM || s->file_pos + s->held < s->data_end) n = ring_write_offset(s);
        ptr = s->buf + n;
        n = ring_free(s);
        const uint32_t left = still_to_load(s);
        if (left < n) n = left;
    }
    psp_write32(psp_arg(1), ptr);
    psp_write32(psp_arg(2), n);
    psp_write32(psp_arg(3), from);
    psp_ret(0);
}

static void hle_AddStreamData(void) {
    const uint32_t add = psp_arg(1);
    uint32_t err;
    at_slot *s = slot_with_data(psp_arg(0), &err);
    if (!s) { psp_ret(err); return; }
    if (s->state == ST_WHOLE) { psp_ret(AT_ERR_ALL_LOADED); return; }
    uint32_t room;
    if (s->state == ST_HALFWAY) {
        room = s->data_end - s->data_off - s->held;
        if (room == add) s->state = ST_WHOLE;
    } else {
        room = ring_free(s);
        const uint32_t left = still_to_load(s);
        if (left < room) room = left;
    }
    if (room < add) { psp_ret(AT_ERR_ADD_TOO_MUCH); return; }
    s->held += add;
    psp_ret(0);
}

/* sceAtracResetPlayPosition(id, sample, bytes_written_first, bytes_written_second):
 * play from `sample`; for a stream the game has first loaded the data from
 * the offset the reset needs (sceAtracGetBufferInfoForReseting) to the
 * buffer's start. */
static void hle_ResetPlayPosition(void) {
    const uint32_t sample_in = psp_arg(1), w1 = psp_arg(2), w2 = psp_arg(3);
    uint32_t err;
    at_slot *s = slot_with_data(psp_arg(0), &err);
    if (!s) { psp_ret(err); return; }
    if (s->state == ST_STREAM_LOOP2) { psp_ret(AT_ERR_SECOND_BUF); return; }
    const uint32_t sample = sample_in + s->start;
    if (s->end < sample) { psp_ret(AT_ERR_BAD_SAMPLE); return; }

    uint32_t min_w = 0, max_w = 0;               /* what the first buffer must take */
    if (s->state == ST_HALFWAY) {
        const uint32_t have = s->data_off + s->held;
        const uint32_t need = s->data_off + ((sample >> frame_shift(s)) + 1) * s->block;
        max_w = s->data_end - have;
        min_w = need > have ? need - have : 0;
    } else if (s->state == ST_STREAM || s->state == ST_STREAM_LOOP) {
        const uint32_t ring = s->buf_size / s->block * s->block, from = offset_for(s, sample);
        max_w = s->data_end - from < ring ? s->data_end - from : ring;
        min_w = (uint32_t)(frames_before(s, sample) + 1) * s->block;
    }
    if (w1 < min_w || w1 > max_w) { psp_ret(AT_ERR_FIRST_BUF); return; }
    if (w2 != 0) { psp_ret(AT_ERR_SECOND_BUF_W); return; }

    s->pos = sample;
    s->skip = frames_before(s, sample);
    s->loop_num = 0;
    s->file_pos = offset_for(s, sample);
    if (s->state == ST_STREAM || s->state == ST_STREAM_LOOP) {
        s->held = w1;
        s->rd = 0;
    } else if (s->state == ST_HALFWAY) {
        s->held += w1;
        if (s->data_off + s->held >= s->data_end) s->state = ST_WHOLE;
    }
    if (g_codec && s->dec && g_codec->reset) g_codec->reset(s->dec);
    at_log("ID %u reset to sample %u", psp_arg(0), sample_in);
    psp_ret(prime(s));
}

void psp_atrac_register(void) {
    psp_hle_register(0x7A20E7AF, "sceAtrac3plus", "sceAtracSetDataAndGetID",   hle_SetDataAndGetID);
    psp_hle_register(0x61EB33F5, "sceAtrac3plus", "sceAtracReleaseAtracID",    hle_ReleaseAtracID);
    psp_hle_register(0x6A8C3CD5, "sceAtrac3plus", "sceAtracDecodeData",        hle_DecodeData);
    psp_hle_register(0x9AE849A7, "sceAtrac3plus", "sceAtracGetRemainFrame",    hle_GetRemainFrame);
    psp_hle_register(0xA2BBA8BE, "sceAtrac3plus", "sceAtracGetSoundSample",    hle_GetSoundSample);
    psp_hle_register(0x868120B5, "sceAtrac3plus", "sceAtracSetLoopNum",        hle_SetLoopNum);
    psp_hle_register(0x5D268707, "sceAtrac3plus", "sceAtracGetStreamDataInfo", hle_GetStreamDataInfo);
    psp_hle_register(0x7DB31251, "sceAtrac3plus", "sceAtracAddStreamData",     hle_AddStreamData);
    psp_hle_register(0x644E5607, "sceAtrac3plus", "sceAtracResetPlayPosition", hle_ResetPlayPosition);
}
