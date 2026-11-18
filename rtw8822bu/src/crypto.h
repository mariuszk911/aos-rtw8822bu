#ifndef RTW_CRYPTO_H
#define RTW_CRYPTO_H

/*
 * WPA2-PSK primitives: SHA-1, HMAC-SHA1, PBKDF2 (passphrase -> PMK),
 * IEEE 802.11 PRF, AES-128 and RFC 3394 key unwrap.
 * Byte oriented and endian independent, so tools/test_crypto.c can run
 * the same file on the build host against the published test vectors.
 */

#ifdef RTW_HOST_TEST
#include <stdint.h>
typedef uint8_t  UBYTE;
typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef int      BOOL;
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#else
#include <exec/types.h>
#endif

#define SHA1_LEN 20

struct Sha1
{
    ULONG h[5];
    ULONG total;            /* bytes hashed so far (messages < 512 MB) */
    UBYTE buf[64];
    UWORD used;
};

void sha1_init(struct Sha1 *s);
void sha1_update(struct Sha1 *s, const UBYTE *data, ULONG len);
void sha1_final(struct Sha1 *s, UBYTE out[SHA1_LEN]);

void hmac_sha1(const UBYTE *key, ULONG keylen, const UBYTE *data, ULONG len, UBYTE out[SHA1_LEN]);
/* several data pieces, NULL-terminated pointer list with lengths */
void hmac_sha1_v(const UBYTE *key, ULONG keylen, const UBYTE **data, const ULONG *len, UBYTE out[SHA1_LEN]);

/* PMK = PBKDF2-HMAC-SHA1(passphrase, ssid, 4096, 32) */
void wpa_pbkdf2(const char *pass, const UBYTE *ssid, ULONG ssidlen, UBYTE pmk[32]);

/* IEEE 802.11 PRF-n: HMAC-SHA1(key, label || 0 || data || i) */
void wpa_prf(const UBYTE *key, ULONG keylen, const char *label,
             const UBYTE *data, ULONG datalen, UBYTE *out, ULONG outlen);

struct Aes128
{
    UBYTE rk[176];          /* expanded key, 11 round keys */
};

void aes128_setkey(struct Aes128 *a, const UBYTE key[16]);
void aes128_encrypt(const struct Aes128 *a, const UBYTE in[16], UBYTE out[16]);
void aes128_decrypt(const struct Aes128 *a, const UBYTE in[16], UBYTE out[16]);

/* RFC 3394 AES key unwrap: in = n+1 64-bit blocks, out = n blocks.
   FALSE if the integrity check fails. */
BOOL aes_unwrap(const UBYTE kek[16], const UBYTE *in, ULONG inlen, UBYTE *out);

#endif
