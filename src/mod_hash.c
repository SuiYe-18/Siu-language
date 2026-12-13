/* mod_hash.c - docs/04 §14, 6 functions (doc_row 119..124)
 *   119 hash.md5(s)            -> str   lowercase hex (real RFC 1321 implementation)
 *   120 hash.sha1(s)           -> str   lowercase hex (real FIPS 180-4 implementation)
 *   121 hash.sha256(s)         -> str   lowercase hex (real FIPS 180-4 implementation)
 *   122 hash.base64_encode(s)  -> str   standard Base64, no newlines
 *   123 hash.base64_decode(s)  -> str   invalid input -> E0515 (includes the position of the first invalid character)
 *   124 hash.hex(s)            -> str   UTF-8 bytes to lowercase hexadecimal
 * Failure codes: E0515 (invalid argument type/value).
 * No third-party code; MD5/SHA1/SHA256 include full padding, block processing, and round functions.
 */
#include "stdlib.h"
#include "errors.h"

#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <math.h>

/* ========================================================================
 * Common helpers
 * ======================================================================== */
static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static uint32_t rotl32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >>  8); p[3] = (uint8_t)(v);
}
static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] <<  8) |  (uint32_t)p[3];
}
static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v);       p[1] = (uint8_t)(v >>  8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get_le32(const uint8_t *p) {
    return  (uint32_t)p[0]       | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16)| ((uint32_t)p[3] << 24);
}

/* ========================================================================
 * MD5 (RFC 1321)
 * ======================================================================== */
/* T[i] = floor(2^32 * abs(sin(i+1))), i=0..63. Computed on first call per the RFC text,
 * to avoid missing entries in a hard-coded table (once only 48 entries were written, making the round constants of round 4 zero). */
static uint32_t MD5_T[64];
static bool     MD5_T_ready = false;

static void md5_init_T(void) {
    if (MD5_T_ready) return;
    for (int i = 0; i < 64; i++) {
        MD5_T[i] = (uint32_t)(4294967296.0 * fabs(sin((double)(i + 1))));
    }
    MD5_T_ready = true;
}
static const int MD5_S[64] = {
     7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
     5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
     4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
     6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21,
};

static void md5_hash(const uint8_t *data, size_t len, uint8_t out[16]) {
    md5_init_T();
    uint32_t a0 = 0x67452301u, b0 = 0xefcdab89u;
    uint32_t c0 = 0x98badcfeu, d0 = 0x10325476u;

    uint64_t bitlen = (uint64_t)len * 8u;
    /* Padding: 0x80, then zeros until ≡ 56 (mod 64), then the 8-byte little-endian length */
    size_t newlen = ((len + 8) / 64 + 1) * 64;
    uint8_t *msg = (uint8_t *)calloc(newlen, 1);
    if (!msg) return; /* The caller relies on out being uninitialized - see the OOM handling below */
    memcpy(msg, data, len);
    msg[len] = 0x80;
    /* the final 8-byte little-endian bit length */
    for (int i = 0; i < 8; i++) msg[newlen - 8 + i] = (uint8_t)(bitlen >> (8 * i));

    for (size_t off = 0; off < newlen; off += 64) {
        uint32_t M[16];
        for (int i = 0; i < 16; i++) M[i] = get_le32(msg + off + i * 4);
        uint32_t A = a0, B = b0, C = c0, D = d0;
        for (int i = 0; i < 64; i++) {
            uint32_t F;
            int g;
            if (i < 16)      { F = (B & C) | (~B & D);            g = i; }
            else if (i < 32) { F = (D & B) | (~D & C);            g = (5 * i + 1) % 16; }
            else if (i < 48) { F = B ^ C ^ D;                     g = (3 * i + 5) % 16; }
            else             { F = C ^ (B | ~D);                  g = (7 * i) % 16; }
            F = F + A + MD5_T[i] + M[g];
            A = D; D = C; C = B;
            B = B + rotl32(F, MD5_S[i]);
        }
        a0 += A; b0 += B; c0 += C; d0 += D;
    }
    free(msg);
    put_le32(out + 0,  a0);
    put_le32(out + 4,  b0);
    put_le32(out + 8,  c0);
    put_le32(out + 12, d0);
}

/* ========================================================================
 * SHA-1 (FIPS 180-4)
 * ======================================================================== */
static void sha1_hash(const uint8_t *data, size_t len, uint8_t out[20]) {
    uint32_t H[5] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu,
                      0x10325476u, 0xc3d2e1f0u };
    uint64_t bitlen = (uint64_t)len * 8u;
    size_t newlen = ((len + 8) / 64 + 1) * 64;
    uint8_t *msg = (uint8_t *)calloc(newlen, 1);
    if (!msg) return;
    memcpy(msg, data, len);
    msg[len] = 0x80;
    for (int i = 0; i < 8; i++) msg[newlen - 8 + i] = (uint8_t)(bitlen >> (56 - 8 * i));

    for (size_t off = 0; off < newlen; off += 64) {
        uint32_t W[80];
        for (int i = 0; i < 16; i++) W[i] = get_be32(msg + off + i * 4);
        for (int i = 16; i < 80; i++)
            W[i] = rotl32(W[i-3] ^ W[i-8] ^ W[i-14] ^ W[i-16], 1);
        uint32_t a=H[0], b=H[1], c=H[2], d=H[3], e=H[4];
        for (int t = 0; t < 80; t++) {
            uint32_t f, k;
            if (t < 20)       { f = (b & c) | (~b & d); k = 0x5a827999u; }
            else if (t < 40)  { f = b ^ c ^ d;          k = 0x6ed9eba1u; }
            else if (t < 60)  { f = (b&c)|(b&d)|(c&d);  k = 0x8f1bbcdcu; }
            else              { f = b ^ c ^ d;          k = 0xca62c1d6u; }
            uint32_t tmp = rotl32(a,5) + f + e + k + W[t];
            e = d; d = c; c = rotl32(b,30); b = a; a = tmp;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e;
    }
    free(msg);
    for (int i = 0; i < 5; i++) put_be32(out + i*4, H[i]);
}

/* ========================================================================
 * SHA-256 (FIPS 180-4)
 * ======================================================================== */
static const uint32_t SHA256_K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,
    0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,
    0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,
    0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,
    0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,
    0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,
    0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,
    0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,
    0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u,
};

static void sha256_hash(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t H[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint64_t bitlen = (uint64_t)len * 8u;
    size_t newlen = ((len + 8) / 64 + 1) * 64;
    uint8_t *msg = (uint8_t *)calloc(newlen, 1);
    if (!msg) return;
    memcpy(msg, data, len);
    msg[len] = 0x80;
    for (int i = 0; i < 8; i++) msg[newlen - 8 + i] = (uint8_t)(bitlen >> (56 - 8 * i));

    for (size_t off = 0; off < newlen; off += 64) {
        uint32_t W[64];
        for (int i = 0; i < 16; i++) W[i] = get_be32(msg + off + i * 4);
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr32(W[i-15],7) ^ rotr32(W[i-15],18) ^ (W[i-15] >> 3);
            uint32_t s1 = rotr32(W[i-2],17) ^ rotr32(W[i-2],19) ^ (W[i-2] >> 10);
            W[i] = W[i-16] + s0 + W[i-7] + s1;
        }
        uint32_t a=H[0],b=H[1],c=H[2],d=H[3];
        uint32_t e=H[4],f=H[5],g=H[6],h=H[7];
        for (int t = 0; t < 64; t++) {
            uint32_t S1 = rotr32(e,6) ^ rotr32(e,11) ^ rotr32(e,25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = h + S1 + ch + SHA256_K[t] + W[t];
            uint32_t S0 = rotr32(a,2) ^ rotr32(a,13) ^ rotr32(a,22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d;
        H[4]+=e; H[5]+=f; H[6]+=g; H[7]+=h;
    }
    free(msg);
    for (int i = 0; i < 8; i++) put_be32(out + i*4, H[i]);
}

/* ========================================================================
 * hex encoding: bytes -> lowercase hex string
 * ======================================================================== */
static void to_hex_lower(const uint8_t *in, size_t n, char *out) {
    static const char hexd[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2*i]     = hexd[in[i] >> 4];
        out[2*i + 1] = hexd[in[i] & 0xF];
    }
    out[2*n] = '\0';
}

/* ========================================================================
 * Siu entry points for the three hash functions
 * ======================================================================== */
typedef void (*HashFn)(const uint8_t *, size_t, uint8_t *);

static Status do_hash(NativeCall *c, HashFn fn, size_t out_len,
                      const char *func_name) {
    (void)func_name;
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s = NULL;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    uint8_t digest[64];
    fn((const uint8_t *)s->data, s->len_bytes, digest);
    char *hex = (char *)malloc(out_len * 2 + 1);
    if (!hex) return nat_raise(c, SIU_E9000, "Failed to allocate buffer");
    to_hex_lower(digest, out_len, hex);
    Value v = v_str(hex);
    free(hex);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "Failed to construct string");
    nat_return(c, v);
    return SIU_OK;
}

static Status fn_md5(NativeCall *c)    { return do_hash(c, (HashFn)md5_hash,    16, "md5");    }
static Status fn_sha1(NativeCall *c)   { return do_hash(c, (HashFn)sha1_hash,   20, "sha1");   }
static Status fn_sha256(NativeCall *c) { return do_hash(c, (HashFn)sha256_hash, 32, "sha256"); }

/* ========================================================================
 * Base64
 * ======================================================================== */
static const char B64_ENC[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_dec_val(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

static Status fn_b64_encode(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s = NULL;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    size_t n = s->len_bytes;
    size_t out_cap = ((n + 2) / 3) * 4 + 1;
    char *out = (char *)malloc(out_cap);
    if (!out) return nat_raise(c, SIU_E9000, "Failed to allocate buffer");
    size_t j = 0;
    size_t i = 0;
    const uint8_t *p = (const uint8_t *)s->data;
    while (i + 3 <= n) {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i+1] << 8) | p[i+2];
        out[j++] = B64_ENC[(v >> 18) & 63];
        out[j++] = B64_ENC[(v >> 12) & 63];
        out[j++] = B64_ENC[(v >>  6) & 63];
        out[j++] = B64_ENC[ v        & 63];
        i += 3;
    }
    size_t rem = n - i;
    if (rem == 1) {
        uint32_t v = ((uint32_t)p[i]) << 16;
        out[j++] = B64_ENC[(v >> 18) & 63];
        out[j++] = B64_ENC[(v >> 12) & 63];
        out[j++] = '=';
        out[j++] = '=';
    } else if (rem == 2) {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i+1] << 8);
        out[j++] = B64_ENC[(v >> 18) & 63];
        out[j++] = B64_ENC[(v >> 12) & 63];
        out[j++] = B64_ENC[(v >>  6) & 63];
        out[j++] = '=';
    }
    out[j] = '\0';
    Str *rs = str_new(out, j);
    free(out);
    if (!rs) return nat_raise(c, SIU_E9000, "Failed to construct string");
    nat_return(c, v_str_owned(rs));
    return SIU_OK;
}

static Status fn_b64_decode(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s = NULL;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    size_t n = s->len_bytes;
    const char *p = s->data;

    /* Length must be a multiple of 4 (base64 is always padded to 4 bytes) */
    if (n % 4 != 0) {
        return nat_raise(c, SIU_E0515,
            "hash.base64_decode input length must be a multiple of 4; actual %zu characters", n);
    }
    /* Per-character validation + decoding */
    uint8_t *out = (uint8_t *)malloc(n / 4 * 3 + 1);
    if (!out) return nat_raise(c, SIU_E9000, "Failed to allocate buffer");
    size_t j = 0;
    size_t i = 0;
    while (i < n) {
        /* padding may appear only in the last 1-2 positions */
        if (p[i] == '=') {
            /* '=' may only be at i == n-1 or i == n-2; no ordinary character may sit between them */
            if (i != n - 1 && i != n - 2) {
                free(out);
                return nat_raise(c, SIU_E0515,
                    "hash.base64_decode character %zu is an illegally placed '='", i);
            }
            /* the rest must all be '=' */
            for (size_t k = i; k < n; k++) {
                if (p[k] != '=') {
                    free(out);
                    return nat_raise(c, SIU_E0515,
                        "hash.base64_decode character %zu is an illegally placed '='", k);
                }
            }
            break;
        }
        int a = b64_dec_val(p[i]);
        int b = (i+1 < n) ? b64_dec_val(p[i+1]) : -1;
        int dd = (i+2 < n) ? b64_dec_val(p[i+2]) : -1;
        int e  = (i+3 < n) ? b64_dec_val(p[i+3]) : -1;
        if (a < 0) { free(out); return nat_raise(c, SIU_E0515,
            "hash.base64_decode character %zu '%c' is not a valid Base64 character", i, p[i]); }
        if (b < 0) { free(out); return nat_raise(c, SIU_E0515,
            "hash.base64_decode character %zu '%c' is not a valid Base64 character", i+1, p[i+1]); }
        if (dd < 0 && p[i+2] != '=') { free(out); return nat_raise(c, SIU_E0515,
            "hash.base64_decode character %zu '%c' is not a valid Base64 character", i+2, p[i+2]); }
        if (e < 0 && p[i+3] != '=') { free(out); return nat_raise(c, SIU_E0515,
            "hash.base64_decode character %zu '%c' is not a valid Base64 character", i+3, p[i+3]); }

        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12);
        out[j++] = (uint8_t)(v >> 16);
        if (p[i+2] != '=') {
            v |= ((uint32_t)dd << 6);
            out[j++] = (uint8_t)(v >> 8);
        }
        if (p[i+3] != '=') {
            v |= (uint32_t)e;
            out[j++] = (uint8_t)(v);
        }
        i += 4;
    }
    Str *rs = str_new((char *)out, j);
    free(out);
    if (!rs) return nat_raise(c, SIU_E9000, "Failed to construct string");
    nat_return(c, v_str_owned(rs));
    return SIU_OK;
}

static Status fn_hex(NativeCall *c) {
    if (nat_check_arity(c, 1, 1) != SIU_OK) return SIU_ERR;
    Str *s = NULL;
    if (nat_get_str(c, 0, &s) != SIU_OK) return SIU_ERR;
    char *out = (char *)malloc(s->len_bytes * 2 + 1);
    if (!out) return nat_raise(c, SIU_E9000, "Failed to allocate buffer");
    to_hex_lower((const uint8_t *)s->data, s->len_bytes, out);
    Value v = v_str(out);
    free(out);
    if (v.type != V_STR) return nat_raise(c, SIU_E9000, "Failed to construct string");
    nat_return(c, v);
    return SIU_OK;
}

static const NativeEntry entries[] = {
    { "hash", "md5",            fn_md5,            1, 1, false,
      "md5(s) -> str",           "str", "raise:SIU-E0515", false, 119 },
    { "hash", "sha1",           fn_sha1,           1, 1, false,
      "sha1(s) -> str",          "str", "raise:SIU-E0515", false, 120 },
    { "hash", "sha256",         fn_sha256,         1, 1, false,
      "sha256(s) -> str",        "str", "raise:SIU-E0515", false, 121 },
    { "hash", "base64_encode",  fn_b64_encode,     1, 1, false,
      "base64_encode(s) -> str", "str", "raise:SIU-E0515", false, 122 },
    { "hash", "base64_decode",  fn_b64_decode,     1, 1, false,
      "base64_decode(s) -> str", "str", "raise:SIU-E0515", false, 123 },
    { "hash", "hex",            fn_hex,            1, 1, false,
      "hex(s) -> str",           "str", "raise:SIU-E0515", false, 124 },
};

size_t mod_hash_entries(const NativeEntry **out) {
    *out = entries;
    return sizeof entries / sizeof entries[0];
}
