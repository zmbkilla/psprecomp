/* psprecomp -- savedata encryption: the psp_savedata_crypto provider that
 * src/hle/utility.c uses, on top of the save-data cipher in chnnlsv.c.
 *
 * The steps -- the order of the sceChnnlsv calls, the 16-byte IV in front of
 * the data file, the file hash in PARAM.SFO's SAVEDATA_FILE_LIST entry, and
 * the SAVEDATA_PARAMS hashes with their flags -- are written from pspsdk's
 * savedata samples (https://github.com/pspdev/pspsdk,
 * src/samples/savedata/encrypt/encrypt.c and hash.c, decrypt/decrypt.c),
 * which ran on a PSP and called the firmware's own sceChnnlsv. pspsdk's
 * licence, which applies to the parts derived from them:
 *
 *   Copyright (c) 2005 Jim Paris <jim@jtan.com>
 *   Copyright (c) 2005 psp123
 *   (pspsdk: Copyright (c) 2005 adresd, Marcus R. Brown, James Forshaw,
 *   John Kelley, Jesper Svennevid. All rights reserved.)
 *
 *   Redistribution and use in source and binary forms, with or without
 *   modification, are permitted provided that the following conditions
 *   are met:
 *   1. Redistributions of source code must retain the above copyright
 *      notice, this list of conditions and the following disclaimer.
 *   2. Redistributions in binary form must reproduce the above copyright
 *      notice, this list of conditions and the following disclaimer in the
 *      documentation and/or other materials provided with the distribution.
 *   3. The names of the authors may not be used to endorse or promote products
 *      derived from this software without specific prior written permission.
 *
 *   THIS SOFTWARE IS PROVIDED BY THE AUTHORS ``AS IS'' AND ANY EXPRESS OR
 *   IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 *   OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 *   IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 *   INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 *   NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 *   DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 *   THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 *   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 *   THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * What the samples cover, and so what is written here: the format with
 * modes 1 (no key) and 3 (the game's key). Mode 5, the newer format
 * (SAVEDATA_PARAMS flags 0x41), is decrypted the same way -- the cipher is
 * uOFW's mode 5, and the file hash checks the result -- but it is not
 * written: which SAVEDATA_PARAMS hashes it carries, and with which hash
 * modes, is not known here.
 *
 * The "11D0" hash (SAVEDATA_PARAMS +0x20) uses hash mode 2 or 4, which need
 * the console's own key (KIRK commands 5 / 8, see chnnlsv.c). Without it that
 * slot is left zero; the others do not depend on it. */

#include "psprecomp/hle.h"
#include "psprecomp/chnnlsv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SC_UNSUPPORTED 1                  /* the mode is not written (see above) */

static uint32_t align16(uint32_t v) { return (v + 15u) & ~15u; }

static int known_mode(int mode) { return mode == 1 || mode == 3 || mode == 5; }

/* The file hash of an encrypted data file (IV + ciphertext, zero-padded to 16):
 * sceSdSetIndex, sceSdRemoveValue over all of it, sceSdGetLastIndex with the key. */
static int file_hash(int mode, const uint8_t *file, uint32_t aligned_len, const uint8_t *key, uint8_t hash[16]) {
    psp_sd_index h;
    if (psp_sd_set_index(&h, mode) != 0) return -1;
    if (psp_sd_remove_value(&h, file, 16) != 0) return -1;
    if (psp_sd_remove_value(&h, file + 16, aligned_len) != 0) return -1;
    return psp_sd_get_last_index(&h, hash, key) != 0 ? -1 : 0;
}

/* decrypt.c's decrypt_data: the IV starts the cipher, the hash covers IV and
 * ciphertext, the plain data follows the IV. */
static int sc_decrypt(int mode, const uint8_t *file, uint32_t file_len, const uint8_t *key,
                      const uint8_t *expected_hash, uint8_t **out, uint32_t *out_len) {
    *out = NULL;
    *out_len = 0;
    if (!known_mode(mode) || file_len <= 16 || !psp_chnnlsv_ready()) return -1;
    if (mode > 1 && !key) return -1;
    const uint32_t len = file_len - 16, aligned = align16(len);
    uint8_t *buf = (uint8_t *)calloc(1, 16 + aligned);
    if (!buf) return -1;
    memcpy(buf, file, file_len);
    if (expected_hash) {
        uint8_t hash[16];
        if (file_hash(mode, buf, aligned, key, hash) != 0 || memcmp(hash, expected_hash, 16) != 0) {
            free(buf);
            return -1;
        }
    }
    psp_sd_list c;
    uint8_t iv[16];
    memcpy(iv, buf, 16);
    if (psp_sd_create_list(&c, mode, 2, iv, key) != 0 || psp_sd_set_member(&c, buf + 16, aligned) != 0) {
        free(buf);
        return -1;
    }
    psp_sd_clean_list(&c);
    memmove(buf, buf + 16, len);
    *out = buf;
    *out_len = len;
    return 0;
}

/* encrypt.c's encrypt_data: a new IV in front, the data encrypted after it,
 * the ciphertext's padding cleared, then the file hash over IV and ciphertext. */
static int sc_encrypt(int mode, const uint8_t *plain, uint32_t len, const uint8_t *key,
                      uint8_t **out, uint32_t *out_len, uint8_t hash[16]) {
    *out = NULL;
    *out_len = 0;
    if (mode != 1 && mode != 3) return SC_UNSUPPORTED;
    if (!psp_chnnlsv_ready() || (mode == 3 && !key)) return -1;
    const uint32_t aligned = align16(len);
    uint8_t *buf = (uint8_t *)calloc(1, 16 + aligned);
    if (!buf) return -1;
    memcpy(buf + 16, plain, len);
    psp_sd_list c;
    if (psp_sd_create_list(&c, mode, 1, buf, key) != 0 || psp_sd_set_member(&c, buf + 16, aligned) != 0) {
        free(buf);
        return -1;
    }
    psp_sd_clean_list(&c);
    memset(buf + 16 + len, 0, aligned - len);
    if (file_hash(mode, buf, aligned, key, hash) != 0) { free(buf); return -1; }
    *out = buf;
    *out_len = 16 + len;
    return 0;
}

/* hash.c's build_hash: one hash of the whole (zero-padded) PARAM.SFO, no key. */
static int sfo_one(uint8_t out[16], const uint8_t *sfo, uint32_t aligned, int hash_mode) {
    psp_sd_index h;
    memset(out, 0, 16);
    if (psp_sd_set_index(&h, hash_mode) != 0) return -1;
    if (psp_sd_remove_value(&h, sfo, aligned) != 0) return -1;
    return psp_sd_get_last_index(&h, out, NULL) != 0 ? -1 : 0;
}

/* hash.c's update_hashes, the file hash already in SAVEDATA_FILE_LIST: with
 * SAVEDATA_PARAMS cleared, the 11D0 hash at +0x20 (flag 0x01); for mode 3
 * flag 0x20 and the 1220 hash at +0x70; then the 11C0 hash at +0x10. Each
 * hash covers the file as it stands at that step. sfo must be zero-padded to
 * a multiple of 16 past sfo_size. */
static int sc_sfo_hash(uint8_t *sfo, uint32_t sfo_size, uint32_t params_off, int mode) {
    if (mode != 1 && mode != 3) return SC_UNSUPPORTED;
    if (!psp_chnnlsv_ready() || params_off + 0x80 > sfo_size) return -1;
    const uint32_t aligned = align16(sfo_size);
    uint8_t *params = sfo + params_off, h[16];
    memset(params, 0, 0x80);
    if (sfo_one(h, sfo, aligned, mode == 3 ? 4 : 2) == 0) memcpy(params + 0x20, h, 16);
    params[0] |= 0x01;
    if (mode == 3) {
        params[0] |= 0x20;
        if (sfo_one(h, sfo, aligned, 3) != 0) return -1;
        memcpy(params + 0x70, h, 16);
    }
    if (sfo_one(h, sfo, aligned, 1) != 0) return -1;
    memcpy(params + 0x10, h, 16);
    return 0;
}

static const psp_savedata_crypto CHNNLSV = { sc_decrypt, sc_encrypt, sc_sfo_hash };

const psp_savedata_crypto *psp_savedata_chnnlsv(void) { return &CHNNLSV; }
