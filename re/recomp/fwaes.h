/* Small portable AES (FIPS-197) for the firmware extraction (fwextract.c): AES-128/192/256 block cipher, CBC decrypt and
 * CTR. Byte-oriented and table-based, no dependencies; not constant time (it only ever decrypts public firmware). */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { uint8_t rk[15 * 16]; int rounds; } fw_aes_t;

/* bits: 128, 192 or 256. 0 ok, -1 bad key size. */
int  fw_aes_setkey(fw_aes_t *a, const uint8_t *key, int bits);
void fw_aes_encrypt_block(const fw_aes_t *a, const uint8_t in[16], uint8_t out[16]);   /* in and out may be the same */
void fw_aes_decrypt_block(const fw_aes_t *a, const uint8_t in[16], uint8_t out[16]);

/* CBC decrypt in place; n must be a multiple of 16. 0 ok, -1 bad key size or length. */
int  fw_aes_cbc_decrypt(const uint8_t *key, int bits, const uint8_t iv[16], uint8_t *d, size_t n);
/* CTR in place (encrypt = decrypt); the 128-bit counter block starts as iv and counts up big-endian. 0 ok, -1 bad key size. */
int  fw_aes_ctr(const uint8_t *key, int bits, const uint8_t iv[16], uint8_t *d, size_t n);
