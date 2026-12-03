/* Savedata encryption tests (src/hle/savecrypt.c on src/hle/chnnlsv.c).
 *
 * Synthetic keys only: every chnnlsv and KIRK key here is made up, so these
 * tests prove the steps are consistent -- what is encrypted decrypts, the
 * file hash catches a wrong key or a changed byte, the PARAM.SFO hashes land
 * where pspsdk's savedata samples put them -- not that the output matches a
 * PSP's. That needs the real keys and a save made on hardware. */

#include "psprecomp/hle.h"
#include "psprecomp/chnnlsv.h"

#include <stdio.h>
#include <stdlib.h>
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

/* Made-up keys: byte i of the key for scramble code c is (c * 7 + i * 13) & 0xFF. */
static int fake_kirk_key(uint32_t code, uint8_t key[16]) {
    for (int i = 0; i < 16; i++) key[i] = (uint8_t)(code * 7 + i * 13);
    return 0;
}

static uint32_t g_seed = 1;
static void fake_random(uint8_t *out, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) { g_seed = g_seed * 1103515245u + 12345u; out[i] = (uint8_t)(g_seed >> 16); }
}

/* A stand-in for the console's own key (KIRK 5 / 8): XOR with a constant. */
static int fake_fuse(int encrypt, uint8_t *data, uint32_t len) {
    (void)encrypt;
    for (uint32_t i = 0; i < len; i++) data[i] ^= 0x5A;
    return 0;
}

static void set_keys(int with_fuse) {
    psp_chnnlsv_keys k;
    memset(&k, 0, sizeof k);
    for (int n = 0; n < 6; n++)
        for (int i = 0; i < 16; i++) k.sd_key[n][i] = (uint8_t)(0x11 * (n + 1) + i);
    k.kirk_key = fake_kirk_key;
    k.random = fake_random;
    k.fuse_cbc = with_fuse ? fake_fuse : NULL;
    psp_chnnlsv_set_keys(&k);
}

static const uint8_t GAME_KEY[16] = { 0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE,
                                      0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF };

static void test_round_trip(void) {
    const psp_savedata_crypto *c = psp_savedata_chnnlsv();
    /* 301352 bytes: PSP2i's SAVEDATA.BIN, not a multiple of 16 */
    static const uint32_t LENS[] = { 1, 15, 16, 17, 2048, 2049, 4096 + 3, 301352 };
    for (int mode = 1; mode <= 3; mode += 2) {
        const uint8_t *key = mode == 3 ? GAME_KEY : NULL;
        for (size_t t = 0; t < sizeof LENS / sizeof LENS[0]; t++) {
            const uint32_t len = LENS[t];
            uint8_t *plain = (uint8_t *)malloc(len), *enc = NULL, *back = NULL, hash[16];
            uint32_t elen = 0, blen = 0;
            for (uint32_t i = 0; i < len; i++) plain[i] = (uint8_t)(i * 31 + len);
            CHECK(c->encrypt(mode, plain, len, key, &enc, &elen, hash) == 0, "mode %d, %u bytes: encrypt", mode, len);
            CHECK(elen == len + 16, "mode %d, %u bytes: 16-byte IV in front (%u)", mode, len, elen);
            CHECK(enc && memcmp(enc + 16, plain, len < 16 ? len : 16) != 0, "mode %d, %u bytes: the data is changed", mode, len);
            CHECK(c->decrypt(mode, enc, elen, key, hash, &back, &blen) == 0, "mode %d, %u bytes: decrypt with the file hash", mode, len);
            CHECK(back && blen == len && memcmp(back, plain, len) == 0, "mode %d, %u bytes: round trip", mode, len);
            free(back); back = NULL;

            /* a changed byte, and for mode 3 another key, fail the file hash */
            enc[16 + len / 2] ^= 1;
            CHECK(c->decrypt(mode, enc, elen, key, hash, &back, &blen) != 0, "mode %d, %u bytes: a changed byte fails the hash", mode, len);
            free(back); back = NULL;
            enc[16 + len / 2] ^= 1;
            if (mode == 3) {
                uint8_t other[16];
                memcpy(other, GAME_KEY, 16);
                other[0] ^= 1;
                CHECK(c->decrypt(mode, enc, elen, other, hash, &back, &blen) != 0, "mode 3, %u bytes: another key fails the hash", len);
                free(back); back = NULL;
                CHECK(c->decrypt(mode, enc, elen, NULL, NULL, &back, &blen) != 0, "mode 3 needs the key");
                free(back); back = NULL;
            }
            free(plain);
            free(enc);
        }
    }
    uint8_t *enc = NULL, hash[16], one = 0;
    uint32_t elen = 0;
    CHECK(c->encrypt(5, &one, 1, GAME_KEY, &enc, &elen, hash) == 1, "mode 5 is not written");
    free(enc);
}

/* PARAM.SFO hashes: the slots and flags pspsdk's samples use. */
static void test_sfo_hash(void) {
    const psp_savedata_crypto *c = psp_savedata_chnnlsv();
    enum { SIZE = 0x1330, PARAMS = 0x11B0 };
    static uint8_t sfo[SIZE + 16], again[SIZE + 16];
    static const uint8_t zero[16];
    for (uint32_t i = 0; i < SIZE; i++) sfo[i] = (uint8_t)(i * 7);

    set_keys(0);
    CHECK(c->sfo_hash(sfo, SIZE, PARAMS, 1) == 0, "mode 1: hashed");
    CHECK(sfo[PARAMS] == 0x01, "mode 1: flags 0x01 (%#x)", sfo[PARAMS]);
    CHECK(memcmp(sfo + PARAMS + 0x10, zero, 16) != 0, "mode 1: the 11C0 hash at +0x10");
    CHECK(memcmp(sfo + PARAMS + 0x20, zero, 16) == 0, "mode 1: +0x20 empty without the console key");
    CHECK(memcmp(sfo + PARAMS + 0x70, zero, 16) == 0, "mode 1: no 1220 hash");
    memcpy(again, sfo, sizeof sfo);
    CHECK(c->sfo_hash(again, SIZE, PARAMS, 1) == 0 && memcmp(again, sfo, sizeof sfo) == 0, "mode 1: the same file hashes the same");

    CHECK(c->sfo_hash(sfo, SIZE, PARAMS, 3) == 0, "mode 3: hashed");
    CHECK(sfo[PARAMS] == 0x21, "mode 3: flags 0x21 (%#x)", sfo[PARAMS]);
    CHECK(memcmp(sfo + PARAMS + 0x70, zero, 16) != 0, "mode 3: the 1220 hash at +0x70");
    CHECK(memcmp(sfo + PARAMS + 0x10, again + PARAMS + 0x10, 16) != 0, "mode 3: the 11C0 hash covers the new flags");
    sfo[100] ^= 1;
    memcpy(again, sfo, sizeof sfo);
    CHECK(c->sfo_hash(again, SIZE, PARAMS, 3) == 0, "mode 3: hashed again");
    sfo[100] ^= 1;
    c->sfo_hash(sfo, SIZE, PARAMS, 3);
    CHECK(memcmp(again + PARAMS + 0x10, sfo + PARAMS + 0x10, 16) != 0, "mode 3: a changed byte changes the 11C0 hash");

    set_keys(1);
    CHECK(c->sfo_hash(sfo, SIZE, PARAMS, 3) == 0, "mode 3 with the console key: hashed");
    CHECK(memcmp(sfo + PARAMS + 0x20, zero, 16) != 0, "with the console key: the 11D0 hash at +0x20");
    CHECK(c->sfo_hash(sfo, SIZE, PARAMS, 5) == 1, "mode 5 is not written");
    set_keys(0);
}

/* The hash is streamed: fed in pieces (as the samples feed IV and data) or
 * whole, it is the same. */
static void test_hash_pieces(void) {
    static uint8_t buf[16 + 4096];
    for (uint32_t i = 0; i < sizeof buf; i++) buf[i] = (uint8_t)(i * 5 + 3);
    for (int mode = 1; mode <= 5; mode += 2) {
        uint8_t a[16], b[16];
        psp_sd_index h;
        psp_sd_set_index(&h, mode);
        psp_sd_remove_value(&h, buf, sizeof buf);
        psp_sd_get_last_index(&h, a, mode > 1 ? GAME_KEY : NULL);
        psp_sd_set_index(&h, mode);
        psp_sd_remove_value(&h, buf, 16);
        psp_sd_remove_value(&h, buf + 16, 2048);
        psp_sd_remove_value(&h, buf + 16 + 2048, sizeof buf - 16 - 2048);
        psp_sd_get_last_index(&h, b, mode > 1 ? GAME_KEY : NULL);
        CHECK(!memcmp(a, b, 16), "mode %d: the hash fed in pieces equals the hash fed whole", mode);
    }
}

/* The key file is shared with the recompiler: its names are skipped. */
static void test_key_file(void) {
    const char *path = "test_savecrypt_keys.txt";
    FILE *f = fopen(path, "w");
    if (!f) { CHECK(0, "cannot write %s", path); return; }
    fprintf(f, "# a test file: made-up values\nkirk1 = 00112233445566778899aabbccddeeff\nprx.C0CB167C = 00\n");
    for (int n = 1; n <= 6; n++) fprintf(f, "sd%d = 0011:2233 4455,6677 8899aabb ccddeeff\n", n);
    fprintf(f, "kirk4 = 0123456789abcdef0123456789abcdef\n");
    fclose(f);
    char err[256] = "";
    CHECK(psp_chnnlsv_load_key_file(path, err, sizeof err) == 0, "a full key file loads (%s)", err);
    f = fopen(path, "w");
    fprintf(f, "sd1 = 00112233445566778899aabbccddeeff\n");
    fclose(f);
    CHECK(psp_chnnlsv_load_key_file(path, err, sizeof err) != 0, "sd2..sd6 missing is refused");
    remove(path);
    set_keys(0);
}

int main(void) {
    set_keys(0);
    test_round_trip();
    test_sfo_hash();
    test_hash_pieces();
    test_key_file();
    if (failures) { printf("test_savecrypt: %d failed\n", failures); return 1; }
    printf("test_savecrypt: all passed\n");
    return 0;
}
