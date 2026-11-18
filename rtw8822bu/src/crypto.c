/*
 * WPA2-PSK primitives (see crypto.h). Written from the specifications:
 * FIPS 180-1 (SHA-1), RFC 2104 (HMAC), RFC 2898 (PBKDF2),
 * IEEE 802.11-2016 12.7.1.2 (PRF), FIPS 197 (AES), RFC 3394 (key wrap).
 */

#include "crypto.h"

#ifdef RTW_HOST_TEST
#include <string.h>
#else
#include <string.h>
#endif

/* ------------------------------------------------------------------ */
/* SHA-1                                                               */

#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

static void sha1_block(ULONG h[5], const UBYTE *p)
{
    ULONG w[80], a, b, c, d, e, t;
    int i;

    for(i = 0; i < 16; i++)
        w[i] = ((ULONG) p[4 * i] << 24) | ((ULONG) p[4 * i + 1] << 16) |
               ((ULONG) p[4 * i + 2] << 8) | p[4 * i + 3];
    for(; i < 80; i++)
        w[i] = ROL(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4];
    for(i = 0; i < 80; i++)
    {
        if(i < 20)      t = ((b & c) | (~b & d)) + 0x5a827999;
        else if(i < 40) t = (b ^ c ^ d) + 0x6ed9eba1;
        else if(i < 60) t = ((b & c) | (b & d) | (c & d)) + 0x8f1bbcdc;
        else            t = (b ^ c ^ d) + 0xca62c1d6;
        t += ROL(a, 5) + e + w[i];
        e = d; d = c; c = ROL(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}

void sha1_init(struct Sha1 *s)
{
    s->h[0] = 0x67452301; s->h[1] = 0xefcdab89; s->h[2] = 0x98badcfe;
    s->h[3] = 0x10325476; s->h[4] = 0xc3d2e1f0;
    s->total = 0;
    s->used = 0;
}

void sha1_update(struct Sha1 *s, const UBYTE *data, ULONG len)
{
    s->total += len;
    while(len)
    {
        ULONG n = 64 - s->used;
        if(n > len)
            n = len;
        memcpy(s->buf + s->used, data, n);
        s->used += n;
        data += n;
        len -= n;
        if(s->used == 64)
        {
            sha1_block(s->h, s->buf);
            s->used = 0;
        }
    }
}

void sha1_final(struct Sha1 *s, UBYTE out[SHA1_LEN])
{
    ULONG bits = s->total << 3, hi = s->total >> 29;
    int i;

    s->buf[s->used++] = 0x80;
    if(s->used > 56)
    {
        memset(s->buf + s->used, 0, 64 - s->used);
        sha1_block(s->h, s->buf);
        s->used = 0;
    }
    memset(s->buf + s->used, 0, 56 - s->used);
    s->buf[56] = hi >> 24; s->buf[57] = hi >> 16; s->buf[58] = hi >> 8; s->buf[59] = hi;
    s->buf[60] = bits >> 24; s->buf[61] = bits >> 16; s->buf[62] = bits >> 8; s->buf[63] = bits;
    sha1_block(s->h, s->buf);
    for(i = 0; i < 5; i++)
    {
        out[4 * i]     = s->h[i] >> 24;
        out[4 * i + 1] = s->h[i] >> 16;
        out[4 * i + 2] = s->h[i] >> 8;
        out[4 * i + 3] = s->h[i];
    }
}

/* ------------------------------------------------------------------ */
/* HMAC-SHA1                                                           */

/* inner/outer states after the padded key, reusable for many messages */
struct HmacSha1
{
    struct Sha1 in, out;
};

static void hmac_prepare(struct HmacSha1 *hm, const UBYTE *key, ULONG keylen)
{
    UBYTE k[64], pad[64], tk[SHA1_LEN];
    int i;

    if(keylen > 64)
    {
        struct Sha1 s;
        sha1_init(&s);
        sha1_update(&s, key, keylen);
        sha1_final(&s, tk);
        key = tk;
        keylen = SHA1_LEN;
    }
    memset(k, 0, 64);
    memcpy(k, key, keylen);

    for(i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha1_init(&hm->in);
    sha1_update(&hm->in, pad, 64);
    for(i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha1_init(&hm->out);
    sha1_update(&hm->out, pad, 64);
}

static void hmac_finish(const struct HmacSha1 *hm, struct Sha1 *inner, UBYTE out[SHA1_LEN])
{
    struct Sha1 o = hm->out;
    UBYTE ih[SHA1_LEN];

    sha1_final(inner, ih);
    sha1_update(&o, ih, SHA1_LEN);
    sha1_final(&o, out);
}

void hmac_sha1_v(const UBYTE *key, ULONG keylen, const UBYTE **data, const ULONG *len, UBYTE out[SHA1_LEN])
{
    struct HmacSha1 hm;
    struct Sha1 in;

    hmac_prepare(&hm, key, keylen);
    in = hm.in;
    for(; *data; data++, len++)
        sha1_update(&in, *data, *len);
    hmac_finish(&hm, &in, out);
}

void hmac_sha1(const UBYTE *key, ULONG keylen, const UBYTE *data, ULONG len, UBYTE out[SHA1_LEN])
{
    const UBYTE *d[2];
    ULONG l[2];

    d[0] = data; d[1] = NULL;
    l[0] = len;  l[1] = 0;
    hmac_sha1_v(key, keylen, d, l, out);
}

/* ------------------------------------------------------------------ */
/* PBKDF2 and PRF                                                      */

void wpa_pbkdf2(const char *pass, const UBYTE *ssid, ULONG ssidlen, UBYTE pmk[32])
{
    struct HmacSha1 hm;
    UBYTE u[SHA1_LEN], t[SHA1_LEN], cnt[4];
    ULONG block, iter, i, n;

    hmac_prepare(&hm, (const UBYTE *) pass, strlen(pass));
    for(block = 1; block <= 2; block++)
    {
        struct Sha1 in = hm.in;

        cnt[0] = 0; cnt[1] = 0; cnt[2] = 0; cnt[3] = block;
        sha1_update(&in, ssid, ssidlen);
        sha1_update(&in, cnt, 4);
        hmac_finish(&hm, &in, u);
        memcpy(t, u, SHA1_LEN);
        for(iter = 1; iter < 4096; iter++)
        {
            in = hm.in;
            sha1_update(&in, u, SHA1_LEN);
            hmac_finish(&hm, &in, u);
            for(i = 0; i < SHA1_LEN; i++)
                t[i] ^= u[i];
        }
        n = block == 1 ? SHA1_LEN : 32 - SHA1_LEN;
        memcpy(pmk + (block - 1) * SHA1_LEN, t, n);
    }
}

void wpa_prf(const UBYTE *key, ULONG keylen, const char *label,
             const UBYTE *data, ULONG datalen, UBYTE *out, ULONG outlen)
{
    UBYTE zero = 0, i = 0, h[SHA1_LEN];
    const UBYTE *d[5];
    ULONG l[5], n;

    d[0] = (const UBYTE *) label; l[0] = strlen(label);
    d[1] = &zero;                 l[1] = 1;
    d[2] = data;                  l[2] = datalen;
    d[3] = &i;                    l[3] = 1;
    d[4] = NULL;                  l[4] = 0;
    while(outlen)
    {
        hmac_sha1_v(key, keylen, d, l, h);
        n = outlen < SHA1_LEN ? outlen : SHA1_LEN;
        memcpy(out, h, n);
        out += n;
        outlen -= n;
        i++;
    }
}

/* ------------------------------------------------------------------ */
/* AES-128                                                             */

static UBYTE sbox[256], inv_sbox[256];
static BOOL tables_ready;

static UBYTE xtime(UBYTE x)
{
    return (UBYTE) ((x << 1) ^ ((x & 0x80) ? 0x1b : 0));
}

static UBYTE gmul(UBYTE a, UBYTE b)
{
    UBYTE r = 0;

    while(b)
    {
        if(b & 1)
            r ^= a;
        a = xtime(a);
        b >>= 1;
    }
    return r;
}

/* S-box from the multiplicative inverse and the affine map (FIPS 197 5.1.1) */
static void aes_tables(void)
{
    int i;

    for(i = 0; i < 256; i++)
    {
        UBYTE inv = 0, x, s;
        int j;

        if(i)
            for(j = 1; j < 256; j++)
                if(gmul((UBYTE) i, (UBYTE) j) == 1)
                {
                    inv = (UBYTE) j;
                    break;
                }
        x = inv;
        s = x ^ (UBYTE) ((x << 1) | (x >> 7)) ^ (UBYTE) ((x << 2) | (x >> 6)) ^
            (UBYTE) ((x << 3) | (x >> 5)) ^ (UBYTE) ((x << 4) | (x >> 4)) ^ 0x63;
        sbox[i] = s;
        inv_sbox[s] = (UBYTE) i;
    }
    tables_ready = TRUE;
}

void aes128_setkey(struct Aes128 *a, const UBYTE key[16])
{
    UBYTE rcon = 1, t[4];
    int i, j;

    if(!tables_ready)
        aes_tables();
    memcpy(a->rk, key, 16);
    for(i = 16; i < 176; i += 4)
    {
        memcpy(t, a->rk + i - 4, 4);
        if(i % 16 == 0)
        {
            UBYTE x = t[0];
            t[0] = sbox[t[1]] ^ rcon; t[1] = sbox[t[2]]; t[2] = sbox[t[3]]; t[3] = sbox[x];
            rcon = xtime(rcon);
        }
        for(j = 0; j < 4; j++)
            a->rk[i + j] = a->rk[i - 16 + j] ^ t[j];
    }
}

static void add_round_key(UBYTE *s, const UBYTE *rk)
{
    int i;
    for(i = 0; i < 16; i++)
        s[i] ^= rk[i];
}

void aes128_encrypt(const struct Aes128 *a, const UBYTE in[16], UBYTE out[16])
{
    UBYTE s[16], t[16];
    int r, i, c;

    memcpy(s, in, 16);
    add_round_key(s, a->rk);
    for(r = 1; r <= 10; r++)
    {
        /* SubBytes + ShiftRows (state is column-major: s[4*c + row]) */
        for(c = 0; c < 4; c++)
            for(i = 0; i < 4; i++)
                t[4 * c + i] = sbox[s[4 * ((c + i) & 3) + i]];
        if(r < 10)
        {
            for(c = 0; c < 4; c++)
            {
                UBYTE *p = t + 4 * c, a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                s[4 * c]     = xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3;
                s[4 * c + 1] = a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3;
                s[4 * c + 2] = a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3);
                s[4 * c + 3] = (xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3);
            }
        } else {
            memcpy(s, t, 16);
        }
        add_round_key(s, a->rk + 16 * r);
    }
    memcpy(out, s, 16);
}

void aes128_decrypt(const struct Aes128 *a, const UBYTE in[16], UBYTE out[16])
{
    UBYTE s[16], t[16];
    int r, i, c;

    memcpy(s, in, 16);
    add_round_key(s, a->rk + 160);
    for(r = 9; r >= 0; r--)
    {
        /* InvShiftRows + InvSubBytes */
        for(c = 0; c < 4; c++)
            for(i = 0; i < 4; i++)
                t[4 * ((c + i) & 3) + i] = inv_sbox[s[4 * c + i]];
        add_round_key(t, a->rk + 16 * r);
        if(r > 0)
        {
            for(c = 0; c < 4; c++)
            {
                UBYTE *p = t + 4 * c, a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
                s[4 * c]     = gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9);
                s[4 * c + 1] = gmul(a0, 9)  ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13);
                s[4 * c + 2] = gmul(a0, 13) ^ gmul(a1, 9)  ^ gmul(a2, 14) ^ gmul(a3, 11);
                s[4 * c + 3] = gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9)  ^ gmul(a3, 14);
            }
        } else {
            memcpy(s, t, 16);
        }
    }
    memcpy(out, s, 16);
}

/* ------------------------------------------------------------------ */
/* RFC 3394 key unwrap                                                 */

BOOL aes_unwrap(const UBYTE kek[16], const UBYTE *in, ULONG inlen, UBYTE *out)
{
    struct Aes128 a;
    UBYTE A[8], b[16];
    ULONG n = inlen / 8 - 1, i;
    int j;

    if(inlen < 24 || inlen % 8)
        return FALSE;
    aes128_setkey(&a, kek);
    memcpy(A, in, 8);
    memcpy(out, in + 8, 8 * n);
    for(j = 5; j >= 0; j--)
    {
        for(i = n; i >= 1; i--)
        {
            ULONG t = n * j + i;
            memcpy(b, A, 8);
            b[7] ^= t; b[6] ^= t >> 8; b[5] ^= t >> 16; b[4] ^= t >> 24;
            memcpy(b + 8, out + 8 * (i - 1), 8);
            aes128_decrypt(&a, b, b);
            memcpy(A, b, 8);
            memcpy(out + 8 * (i - 1), b + 8, 8);
        }
    }
    for(j = 0; j < 8; j++)
        if(A[j] != 0xa6)
            return FALSE;
    return TRUE;
}
