/* psprecomp -- the PSP's save-data cipher (sceChnnlsv). See
 * include/psprecomp/chnnlsv.h.
 *
 * This file is written from uOFW's reimplementation of sceChnnlsv
 * (https://github.com/uofw/uofw, src/kd/chnnlsv/chnnlsv.c, commit
 * 28306bb5bd4f): the same functions, contexts, modes, scramble codes and
 * KIRK calls, restated for the host (no kernel semaphores or K1 checks; the
 * KIRK engine emulated below). uOFW credits Hykem for most of the
 * information. uOFW's licence, which applies to the parts derived from it:
 *
 *   Copyright (c) 2011, 2012 The uOFW team
 *
 *   Permission is hereby granted, free of charge, to any person obtaining
 *   a copy of this software and associated documentation files (the
 *   "Software"), to deal in the Software without restriction, including
 *   without limitation the rights to use, copy, modify, merge, publish,
 *   distribute, sublicense, and/or sell copies of the Software, and to
 *   permit persons to whom the Software is furnished to do so, subject to
 *   the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included
 *   in all copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 *   EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 *   IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 *   CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 *   TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 *   SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * The KIRK commands, as uOFW's calls use them (sceUtilsBufferCopyWithRange
 * with the buffer as input and output): a 20-byte header -- u32 mode (4
 * encrypt, 5 decrypt), 0, 0, the scramble code (the key slot), the data
 * length -- then the data. Command 4 encrypts the data with AES-128-CBC
 * (zero IV) under the slot's key and leaves it after the header; command 7
 * decrypts it and puts the plain data at the start of the buffer; 5 and 8
 * do the same with the console's own key (slot 256); 14 writes 20 random
 * bytes. AES is the toolkit's own (tools/allegrexrecomp/crypto/aes.c). */

#include "psprecomp/chnnlsv.h"
#include "crypto/aes.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <bcrypt.h>
#  pragma comment(lib, "bcrypt.lib")
#endif

static psp_chnnlsv_keys g_keys;
static int g_ready;

/* uOFW's g_chnnlsv: kirk_buf1 (the 20-byte KIRK header) directly followed by
 * kirk_buf2 (the data), and kirk_buf3 followed by kirk_buf4. */
static uint8_t g_buf12[0x14 + 0x82C];
static uint8_t g_buf34[0x14 + 0x800];
#define KIRK_BUF1 g_buf12
#define KIRK_BUF2 (g_buf12 + 0x14)
#define KIRK_BUF3 g_buf34
#define KIRK_BUF4 (g_buf34 + 0x14)

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* ---- the KIRK engine (the commands chnnlsv uses) ------------------------------------- */

static void host_random(uint8_t *out, uint32_t len) {
    if (g_keys.random) { g_keys.random(out, len); return; }
#ifdef _WIN32
    if (BCryptGenRandom(NULL, out, len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) return;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) { const size_t n = fread(out, 1, len, f); fclose(f); if (n == len) return; }
#endif
    for (uint32_t i = 0; i < len; i++) out[i] = (uint8_t)rand();
}

static int kirk_cbc(int encrypt, uint32_t slot, uint8_t *data, uint32_t len) {
    if (len % 16) return -1;
    if (slot == 256) return g_keys.fuse_cbc ? g_keys.fuse_cbc(encrypt, data, len) : -1;
    uint8_t key[16];
    if (!g_keys.kirk_key || g_keys.kirk_key(slot, key) != 0) return -1;
    aes_ctx a;
    if (aes_init(&a, key, 128) != 0) return -1;
    const uint8_t iv[16] = { 0 };
    if (encrypt) aes_cbc_encrypt(&a, iv, data, data, len);
    else aes_cbc_decrypt(&a, iv, data, data, len);
    memset(&a, 0, sizeof a);
    memset(key, 0, sizeof key);
    return 0;
}

/* sceUtilsBufferCopyWithRange(buf, size + 20, buf, size + 20, cmd) */
static int kirk(uint8_t *buf, int cmd) {
    if (cmd == 14) { host_random(buf, 20); return 0; }
    const uint32_t slot = rd32(buf + 12), len = rd32(buf + 16);
    switch (cmd) {
    case 4: case 5:
        if (kirk_cbc(1, slot, buf + 20, len) != 0) return -1;
        wr32(buf, 5);                                   /* now a decryptable block */
        return 0;
    case 7: case 8:
        if (kirk_cbc(0, slot, buf + 20, len) != 0) return -1;
        memmove(buf, buf + 20, len);                    /* plain data at the start */
        return 0;
    default:
        return -1;
    }
}

static void header(uint8_t *buf, uint32_t mode, uint32_t slot, uint32_t size) {
    wr32(buf, mode); wr32(buf + 4, 0); wr32(buf + 8, 0); wr32(buf + 12, slot); wr32(buf + 16, size);
}
/* uOFW _kirk4 / _kirk7 / _kirk5 / _kirk8 / _kirk14 */
static int kirk4(uint8_t *buf, uint32_t size, uint32_t code) { header(buf, 4, code, size); return kirk(buf, 4) ? (int)PSP_CHNNLSV_ERROR_KIRK_IV_ERROR : 0; }
static int kirk7(uint8_t *buf, uint32_t size, uint32_t code) { header(buf, 5, code, size); return kirk(buf, 7) ? (int)PSP_CHNNLSV_ERROR_KIRK_IV_ERROR : 0; }
static int kirk5(uint8_t *buf, uint32_t size) { header(buf, 4, 256, size); return kirk(buf, 5) ? (int)PSP_CHNNLSV_ERROR_KIRK_IV_FUSE_ERROR : 0; }
static int kirk8(uint8_t *buf, uint32_t size) { header(buf, 5, 256, size); return kirk(buf, 8) ? (int)PSP_CHNNLSV_ERROR_KIRK_IV_FUSE_ERROR : 0; }
static int kirk14(uint8_t *buf) { return kirk(buf, 14) ? (int)PSP_CHNNLSV_ERROR_KIRK_14_ERROR : 0; }

/* uOFW _kirk4Xor: data XORed into the first block, encrypt, the last block back to data */
static int kirk4_xor(uint8_t *buf, uint32_t size, uint8_t data[16], uint32_t code) {
    for (int i = 0; i < 16; i++) buf[20 + i] ^= data[i];
    const int ret = kirk4(buf, size, code);
    if (ret == 0) for (int i = 0; i < 16; i++) data[i] = buf[size + 4 + i];
    return ret;
}

/* uOFW _kirk7Xor: keep the last input block, decrypt, XOR data into the first
 * output block, the kept block to data */
static int kirk7_xor(uint8_t *buf, uint32_t size, uint8_t data[16], uint32_t code) {
    uint8_t block[16];
    for (int i = 0; i < 16; i++) block[i] = buf[size + 4 + i];
    const int ret = kirk7(buf, size, code);
    if (ret == 0) {
        for (int i = 0; i < 16; i++) buf[i] ^= data[i];
        memcpy(data, block, 16);
    }
    return ret;
}

/* ---- keys -------------------------------------------------------------------------- */

static const uint32_t CODES[] = { 3, 4, 5, 12, 13, 14, 16, 17, 18, 83, 87, 100 };
#define NCODES (sizeof CODES / sizeof CODES[0])
static uint8_t g_file_kirk[NCODES][16];
static int g_file_have[NCODES];

static int file_kirk_key(uint32_t code, uint8_t key[16]) {
    for (size_t i = 0; i < NCODES; i++)
        if (CODES[i] == code && g_file_have[i]) { memcpy(key, g_file_kirk[i], 16); return 0; }
    return -1;
}

int psp_chnnlsv_set_keys(const psp_chnnlsv_keys *k) {
    g_keys = *k;
    g_ready = 1;
    return 0;
}

int psp_chnnlsv_ready(void) { return g_ready; }

/* A key value: exactly 32 hex digits (either case), spaces, tabs, ':' and ','
 * between them ignored. The digits are gathered first, then paired. */
static int hex16(const char *s, uint8_t out[16]) {
    static const char DIGITS[] = "0123456789abcdef";
    uint8_t nib[32];
    size_t n = 0;
    for (; *s; s++) {
        if (strchr(" \t\r\n:,", *s)) continue;
        const char *d = strchr(DIGITS, tolower((unsigned char)*s));
        if (!d || n == sizeof nib) return -1;
        nib[n++] = (uint8_t)(d - DIGITS);
    }
    if (n != sizeof nib) return -1;
    for (size_t i = 0; i < 16; i++) out[i] = (uint8_t)(nib[2 * i] * 16 + nib[2 * i + 1]);
    return 0;
}

int psp_chnnlsv_load_key_file(const char *path, char *err, size_t errcap) {
    FILE *f = fopen(path, "r");
    if (!f) { snprintf(err, errcap, "cannot open %s", path); return -1; }
    psp_chnnlsv_keys k;
    memset(&k, 0, sizeof k);
    int have_sd = 0;
    memset(g_file_have, 0, sizeof g_file_have);
    char line[256];
    int ln = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        char *c = strchr(line, '#');
        if (c) *c = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char name[32], tail;
        if (sscanf(line, "%31s", name) != 1) continue;
        /* names this module does not use are skipped */
        unsigned n;
        size_t slot = NCODES;
        const int is_sd = sscanf(name, "sd%u%c", &n, &tail) == 1 && n >= 1 && n <= 6;
        if (!is_sd && sscanf(name, "kirk%u%c", &n, &tail) == 1)
            for (slot = 0; slot < NCODES && CODES[slot] != n; slot++) {}
        if (!is_sd && slot == NCODES) continue;
        uint8_t v[16];
        if (hex16(eq + 1, v) != 0) { snprintf(err, errcap, "%s:%d: %s needs 32 hex digits", path, ln, name); fclose(f); return -1; }
        if (is_sd) { memcpy(k.sd_key[n - 1], v, 16); have_sd |= 1 << (n - 1); }
        else { memcpy(g_file_kirk[slot], v, 16); g_file_have[slot] = 1; }
    }
    fclose(f);
    if (have_sd != 0x3F) { snprintf(err, errcap, "%s: sd1..sd6 are not all given", path); return -1; }
    k.kirk_key = file_kirk_key;
    return psp_chnnlsv_set_keys(&k);
}

#define SD_KEY(n) (g_keys.sd_key[(n) - 1])

/* The hash's scramble code for a mode (uOFW sceSdRemoveValue / GetLastIndex). */
static uint32_t hash_code(uint32_t mode) {
    return mode == 6 ? 17 : mode == 4 ? 13 : mode == 2 ? 5 : mode == 1 ? 3 : mode == 3 ? 12 : 16;
}

/* ---- uOFW _SdCrypt ------------------------------------------------------------------- */

static int sd_crypt(uint8_t *buf, uint8_t *data, uint32_t size, const uint8_t seed[16], uint32_t *counter, uint32_t mode) {
    int ret;
    uint32_t code;
    uint8_t block1[16], block2[16];
    for (int i = 0; i < 16; i++) buf[20 + i] = seed[i];
    if (mode == 6) {
        code = 100;
        for (int i = 0; i < 16; i++) buf[20 + i] ^= SD_KEY(6)[i];
        ret = kirk8(buf, 16);
        for (int i = 0; i < 16; i++) buf[i] ^= SD_KEY(5)[i];
    } else if (mode == 4) {
        code = 87;
        for (int i = 0; i < 16; i++) buf[20 + i] ^= SD_KEY(3)[i];
        ret = kirk8(buf, 16);
        for (int i = 0; i < 16; i++) buf[i] ^= SD_KEY(2)[i];
    } else if (mode == 2) {
        ret = kirk8(buf, 16);
        code = 83;
    } else if (mode == 1) {
        ret = kirk7(buf, 16, 4);
        code = 83;
    } else if (mode == 3) {
        code = 87;
        for (int i = 0; i < 16; i++) buf[20 + i] ^= SD_KEY(3)[i];
        ret = kirk7(buf, 16, 14);
        for (int i = 0; i < 16; i++) buf[i] ^= SD_KEY(2)[i];
    } else {
        code = 100;
        for (int i = 0; i < 16; i++) buf[20 + i] ^= SD_KEY(6)[i];
        ret = kirk7(buf, 16, 18);
        for (int i = 0; i < 16; i++) buf[i] ^= SD_KEY(5)[i];
    }
    if (ret != 0) return ret;

    memcpy(block2, buf, 16);
    const uint32_t c = *counter;
    if (c != 1) {
        memcpy(block1, block2, 12);
        /* as uOFW has it: the counter's low byte minus one, then the upper
         * bytes of (counter - 1) */
        block1[12] = (uint8_t)((c & 0xFF) - 1);
        block1[13] = (uint8_t)((c - 1) >> 8);
        block1[14] = (uint8_t)((c - 1) >> 16);
        block1[15] = (uint8_t)((c - 1) >> 24);
    } else {
        memset(block1, 0, 16);
    }
    for (uint32_t i = 20; i < size + 20; i += 16) {
        memcpy(buf + i, block2, 12);
        wr32(buf + i + 12, *counter);
        (*counter)++;
    }
    ret = kirk7_xor(buf, size, block1, code);
    if (ret == 0) for (uint32_t i = 0; i < size; i++) data[i] ^= buf[i];
    return ret;
}

/* ---- the module's functions -------------------------------------------------------- */

int psp_sd_set_index(psp_sd_index *ctx, int mode) {
    if (!ctx) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ADDR;
    ctx->mode = (uint32_t)mode;
    memset(ctx->data, 0, 16);
    memset(ctx->key, 0, 16);
    ctx->size = 0;
    return 0;
}

int psp_sd_remove_value(psp_sd_index *ctx, const uint8_t *data, uint32_t size) {
    if (!ctx || (!data && size)) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ADDR;
    if (ctx->size > 16) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_SIZE;
    if (ctx->size + size < 17) {                         /* uOFW: still fits the 16-byte block */
        for (uint32_t i = 0; i < size; i++) ctx->key[ctx->size + i] = data[i];
        ctx->size += size;
        return 0;
    }
    const uint32_t code = hash_code(ctx->mode);
    memcpy(KIRK_BUF2, ctx->key, ctx->size);
    uint32_t fill = ctx->size;
    uint32_t keep = (ctx->size + size) & 0xF;
    if (keep == 0) keep = 16;
    ctx->size = keep;
    const uint32_t take = size - keep;                   /* the rest is kept for the next call */
    memcpy(ctx->key, data + take, keep);
    int ret = 0;
    for (uint32_t i = 0; i < take; i++) {
        if (fill == 2048) {
            ret = kirk4_xor(KIRK_BUF1, 2048, ctx->data, code);
            if (ret != 0) return ret;
            fill = 0;
        }
        KIRK_BUF2[fill++] = data[i];
    }
    if (fill != 0) ret = kirk4_xor(KIRK_BUF1, fill, ctx->data, code);
    return ret;
}

/* one step of the CMAC-style subkey: shift left by one bit, 0x87 folded in */
static void shift1(uint8_t b[16]) {
    const uint8_t x = (b[0] & 0x80) ? 0x87 : 0;
    for (int i = 0; i < 15; i++) b[i] = (uint8_t)(b[i] << 1 | b[i + 1] >> 7);
    b[15] = (uint8_t)((b[15] << 1) ^ x);
}

int psp_sd_get_last_index(psp_sd_index *ctx, uint8_t hash[16], const uint8_t *key) {
    if (!ctx || !hash) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ADDR;
    if (ctx->size > 16) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_SIZE;
    const uint32_t code = hash_code(ctx->mode);
    uint8_t block1[16], block2[16];
    memset(KIRK_BUF2, 0, 16);
    int ret = kirk4(KIRK_BUF1, 16, code);
    if (ret != 0) return ret;
    memcpy(block1, KIRK_BUF2, 16);
    shift1(block1);
    if (ctx->size != 16) {
        shift1(block1);
        ctx->key[ctx->size] = 0x80;
        for (uint32_t i = ctx->size + 1; i < 16; i++) ctx->key[i] = 0;
    }
    for (int i = 0; i < 16; i++) ctx->key[i] ^= block1[i];
    memcpy(KIRK_BUF2, ctx->key, 16);
    memcpy(block2, ctx->data, 16);
    ret = kirk4_xor(KIRK_BUF1, 16, block2, code);
    if (ret != 0) return ret;
    if (ctx->mode == 3 || ctx->mode == 4) for (int i = 0; i < 16; i++) block2[i] ^= SD_KEY(1)[i];
    else if (ctx->mode == 5 || ctx->mode == 6) for (int i = 0; i < 16; i++) block2[i] ^= SD_KEY(4)[i];
    if (ctx->mode == 2 || ctx->mode == 4 || ctx->mode == 6) {
        memcpy(KIRK_BUF2, block2, 16);
        ret = kirk5(KIRK_BUF1, 16);
        if (ret != 0) return ret;
        ret = kirk4(KIRK_BUF1, 16, code);
        if (ret != 0) return ret;
        memcpy(block2, KIRK_BUF2, 16);
    }
    if (key) {
        for (int i = 0; i < 16; i++) block2[i] ^= key[i];
        memcpy(KIRK_BUF2, block2, 16);
        ret = kirk4(KIRK_BUF1, 16, code);
        if (ret != 0) return ret;
        memcpy(block2, KIRK_BUF2, 16);
    }
    memcpy(hash, block2, 16);
    memset(ctx, 0, sizeof *ctx);
    return 0;
}

int psp_sd_create_list(psp_sd_list *ctx, int mode, int gen_mode, uint8_t data[16], const uint8_t *key) {
    if (!ctx || !data) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ADDR;
    ctx->mode = (uint32_t)mode;
    ctx->counter = 1;
    int ret = 0;
    if (gen_mode == 2) {
        memcpy(ctx->data, data, 16);
        if (key) for (int i = 0; i < 16; i++) ctx->data[i] ^= key[i];
    } else if (gen_mode == 1) {
        ret = kirk14(KIRK_BUF3);
        if (ret != 0) return ret;
        for (int i = 15; i >= 0; i--) KIRK_BUF4[i] = KIRK_BUF3[i];
        for (int i = 12; i < 16; i++) KIRK_BUF4[i] = 0;
        if (mode == 6) {
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(5)[i];
            ret = kirk5(KIRK_BUF3, 16);
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(6)[i];
        } else if (mode == 4) {
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(2)[i];
            ret = kirk5(KIRK_BUF3, 16);
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(3)[i];
        } else if (mode == 2) {
            ret = kirk5(KIRK_BUF4, 16);                    /* as uOFW: kirk_buf4 as the header, unlike */
        } else if (mode == 1) {                            /* the other modes (kirk_buf3) */
            ret = kirk4(KIRK_BUF4, 16, 4);
        } else if (mode == 3) {
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(2)[i];
            ret = kirk4(KIRK_BUF3, 16, 14);
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(3)[i];
        } else {
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(5)[i];
            ret = kirk4(KIRK_BUF3, 16, 18);
            for (int i = 0; i < 16; i++) KIRK_BUF4[i] ^= SD_KEY(6)[i];
        }
        if (ret != 0) return ret;
        memcpy(ctx->data, KIRK_BUF4, 16);
        memcpy(data, KIRK_BUF4, 16);
        if (key) for (int i = 0; i < 16; i++) ctx->data[i] ^= key[i];
    }
    return ret;
}

int psp_sd_set_member(psp_sd_list *ctx, uint8_t *data, uint32_t size) {
    if (!ctx || (!data && size)) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ADDR;
    if (size == 0) return 0;
    if (size & 0xF) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ALIGNMENT_SIZE;
    uint32_t done = 0;
    int ret = 0;
    while (size >= 2048) {
        ret = sd_crypt(KIRK_BUF3, data + done, 2048, ctx->data, &ctx->counter, ctx->mode);
        if (ret != 0) return ret;
        size -= 2048;
        done += 2048;
    }
    if (size) ret = sd_crypt(KIRK_BUF3, data + done, size, ctx->data, &ctx->counter, ctx->mode);
    return ret;
}

int psp_sd_clean_list(psp_sd_list *ctx) {
    if (!ctx) return (int)PSP_CHNNLSV_ERROR_ILLEGAL_ADDR;
    memset(ctx, 0, sizeof *ctx);
    return 0;
}
