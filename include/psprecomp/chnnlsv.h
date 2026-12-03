/* psprecomp -- the PSP's save-data cipher (the firmware's sceChnnlsv) and
 * the KIRK commands it relies on.
 *
 * Written from uOFW's reimplementation of the sceChnnlsv module
 * (https://github.com/uofw/uofw, src/kd/chnnlsv/chnnlsv.c and chnnlsv.h at
 * 28306bb5bd4f; MIT, Copyright (c) 2011, 2012 The uOFW team -- the full
 * notice is in src/hle/chnnlsv.c and THIRD_PARTY.md). uOFW credits Hykem
 * for most of the information.
 *
 * No key material is carried here. The six chnnlsv keys and the KIRK AES
 * keys (one per scramble code) come from the host, normally from a key file
 * the user provides (psp_chnnlsv_load_key_file). The console-unique KIRK
 * commands (5, 8) need a key no emulator has: the modes that use them fail
 * unless the host supplies them.
 *
 * The functions keep the firmware's names in their comments and its
 * semantics: modes 1..6 pick the KIRK keys and scramble codes. Which calls
 * the savedata utility makes, in which order and with which mode, is not
 * part of this module. */
#ifndef PSPRECOMP_CHNNLSV_H
#define PSPRECOMP_CHNNLSV_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The firmware's two contexts (uOFW SceSdCtx1 / SceSdCtx2). */
typedef struct { uint32_t mode, counter; uint8_t data[16]; } psp_sd_list;              /* cipher */
typedef struct { uint32_t mode; uint8_t data[16], key[16]; uint32_t size; } psp_sd_index;  /* hash */

typedef struct {
    uint8_t sd_key[6][16];                /* the chnnlsv keys 1..6 at [0..5] */
    /* the KIRK command 4 / 7 AES key for a scramble code: 0 if known */
    int   (*kirk_key)(uint32_t scramble_code, uint8_t key[16]);
    /* KIRK commands 5 / 8 (the console's own key): AES-CBC, zero IV, in place;
     * encrypt nonzero for 5. NULL: unavailable (those modes fail). */
    int   (*fuse_cbc)(int encrypt, uint8_t *data, uint32_t len);
    /* KIRK command 14 (random bytes); NULL: the host's random source. */
    void  (*random)(uint8_t *out, uint32_t len);
} psp_chnnlsv_keys;

/* The keys to use (copied). Returns 0. */
int psp_chnnlsv_set_keys(const psp_chnnlsv_keys *k);
/* Reads a key file: lines "sd1 = <32 hex digits>" .. "sd6", and
 * "kirk<code> = <32 hex digits>" for each scramble code (decimal: kirk3,
 * kirk4, kirk5, kirk12, kirk13, kirk14, kirk16, kirk17, kirk18, kirk83,
 * kirk87, kirk100); '#' starts a comment, whitespace, ':' and ',' inside a
 * value are ignored, and other names (the recompiler's entries in the same
 * file) are skipped. 0 on success, else -1 with a reason in err. */
int psp_chnnlsv_load_key_file(const char *path, char *err, size_t errcap);
/* Nonzero once keys are set. */
int psp_chnnlsv_ready(void);

/* sceSdSetIndex: start a hash in `mode`. */
int psp_sd_set_index(psp_sd_index *ctx, int mode);
/* sceSdRemoveValue: feed data to the hash. */
int psp_sd_remove_value(psp_sd_index *ctx, const uint8_t *data, uint32_t size);
/* sceSdGetLastIndex: finish the hash into hash[16] (key[16] mixed in when
 * not NULL); the context is cleared. */
int psp_sd_get_last_index(psp_sd_index *ctx, uint8_t hash[16], const uint8_t *key);
/* sceSdCreateList: start the cipher. gen_mode 1 makes a new 16-byte seed into
 * data (encrypting), 2 takes the seed from data (decrypting); key[16] is
 * mixed in when not NULL. */
int psp_sd_create_list(psp_sd_list *ctx, int mode, int gen_mode, uint8_t data[16], const uint8_t *key);
/* sceSdSetMember: en/decrypt data in place (size a multiple of 16). */
int psp_sd_set_member(psp_sd_list *ctx, uint8_t *data, uint32_t size);
/* sceSdCleanList: clear the cipher context. */
int psp_sd_clean_list(psp_sd_list *ctx);

/* The firmware's error codes (uOFW chnnlsv.h). */
#define PSP_CHNNLSV_ERROR_ILLEGAL_SIZE           0xFFFFFBFEu
#define PSP_CHNNLSV_ERROR_ILLEGAL_ALIGNMENT_SIZE 0xFFFFFBFFu
#define PSP_CHNNLSV_ERROR_KIRK_14_ERROR          0xFFFFFEFBu
#define PSP_CHNNLSV_ERROR_ILLEGAL_ADDR           0xFFFFFEFDu
#define PSP_CHNNLSV_ERROR_KIRK_IV_FUSE_ERROR     0xFFFFFEFEu
#define PSP_CHNNLSV_ERROR_KIRK_IV_ERROR          0xFFFFFEFFu

#ifdef __cplusplus
}
#endif

#endif /* PSPRECOMP_CHNNLSV_H */
