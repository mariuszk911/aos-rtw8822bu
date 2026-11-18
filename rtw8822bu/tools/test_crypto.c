/*
 * Host-side test of src/crypto.c against published test vectors.
 *   cc -DRTW_HOST_TEST -Isrc -o build/test_crypto tools/test_crypto.c src/crypto.c && build/test_crypto
 */
#include <stdio.h>
#include <string.h>
#include "crypto.h"

static int fails;

static void hex(const char *s, UBYTE *out, ULONG *len)
{
    ULONG n = 0;
    unsigned v;

    while(*s)
    {
        if(*s == ' ') { s++; continue; }
        sscanf(s, "%2x", &v);
        out[n++] = (UBYTE) v;
        s += 2;
    }
    if(len) *len = n;
}

static void check(const char *name, const UBYTE *got, const char *want_hex)
{
    UBYTE want[128];
    ULONG n;

    hex(want_hex, want, &n);
    if(memcmp(got, want, n))
    {
        ULONG i;
        printf("FAIL %s\n  got  ", name);
        for(i = 0; i < n; i++) printf("%02x", got[i]);
        printf("\n  want %s\n", want_hex);
        fails++;
    } else {
        printf("ok   %s\n", name);
    }
}

int main(void)
{
    UBYTE out[128], key[64], buf[128];
    ULONG n;
    struct Sha1 s;
    struct Aes128 a;

    /* FIPS 180-1 */
    sha1_init(&s); sha1_update(&s, (const UBYTE *) "abc", 3); sha1_final(&s, out);
    check("SHA-1 abc", out, "a9993e364706816aba3e25717850c26c9cd0d89d");
    sha1_init(&s);
    sha1_update(&s, (const UBYTE *) "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56);
    sha1_final(&s, out);
    check("SHA-1 448 bit", out, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");

    /* RFC 2202 */
    memset(key, 0x0b, 20);
    hmac_sha1(key, 20, (const UBYTE *) "Hi There", 8, out);
    check("HMAC-SHA1 case 1", out, "b617318655057264e28bc0b6fb378c8ef146be00");
    hmac_sha1((const UBYTE *) "Jefe", 4, (const UBYTE *) "what do ya want for nothing?", 28, out);
    check("HMAC-SHA1 case 2", out, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
    {
        UBYTE k80[80];
        memset(k80, 0xaa, 80);
        hmac_sha1(k80, 80, (const UBYTE *) "Test Using Larger Than Block-Size Key - Hash Key First", 54, out);
        check("HMAC-SHA1 case 6", out, "aa4ae5e15272d00e95705637ce8a3b55ed402112");
    }

    /* IEEE 802.11i-2004 H.4.1 */
    wpa_pbkdf2("password", (const UBYTE *) "IEEE", 4, out);
    check("PBKDF2 password/IEEE", out, "f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e");
    wpa_pbkdf2("ThisIsAPassword", (const UBYTE *) "ThisIsASSID", 11, out);
    check("PBKDF2 ThisIsAPassword", out, "0dc0d6eb90555ed6419756b9a15ec3e3209b63df707dd508d14581f8982721af");

    /* IEEE 802.11i-2004 H.3 */
    memset(key, 0x0b, 20);
    wpa_prf(key, 20, "prefix", (const UBYTE *) "Hi There", 8, out, 64);
    check("PRF-512 test 1", out,
          "bcd4c650b30b9684951829e0d75f9d54b862175ed9f00606e17d8da35402ffee"
          "75df78c3d31e0f889f012120c0862beb67753e7439ae242edb8373698356cf5a");

    /* FIPS 197 C.1 */
    hex("000102030405060708090a0b0c0d0e0f", key, NULL);
    hex("00112233445566778899aabbccddeeff", buf, NULL);
    aes128_setkey(&a, key);
    aes128_encrypt(&a, buf, out);
    check("AES-128 encrypt", out, "69c4e0d86a7b0430d8cdb78070b4c55a");
    aes128_decrypt(&a, out, out);
    check("AES-128 decrypt", out, "00112233445566778899aabbccddeeff");

    /* RFC 3394 4.1 */
    hex("1FA68B0A8112B447AEF34BD8FB5A7B829D3E862371D2CFE5", buf, &n);
    if(!aes_unwrap(key, buf, n, out))
    {
        printf("FAIL key unwrap integrity\n");
        fails++;
    }
    check("AES key unwrap", out, "00112233445566778899AABBCCDDEEFF");
    buf[3] ^= 1;
    if(aes_unwrap(key, buf, n, out))
    {
        printf("FAIL key unwrap accepted corrupted input\n");
        fails++;
    } else {
        printf("ok   key unwrap rejects corruption\n");
    }

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
