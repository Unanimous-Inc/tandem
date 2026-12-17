// Tandem runtime: raw cryptographic primitives (see crypto.h).
//
// Self-contained C11 module with no dependency on the rest of the runtime.
// Internal names are prefixed tc_ so the file stays safe to compile into a
// larger translation unit.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "crypto.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

// Darwin ships <sys/random.h> but not getrandom(); the /dev/urandom path
// below covers it.
#if defined(__has_include)
#  if __has_include(<sys/random.h>) && !defined(__APPLE__)
#    define TC_HAVE_SYS_RANDOM 1
#  endif
#endif
#ifdef TC_HAVE_SYS_RANDOM
#  include <sys/random.h>
#endif

// ---- helpers ------------------------------------------------------------

// Byte-wise load and store, so no alignment or endianness assumptions leak in.
static inline uint32_t tc_load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void tc_store_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static inline uint32_t tc_load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void tc_store_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static inline uint64_t tc_load_be64(const uint8_t *p) {
    return ((uint64_t)tc_load_be32(p) << 32) | (uint64_t)tc_load_be32(p + 4);
}

static inline void tc_store_be64(uint8_t *p, uint64_t v) {
    tc_store_be32(p, (uint32_t)(v >> 32));
    tc_store_be32(p + 4, (uint32_t)v);
}

static inline void tc_store_le64(uint8_t *p, uint64_t v) {
    tc_store_le32(p, (uint32_t)v);
    tc_store_le32(p + 4, (uint32_t)(v >> 32));
}

// Rotations: every call site uses a constant in [1, width - 1].
static inline uint32_t tc_rotl32(uint32_t x, unsigned n) {
    return (uint32_t)((x << n) | (x >> (32u - n)));
}

static inline uint32_t tc_rotr32(uint32_t x, unsigned n) {
    return (uint32_t)((x >> n) | (x << (32u - n)));
}

static inline uint64_t tc_rotr64(uint64_t x, unsigned n) {
    return (x >> n) | (x << (64u - n));
}

// Wipes key material and digests. The volatile store keeps the compiler from
// removing the writes to a dead object.
static void tc_zero(void *p, size_t n) {
    volatile unsigned char *q = (volatile unsigned char *)p;
    while (n--) *q++ = 0;
}

// Constant-time equality for tags and MACs: every byte is always examined.
static bool tc_ct_eq(const uint8_t *a, const uint8_t *b, size_t n) {
    unsigned d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned)(a[i] ^ b[i]);
    return d == 0;
}

// ---- base64 (RFC 4648) --------------------------------------------------

static int tc_b64_value(unsigned char c, bool url_safe) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (url_safe) {
        if (c == '-') return 62;
        if (c == '_') return 63;
    } else {
        if (c == '+') return 62;
        if (c == '/') return 63;
    }
    return -1;
}

static bool tc_b64_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

long tandem_base64_encode(const uint8_t *in, size_t inlen, char *out, bool url_safe) {
    static const char std[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char url[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const char *alpha = url_safe ? url : std;
    size_t o = 0;
    size_t i = 0;

    if (!out || (inlen > 0 && !in)) return -1;

    for (; inlen - i >= 3; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) |
                     (uint32_t)in[i + 2];
        out[o++] = alpha[(v >> 18) & 63u];
        out[o++] = alpha[(v >> 12) & 63u];
        out[o++] = alpha[(v >> 6) & 63u];
        out[o++] = alpha[v & 63u];
    }

    if (inlen - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = alpha[(v >> 18) & 63u];
        out[o++] = alpha[(v >> 12) & 63u];
        out[o++] = '=';
        out[o++] = '=';
    } else if (inlen - i == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = alpha[(v >> 18) & 63u];
        out[o++] = alpha[(v >> 12) & 63u];
        out[o++] = alpha[(v >> 6) & 63u];
        out[o++] = '=';
    }

    out[o] = '\0';
    return (long)o;
}

long tandem_base64_decode(const char *in, size_t inlen, uint8_t *out, bool url_safe) {
    uint32_t acc = 0;
    unsigned nbits = 0;
    size_t o = 0;
    size_t ndata = 0;
    unsigned pad = 0;

    if (inlen > 0 && (!in || !out)) return -1;

    for (size_t i = 0; i < inlen; i++) {
        unsigned char c = (unsigned char)in[i];
        int v;
        if (tc_b64_space(c)) continue;
        if (c == '=') {
            if (++pad > 2) return -1;
            continue;
        }
        if (pad) return -1; // data after padding
        v = tc_b64_value(c, url_safe);
        if (v < 0) return -1;
        acc = (acc << 6) | (uint32_t)v;
        nbits += 6;
        ndata++;
        if (nbits >= 8) {
            nbits -= 8;
            out[o++] = (uint8_t)(acc >> nbits);
        }
    }

    // A lone final character carries only six bits, which is not a byte.
    if (nbits >= 6) return -1;
    // Padding, when present, must exactly complete the final group.
    if (pad && (ndata + pad) % 4 != 0) return -1;
    return (long)o;
}

// ---- hex ----------------------------------------------------------------

static int tc_hex_value(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

size_t tandem_hex_encode(const uint8_t *in, size_t len, char *out) {
    static const char digits[] = "0123456789abcdef";
    if (!out || (len > 0 && !in)) return 0;
    for (size_t i = 0; i < len; i++) {
        out[2 * i] = digits[in[i] >> 4];
        out[2 * i + 1] = digits[in[i] & 15u];
    }
    out[2 * len] = '\0';
    return 2 * len;
}

long tandem_hex_decode(const char *in, size_t len, uint8_t *out) {
    if (len % 2 != 0) return -1;
    if (len > 0 && (!in || !out)) return -1;
    for (size_t i = 0; i < len; i += 2) {
        int hi = tc_hex_value((unsigned char)in[i]);
        int lo = tc_hex_value((unsigned char)in[i + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i / 2] = (uint8_t)((hi << 4) | lo);
    }
    return (long)(len / 2);
}

// ---- MD5 (RFC 1321) -----------------------------------------------------

static const uint32_t tc_md5_k[64] = {
    0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
    0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
    0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
    0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
    0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
    0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
    0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
    0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
    0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
    0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
    0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
    0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
    0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
    0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
    0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
    0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u,
};

static const uint8_t tc_md5_r[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21,
};

typedef struct {
    uint32_t h[4];
    uint64_t total; // bytes absorbed
    uint8_t buf[64];
    size_t used;
} TcMd5;

static void tc_md5_compress(uint32_t h[4], const uint8_t block[64]) {
    uint32_t m[16];
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];

    for (unsigned i = 0; i < 16; i++) m[i] = tc_load_le32(block + 4 * i);

    for (unsigned i = 0; i < 64; i++) {
        uint32_t f;
        unsigned g;
        uint32_t next;
        if (i < 16) {
            f = (b & c) | (~b & d);
            g = i;
        } else if (i < 32) {
            f = (d & b) | (~d & c);
            g = (5 * i + 1) & 15u;
        } else if (i < 48) {
            f = b ^ c ^ d;
            g = (3 * i + 5) & 15u;
        } else {
            f = c ^ (b | ~d);
            g = (7 * i) & 15u;
        }
        next = d;
        d = c;
        c = b;
        b = b + tc_rotl32(a + f + tc_md5_k[i] + m[g], tc_md5_r[i]);
        a = next;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    tc_zero(m, sizeof m);
}

// Absorbs n >= 1 bytes without touching the length counter.
static void tc_md5_fill(TcMd5 *c, const uint8_t *p, size_t n) {
    if (c->used) {
        size_t take = 64 - c->used;
        if (take > n) take = n;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        n -= take;
        if (c->used < 64) return;
        tc_md5_compress(c->h, c->buf);
        c->used = 0;
    }
    for (; n >= 64; n -= 64, p += 64) tc_md5_compress(c->h, p);
    if (n) {
        memcpy(c->buf, p, n);
        c->used = n;
    }
}

static void tc_md5_update(TcMd5 *c, const uint8_t *p, size_t n) {
    if (n == 0) return;
    c->total += n;
    tc_md5_fill(c, p, n);
}

static void tc_md5_final(TcMd5 *c, uint8_t out[16]) {
    uint8_t pad[72]; // 0x80, up to 63 zero bytes, 8 length bytes
    size_t padlen = (c->used < 56) ? 56 - c->used : 120 - c->used;

    memset(pad, 0, sizeof pad);
    pad[0] = 0x80;
    tc_store_le64(pad + padlen, c->total << 3);
    tc_md5_fill(c, pad, padlen + 8);

    for (unsigned i = 0; i < 4; i++) tc_store_le32(out + 4 * i, c->h[i]);
    tc_zero(pad, sizeof pad);
    tc_zero(c, sizeof *c);
}

// ---- SHA-1 (FIPS 180-4) -------------------------------------------------

typedef struct {
    uint32_t h[5];
    uint64_t total;
    uint8_t buf[64];
    size_t used;
} TcSha1;

static void tc_sha1_compress(uint32_t h[5], const uint8_t block[64]) {
    uint32_t w[80];
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];

    for (unsigned i = 0; i < 16; i++) w[i] = tc_load_be32(block + 4 * i);
    for (unsigned i = 16; i < 80; i++)
        w[i] = tc_rotl32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    for (unsigned i = 0; i < 80; i++) {
        uint32_t f, k, t;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcu;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6u;
        }
        t = tc_rotl32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = tc_rotl32(b, 30);
        b = a;
        a = t;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    tc_zero(w, sizeof w);
}

static void tc_sha1_fill(TcSha1 *c, const uint8_t *p, size_t n) {
    if (c->used) {
        size_t take = 64 - c->used;
        if (take > n) take = n;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        n -= take;
        if (c->used < 64) return;
        tc_sha1_compress(c->h, c->buf);
        c->used = 0;
    }
    for (; n >= 64; n -= 64, p += 64) tc_sha1_compress(c->h, p);
    if (n) {
        memcpy(c->buf, p, n);
        c->used = n;
    }
}

static void tc_sha1_update(TcSha1 *c, const uint8_t *p, size_t n) {
    if (n == 0) return;
    c->total += n;
    tc_sha1_fill(c, p, n);
}

static void tc_sha1_final(TcSha1 *c, uint8_t out[20]) {
    uint8_t pad[72];
    size_t padlen = (c->used < 56) ? 56 - c->used : 120 - c->used;

    memset(pad, 0, sizeof pad);
    pad[0] = 0x80;
    tc_store_be64(pad + padlen, c->total << 3);
    tc_sha1_fill(c, pad, padlen + 8);

    for (unsigned i = 0; i < 5; i++) tc_store_be32(out + 4 * i, c->h[i]);
    tc_zero(pad, sizeof pad);
    tc_zero(c, sizeof *c);
}

// ---- SHA-256 (FIPS 180-4) -----------------------------------------------

static const uint32_t tc_sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
};

typedef struct {
    uint32_t h[8];
    uint64_t total;
    uint8_t buf[64];
    size_t used;
} TcSha256;

static void tc_sha256_compress(uint32_t h[8], const uint8_t block[64]) {
    uint32_t w[64];
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];

    for (unsigned i = 0; i < 16; i++) w[i] = tc_load_be32(block + 4 * i);
    for (unsigned i = 16; i < 64; i++) {
        uint32_t s0 = tc_rotr32(w[i - 15], 7) ^ tc_rotr32(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = tc_rotr32(w[i - 2], 17) ^ tc_rotr32(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    for (unsigned i = 0; i < 64; i++) {
        uint32_t s1 = tc_rotr32(e, 6) ^ tc_rotr32(e, 11) ^ tc_rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + s1 + ch + tc_sha256_k[i] + w[i];
        uint32_t s0 = tc_rotr32(a, 2) ^ tc_rotr32(a, 13) ^ tc_rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
    tc_zero(w, sizeof w);
}

static void tc_sha256_fill(TcSha256 *c, const uint8_t *p, size_t n) {
    if (c->used) {
        size_t take = 64 - c->used;
        if (take > n) take = n;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        n -= take;
        if (c->used < 64) return;
        tc_sha256_compress(c->h, c->buf);
        c->used = 0;
    }
    for (; n >= 64; n -= 64, p += 64) tc_sha256_compress(c->h, p);
    if (n) {
        memcpy(c->buf, p, n);
        c->used = n;
    }
}

static void tc_sha256_update(TcSha256 *c, const uint8_t *p, size_t n) {
    if (n == 0) return;
    c->total += n;
    tc_sha256_fill(c, p, n);
}

static void tc_sha256_final(TcSha256 *c, uint8_t out[32]) {
    uint8_t pad[72];
    size_t padlen = (c->used < 56) ? 56 - c->used : 120 - c->used;

    memset(pad, 0, sizeof pad);
    pad[0] = 0x80;
    tc_store_be64(pad + padlen, c->total << 3);
    tc_sha256_fill(c, pad, padlen + 8);

    for (unsigned i = 0; i < 8; i++) tc_store_be32(out + 4 * i, c->h[i]);
    tc_zero(pad, sizeof pad);
    tc_zero(c, sizeof *c);
}

// ---- SHA-512 (FIPS 180-4) -----------------------------------------------

static const uint64_t tc_sha512_k[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL,
    0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL,
    0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL,
    0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL,
    0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL,
    0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL,
    0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL,
    0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL,
    0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL,
    0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL,
    0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL,
    0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL,
    0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL,
    0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

typedef struct {
    uint64_t h[8];
    uint64_t total;
    uint8_t buf[128];
    size_t used;
} TcSha512;

static void tc_sha512_compress(uint64_t h[8], const uint8_t block[128]) {
    uint64_t w[80];
    uint64_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint64_t e = h[4], f = h[5], g = h[6], hh = h[7];

    for (unsigned i = 0; i < 16; i++) w[i] = tc_load_be64(block + 8 * i);
    for (unsigned i = 16; i < 80; i++) {
        uint64_t s0 = tc_rotr64(w[i - 15], 1) ^ tc_rotr64(w[i - 15], 8) ^
                      (w[i - 15] >> 7);
        uint64_t s1 = tc_rotr64(w[i - 2], 19) ^ tc_rotr64(w[i - 2], 61) ^
                      (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    for (unsigned i = 0; i < 80; i++) {
        uint64_t s1 = tc_rotr64(e, 14) ^ tc_rotr64(e, 18) ^ tc_rotr64(e, 41);
        uint64_t ch = (e & f) ^ (~e & g);
        uint64_t t1 = hh + s1 + ch + tc_sha512_k[i] + w[i];
        uint64_t s0 = tc_rotr64(a, 28) ^ tc_rotr64(a, 34) ^ tc_rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = s0 + maj;
        hh = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
    tc_zero(w, sizeof w);
}

static void tc_sha512_fill(TcSha512 *c, const uint8_t *p, size_t n) {
    if (c->used) {
        size_t take = 128 - c->used;
        if (take > n) take = n;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        n -= take;
        if (c->used < 128) return;
        tc_sha512_compress(c->h, c->buf);
        c->used = 0;
    }
    for (; n >= 128; n -= 128, p += 128) tc_sha512_compress(c->h, p);
    if (n) {
        memcpy(c->buf, p, n);
        c->used = n;
    }
}

static void tc_sha512_update(TcSha512 *c, const uint8_t *p, size_t n) {
    if (n == 0) return;
    c->total += n;
    tc_sha512_fill(c, p, n);
}

static void tc_sha512_final(TcSha512 *c, uint8_t out[64]) {
    uint8_t pad[144]; // 0x80, up to 127 zero bytes, 16 length bytes
    size_t padlen = (c->used < 112) ? 112 - c->used : 240 - c->used;

    memset(pad, 0, sizeof pad);
    pad[0] = 0x80;
    // The length field is 128 bits wide and the high half comes first. Inputs
    // are limited to 2^61 bytes, so the high half is always zero.
    tc_store_be64(pad + padlen + 8, c->total << 3);
    tc_sha512_fill(c, pad, padlen + 16);

    for (unsigned i = 0; i < 8; i++) tc_store_be64(out + 8 * i, c->h[i]);
    tc_zero(pad, sizeof pad);
    tc_zero(c, sizeof *c);
}

// ---- hash dispatch ------------------------------------------------------

typedef struct {
    TandemHash algo;
    union {
        TcMd5 md5;
        TcSha1 sha1;
        TcSha256 sha256;
        TcSha512 sha512;
    } u;
} TcHash;

static const size_t tc_hash_sizes[6] = {16, 20, 32, 64, 28, 48};
static const size_t tc_hash_blocks[6] = {64, 64, 64, 128, 64, 128};

static size_t tc_hash_block_size(TandemHash algo) {
    if ((unsigned)algo > 5u) return 0;
    return tc_hash_blocks[(unsigned)algo];
}

static void tc_hash_init(TcHash *c, TandemHash algo) {
    c->algo = algo;
    switch (algo) {
    case TANDEM_HASH_MD5:
        c->u.md5.h[0] = 0x67452301u;
        c->u.md5.h[1] = 0xefcdab89u;
        c->u.md5.h[2] = 0x98badcfeu;
        c->u.md5.h[3] = 0x10325476u;
        c->u.md5.total = 0;
        c->u.md5.used = 0;
        break;
    case TANDEM_HASH_SHA1:
        c->u.sha1.h[0] = 0x67452301u;
        c->u.sha1.h[1] = 0xefcdab89u;
        c->u.sha1.h[2] = 0x98badcfeu;
        c->u.sha1.h[3] = 0x10325476u;
        c->u.sha1.h[4] = 0xc3d2e1f0u;
        c->u.sha1.total = 0;
        c->u.sha1.used = 0;
        break;
    case TANDEM_HASH_SHA256:
        c->u.sha256.h[0] = 0x6a09e667u;
        c->u.sha256.h[1] = 0xbb67ae85u;
        c->u.sha256.h[2] = 0x3c6ef372u;
        c->u.sha256.h[3] = 0xa54ff53au;
        c->u.sha256.h[4] = 0x510e527fu;
        c->u.sha256.h[5] = 0x9b05688cu;
        c->u.sha256.h[6] = 0x1f83d9abu;
        c->u.sha256.h[7] = 0x5be0cd19u;
        c->u.sha256.total = 0;
        c->u.sha256.used = 0;
        break;
    case TANDEM_HASH_SHA224:
        // The SHA-256 compression function with SHA-224's own starting state
        // (FIPS 180-4 section 5.3.2); only the state differs.
        c->u.sha256.h[0] = 0xc1059ed8u;
        c->u.sha256.h[1] = 0x367cd507u;
        c->u.sha256.h[2] = 0x3070dd17u;
        c->u.sha256.h[3] = 0xf70e5939u;
        c->u.sha256.h[4] = 0xffc00b31u;
        c->u.sha256.h[5] = 0x68581511u;
        c->u.sha256.h[6] = 0x64f98fa7u;
        c->u.sha256.h[7] = 0xbefa4fa4u;
        c->u.sha256.total = 0;
        c->u.sha256.used = 0;
        break;
    case TANDEM_HASH_SHA384:
        // SHA-512's compression function with SHA-384's starting state
        // (FIPS 180-4 section 5.3.4).
        c->u.sha512.h[0] = 0xcbbb9d5dc1059ed8ULL;
        c->u.sha512.h[1] = 0x629a292a367cd507ULL;
        c->u.sha512.h[2] = 0x9159015a3070dd17ULL;
        c->u.sha512.h[3] = 0x152fecd8f70e5939ULL;
        c->u.sha512.h[4] = 0x67332667ffc00b31ULL;
        c->u.sha512.h[5] = 0x8eb44a8768581511ULL;
        c->u.sha512.h[6] = 0xdb0c2e0d64f98fa7ULL;
        c->u.sha512.h[7] = 0x47b5481dbefa4fa4ULL;
        c->u.sha512.total = 0;
        c->u.sha512.used = 0;
        break;
    case TANDEM_HASH_SHA512:
        c->u.sha512.h[0] = 0x6a09e667f3bcc908ULL;
        c->u.sha512.h[1] = 0xbb67ae8584caa73bULL;
        c->u.sha512.h[2] = 0x3c6ef372fe94f82bULL;
        c->u.sha512.h[3] = 0xa54ff53a5f1d36f1ULL;
        c->u.sha512.h[4] = 0x510e527fade682d1ULL;
        c->u.sha512.h[5] = 0x9b05688c2b3e6c1fULL;
        c->u.sha512.h[6] = 0x1f83d9abfb41bd6bULL;
        c->u.sha512.h[7] = 0x5be0cd19137e2179ULL;
        c->u.sha512.total = 0;
        c->u.sha512.used = 0;
        break;
    }
}

static void tc_hash_update(TcHash *c, const uint8_t *p, size_t n) {
    if (n == 0) return;
    switch (c->algo) {
    case TANDEM_HASH_MD5:    tc_md5_update(&c->u.md5, p, n); break;
    case TANDEM_HASH_SHA1:   tc_sha1_update(&c->u.sha1, p, n); break;
    case TANDEM_HASH_SHA256:
    case TANDEM_HASH_SHA224: tc_sha256_update(&c->u.sha256, p, n); break;
    case TANDEM_HASH_SHA512:
    case TANDEM_HASH_SHA384: tc_sha512_update(&c->u.sha512, p, n); break;
    }
}

static void tc_hash_final(TcHash *c, uint8_t *out) {
    switch (c->algo) {
    case TANDEM_HASH_MD5:    tc_md5_final(&c->u.md5, out); break;
    case TANDEM_HASH_SHA1:   tc_sha1_final(&c->u.sha1, out); break;
    case TANDEM_HASH_SHA256: tc_sha256_final(&c->u.sha256, out); break;
    case TANDEM_HASH_SHA224: {
        // SHA-224 is the same state truncated to its first 28 bytes.
        uint8_t full[32];
        tc_sha256_final(&c->u.sha256, full);
        memcpy(out, full, 28);
        tc_zero(full, sizeof full);
        break;
    }
    case TANDEM_HASH_SHA512: tc_sha512_final(&c->u.sha512, out); break;
    case TANDEM_HASH_SHA384: {
        // SHA-384 is the same state truncated to its first 48 bytes.
        uint8_t full[64];
        tc_sha512_final(&c->u.sha512, full);
        memcpy(out, full, 48);
        tc_zero(full, sizeof full);
        break;
    }
    }
}

size_t tandem_hash_size(TandemHash algo) {
    if ((unsigned)algo > 5u) return 0;
    return tc_hash_sizes[(unsigned)algo];
}

void tandem_hash(TandemHash algo, const uint8_t *data, size_t len, uint8_t *out) {
    TcHash c;
    if (tandem_hash_size(algo) == 0 || !out) return;
    tc_hash_init(&c, algo);
    tc_hash_update(&c, data, len);
    tc_hash_final(&c, out);
    tc_zero(&c, sizeof c);
}

void tandem_md5(const uint8_t *data, size_t len, uint8_t out[16]) {
    tandem_hash(TANDEM_HASH_MD5, data, len, out);
}

void tandem_sha1(const uint8_t *data, size_t len, uint8_t out[20]) {
    tandem_hash(TANDEM_HASH_SHA1, data, len, out);
}

void tandem_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    tandem_hash(TANDEM_HASH_SHA256, data, len, out);
}

void tandem_sha512(const uint8_t *data, size_t len, uint8_t out[64]) {
    tandem_hash(TANDEM_HASH_SHA512, data, len, out);
}

void tandem_sha224(const uint8_t *data, size_t len, uint8_t out[28]) {
    tandem_hash(TANDEM_HASH_SHA224, data, len, out);
}

void tandem_sha384(const uint8_t *data, size_t len, uint8_t out[48]) {
    tandem_hash(TANDEM_HASH_SHA384, data, len, out);
}

static bool tc_name_is(const char *name, const char *want) {
    size_t i = 0;
    if (!name) return false;
    for (; want[i]; i++) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != want[i]) return false;
    }
    return name[i] == '\0';
}

bool tandem_hash_from_name(const char *name, TandemHash *out) {
    if (!name || !out) return false;
    if (tc_name_is(name, "md5")) *out = TANDEM_HASH_MD5;
    else if (tc_name_is(name, "sha1")) *out = TANDEM_HASH_SHA1;
    else if (tc_name_is(name, "sha256")) *out = TANDEM_HASH_SHA256;
    else if (tc_name_is(name, "sha512")) *out = TANDEM_HASH_SHA512;
    else if (tc_name_is(name, "sha224")) *out = TANDEM_HASH_SHA224;
    else if (tc_name_is(name, "sha384")) *out = TANDEM_HASH_SHA384;
    else return false;
    return true;
}

// ---- HMAC (RFC 2104) ----------------------------------------------------

// The inner and outer states are captured once, so PBKDF2 can reuse them for
// every iteration.
typedef struct {
    TcHash inner;
    TcHash outer;
    size_t size;
} TcHmac;

static void tc_hmac_init(TcHmac *m, TandemHash algo, const uint8_t *key, size_t keylen) {
    uint8_t pad[128]; // largest block size (SHA-512)
    uint8_t digest[64];
    size_t bs = tc_hash_block_size(algo);
    size_t ds = tandem_hash_size(algo);

    memset(pad, 0, sizeof pad);
    if (keylen > bs) {
        tandem_hash(algo, key, keylen, digest);
        memcpy(pad, digest, ds);
        tc_zero(digest, sizeof digest);
    } else if (keylen > 0) {
        memcpy(pad, key, keylen);
    }

    for (size_t i = 0; i < bs; i++) pad[i] ^= 0x36;
    tc_hash_init(&m->inner, algo);
    tc_hash_update(&m->inner, pad, bs);

    for (size_t i = 0; i < bs; i++) pad[i] ^= (uint8_t)(0x36 ^ 0x5c);
    tc_hash_init(&m->outer, algo);
    tc_hash_update(&m->outer, pad, bs);

    m->size = ds;
    tc_zero(pad, sizeof pad);
}

static void tc_hmac_final(TcHmac *m, uint8_t *out) {
    uint8_t digest[64];
    tc_hash_final(&m->inner, digest);
    tc_hash_update(&m->outer, digest, m->size);
    tc_hash_final(&m->outer, out);
    tc_zero(digest, sizeof digest);
}

// One-shot HMAC with a precomputed key; leaves `m` usable.
static void tc_hmac_compute(const TcHmac *m, const uint8_t *msg, size_t msglen,
                            uint8_t *out) {
    TcHmac t = *m;
    tc_hash_update(&t.inner, msg, msglen);
    tc_hmac_final(&t, out);
    tc_zero(&t, sizeof t);
}

void tandem_hmac(TandemHash algo, const uint8_t *key, size_t keylen,
                 const uint8_t *msg, size_t msglen, uint8_t *out, size_t *outlen) {
    TcHmac m;
    size_t ds = tandem_hash_size(algo);
    if (ds == 0 || !out) {
        if (outlen) *outlen = 0;
        return;
    }
    tc_hmac_init(&m, algo, key, keylen);
    tc_hash_update(&m.inner, msg, msglen);
    tc_hmac_final(&m, out);
    if (outlen) *outlen = ds;
    tc_zero(&m, sizeof m);
}

// ---- PBKDF2 (RFC 8018) --------------------------------------------------

void tandem_pbkdf2(TandemHash algo, const uint8_t *password, size_t pwlen,
                   const uint8_t *salt, size_t saltlen, uint32_t iterations,
                   uint8_t *out, size_t outlen) {
    TcHmac m;
    uint8_t u[64], t[64], tmp[64], ctr[4];
    size_t hlen = tandem_hash_size(algo);
    size_t done = 0;
    uint32_t block = 1;

    if (hlen == 0 || !out || outlen == 0) return;
    if (iterations == 0) iterations = 1;

    tc_hmac_init(&m, algo, password, pwlen);

    while (done < outlen) {
        size_t take = outlen - done;
        tc_store_be32(ctr, block);

        // U_1 = PRF(password, salt || INT_32_BE(block))
        {
            TcHmac w = m;
            tc_hash_update(&w.inner, salt, saltlen);
            tc_hash_update(&w.inner, ctr, 4);
            tc_hmac_final(&w, u);
            tc_zero(&w, sizeof w);
        }

        memcpy(t, u, hlen);
        for (uint32_t i = 1; i < iterations; i++) {
            tc_hmac_compute(&m, u, hlen, tmp);
            memcpy(u, tmp, hlen);
            for (size_t j = 0; j < hlen; j++) t[j] ^= u[j];
        }

        if (take > hlen) take = hlen;
        memcpy(out + done, t, take);
        done += take;
        block++; // wraps only beyond the (2^32 - 1) * hLen limit of the RFC
    }

    tc_zero(u, sizeof u);
    tc_zero(t, sizeof t);
    tc_zero(tmp, sizeof tmp);
    tc_zero(&m, sizeof m);
}

// ---- AES-256 (FIPS-197) -------------------------------------------------

static const uint8_t tc_sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static const uint8_t tc_inv_sbox[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
};

// AES-256: 14 rounds, 15 round keys of 16 bytes.
#define TC_AES_ROUNDS 14
#define TC_AES_RK_BYTES (16 * (TC_AES_ROUNDS + 1))

typedef struct {
    uint8_t rk[TC_AES_RK_BYTES];
} TcAesKey;

static inline uint8_t tc_xtime(uint8_t x) {
    return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1bu));
}

static uint8_t tc_gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (unsigned i = 0; i < 8; i++) {
        if (b & 1u) p ^= a;
        a = tc_xtime(a);
        b >>= 1;
    }
    return p;
}

static uint32_t tc_sub_word(uint32_t w) {
    return ((uint32_t)tc_sbox[(w >> 24) & 0xffu] << 24) |
           ((uint32_t)tc_sbox[(w >> 16) & 0xffu] << 16) |
           ((uint32_t)tc_sbox[(w >> 8) & 0xffu] << 8) |
           (uint32_t)tc_sbox[w & 0xffu];
}

static void tc_aes256_expand(TcAesKey *k, const uint8_t key[32]) {
    static const uint8_t rcon[8] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40};
    uint32_t w[60];

    for (unsigned i = 0; i < 8; i++) w[i] = tc_load_be32(key + 4 * i);
    for (unsigned i = 8; i < 60; i++) {
        uint32_t t = w[i - 1];
        if (i % 8 == 0) {
            t = (t << 8) | (t >> 24); // RotWord
            t = tc_sub_word(t) ^ ((uint32_t)rcon[i / 8] << 24);
        } else if (i % 8 == 4) {
            t = tc_sub_word(t);
        }
        w[i] = w[i - 8] ^ t;
    }
    for (unsigned i = 0; i < 60; i++) tc_store_be32(k->rk + 4 * i, w[i]);
    tc_zero(w, sizeof w);
}

static inline void tc_aes_add_round_key(uint8_t s[16], const uint8_t *rk) {
    for (unsigned i = 0; i < 16; i++) s[i] ^= rk[i];
}

// SubBytes and ShiftRows; state byte 4*col + row.
static void tc_aes_sub_shift(uint8_t s[16]) {
    uint8_t t[16];
    for (unsigned i = 0; i < 16; i++) t[i] = tc_sbox[s[i]];
    for (unsigned r = 0; r < 4; r++)
        for (unsigned c = 0; c < 4; c++) s[4 * c + r] = t[4 * ((c + r) & 3u) + r];
    tc_zero(t, sizeof t);
}

static void tc_aes_inv_sub_shift(uint8_t s[16]) {
    uint8_t t[16];
    for (unsigned i = 0; i < 16; i++) t[i] = tc_inv_sbox[s[i]];
    for (unsigned r = 0; r < 4; r++)
        for (unsigned c = 0; c < 4; c++) s[4 * c + r] = t[4 * ((c - r) & 3u) + r];
    tc_zero(t, sizeof t);
}

static void tc_aes_mix_columns(uint8_t s[16]) {
    for (unsigned c = 0; c < 4; c++) {
        uint8_t *p = s + 4 * c;
        uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        uint8_t x = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
        p[0] = (uint8_t)(a0 ^ x ^ tc_xtime((uint8_t)(a0 ^ a1)));
        p[1] = (uint8_t)(a1 ^ x ^ tc_xtime((uint8_t)(a1 ^ a2)));
        p[2] = (uint8_t)(a2 ^ x ^ tc_xtime((uint8_t)(a2 ^ a3)));
        p[3] = (uint8_t)(a3 ^ x ^ tc_xtime((uint8_t)(a3 ^ a0)));
    }
}

static void tc_aes_inv_mix_columns(uint8_t s[16]) {
    for (unsigned c = 0; c < 4; c++) {
        uint8_t *p = s + 4 * c;
        uint8_t a0 = p[0], a1 = p[1], a2 = p[2], a3 = p[3];
        p[0] = (uint8_t)(tc_gmul(a0, 14) ^ tc_gmul(a1, 11) ^ tc_gmul(a2, 13) ^ tc_gmul(a3, 9));
        p[1] = (uint8_t)(tc_gmul(a0, 9) ^ tc_gmul(a1, 14) ^ tc_gmul(a2, 11) ^ tc_gmul(a3, 13));
        p[2] = (uint8_t)(tc_gmul(a0, 13) ^ tc_gmul(a1, 9) ^ tc_gmul(a2, 14) ^ tc_gmul(a3, 11));
        p[3] = (uint8_t)(tc_gmul(a0, 11) ^ tc_gmul(a1, 13) ^ tc_gmul(a2, 9) ^ tc_gmul(a3, 14));
    }
}

// `in` and `out` may alias.
static void tc_aes_encrypt_block(const uint8_t rk[TC_AES_RK_BYTES], const uint8_t in[16],
                                 uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16);
    tc_aes_add_round_key(s, rk);
    for (unsigned r = 1; r < TC_AES_ROUNDS; r++) {
        tc_aes_sub_shift(s);
        tc_aes_mix_columns(s);
        tc_aes_add_round_key(s, rk + 16 * r);
    }
    tc_aes_sub_shift(s);
    tc_aes_add_round_key(s, rk + 16 * TC_AES_ROUNDS);
    memcpy(out, s, 16);
    tc_zero(s, sizeof s);
}

static void tc_aes_decrypt_block(const uint8_t rk[TC_AES_RK_BYTES], const uint8_t in[16],
                                 uint8_t out[16]) {
    uint8_t s[16];
    memcpy(s, in, 16);
    tc_aes_add_round_key(s, rk + 16 * TC_AES_ROUNDS);
    for (unsigned r = TC_AES_ROUNDS - 1; r >= 1; r--) {
        tc_aes_inv_sub_shift(s);
        tc_aes_add_round_key(s, rk + 16 * r);
        tc_aes_inv_mix_columns(s);
    }
    tc_aes_inv_sub_shift(s);
    tc_aes_add_round_key(s, rk);
    memcpy(out, s, 16);
    tc_zero(s, sizeof s);
}

void tandem_aes256_encrypt_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]) {
    TcAesKey k;
    tc_aes256_expand(&k, key);
    tc_aes_encrypt_block(k.rk, in, out);
    tc_zero(&k, sizeof k);
}

void tandem_aes256_decrypt_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]) {
    TcAesKey k;
    tc_aes256_expand(&k, key);
    tc_aes_decrypt_block(k.rk, in, out);
    tc_zero(&k, sizeof k);
}

// ---- AES-256-GCM (SP 800-38D) -------------------------------------------

// GHASH over GF(2^128) with the bit order of the specification: the leftmost
// bit of the block is the most significant coefficient.
typedef struct {
    uint64_t hh, hl; // the hash subkey H
    uint64_t yh, yl; // running value
    uint8_t buf[16];
    size_t used;
} TcGhash;

static void tc_ghash_mul(uint64_t *zh, uint64_t *zl, uint64_t hh, uint64_t hl) {
    uint64_t vh = hh, vl = hl;
    uint64_t xh = 0, xl = 0;
    for (unsigned i = 0; i < 128; i++) {
        uint64_t bit = (i < 64) ? (*zh >> (63u - i)) & 1u : (*zl >> (127u - i)) & 1u;
        uint64_t mask = 0 - bit; // branch-free select
        xh ^= vh & mask;
        xl ^= vl & mask;
        uint64_t lsb = vl & 1u;
        vl = (vl >> 1) | (vh << 63);
        vh >>= 1;
        vh ^= ((uint64_t)0xe1 << 56) & (0 - lsb); // R = 11100001 || 0^120
    }
    *zh = xh;
    *zl = xl;
}

static void tc_ghash_reset(TcGhash *g) {
    g->yh = 0;
    g->yl = 0;
    g->used = 0;
}

static void tc_ghash_block(TcGhash *g, const uint8_t block[16]) {
    g->yh ^= tc_load_be64(block);
    g->yl ^= tc_load_be64(block + 8);
    tc_ghash_mul(&g->yh, &g->yl, g->hh, g->hl);
}

static void tc_ghash_update(TcGhash *g, const uint8_t *p, size_t n) {
    if (n == 0) return;
    if (g->used) {
        size_t take = 16 - g->used;
        if (take > n) take = n;
        memcpy(g->buf + g->used, p, take);
        g->used += take;
        p += take;
        n -= take;
        if (g->used < 16) return;
        tc_ghash_block(g, g->buf);
        g->used = 0;
    }
    for (; n >= 16; n -= 16, p += 16) tc_ghash_block(g, p);
    if (n) {
        memcpy(g->buf, p, n);
        g->used = n;
    }
}

// Completes a partial block with zeros, as the specification requires.
static void tc_ghash_pad(TcGhash *g) {
    if (g->used) {
        memset(g->buf + g->used, 0, 16 - g->used);
        tc_ghash_block(g, g->buf);
        g->used = 0;
    }
}

static void tc_ghash_value(const TcGhash *g, uint8_t out[16]) {
    tc_store_be64(out, g->yh);
    tc_store_be64(out + 8, g->yl);
}

// Derives H and J0, the counter block the tag is masked with.
static void tc_gcm_setup(TcGhash *g, const TcAesKey *k, const uint8_t *iv, size_t ivlen,
                         uint8_t j0[16]) {
    uint8_t zero[16];
    uint8_t lenblk[16];

    memset(zero, 0, sizeof zero);
    tc_aes_encrypt_block(k->rk, zero, zero); // H = AES_K(0^128)
    g->hh = tc_load_be64(zero);
    g->hl = tc_load_be64(zero + 8);
    tc_ghash_reset(g);

    if (ivlen == 12) {
        memcpy(j0, iv, 12);
        j0[12] = 0;
        j0[13] = 0;
        j0[14] = 0;
        j0[15] = 1;
    } else {
        // J0 = GHASH_H(IV || 0^(s+64) || [len(IV)]_64)
        tc_ghash_update(g, iv, ivlen);
        tc_ghash_pad(g);
        memset(lenblk, 0, sizeof lenblk);
        tc_store_be64(lenblk + 8, (uint64_t)ivlen << 3);
        tc_ghash_block(g, lenblk);
        tc_ghash_value(g, j0);
    }
    tc_zero(zero, sizeof zero);
}

// Counter mode: the last 32 bits of the block are incremented, wrapping.
static void tc_gcm_ctr(const TcAesKey *k, const uint8_t j0[16], const uint8_t *in,
                       size_t len, uint8_t *out) {
    uint8_t ctr[16];
    uint8_t ks[16];
    memcpy(ctr, j0, 16);
    for (size_t off = 0; off < len; off += 16) {
        size_t n = len - off;
        uint32_t c = tc_load_be32(ctr + 12) + 1u;
        tc_store_be32(ctr + 12, c);
        tc_aes_encrypt_block(k->rk, ctr, ks);
        if (n > 16) n = 16;
        for (size_t i = 0; i < n; i++) out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
    }
    tc_zero(ctr, sizeof ctr);
    tc_zero(ks, sizeof ks);
}

static void tc_gcm_tag(TcGhash *g, const TcAesKey *k, const uint8_t j0[16],
                       const uint8_t *aad, size_t aadlen, const uint8_t *ct, size_t ctlen,
                       uint8_t tag[16]) {
    uint8_t lenblk[16];
    uint8_t ek[16];
    uint8_t y[16];

    tc_ghash_reset(g);
    tc_ghash_update(g, aad, aadlen);
    tc_ghash_pad(g);
    tc_ghash_update(g, ct, ctlen);
    tc_ghash_pad(g);

    tc_store_be64(lenblk, (uint64_t)aadlen << 3);
    tc_store_be64(lenblk + 8, (uint64_t)ctlen << 3);
    tc_ghash_block(g, lenblk);
    tc_ghash_value(g, y);

    tc_aes_encrypt_block(k->rk, j0, ek);
    for (unsigned i = 0; i < 16; i++) tag[i] = (uint8_t)(y[i] ^ ek[i]);

    tc_zero(ek, sizeof ek);
    tc_zero(y, sizeof y);
}

static bool tc_gcm_args(const uint8_t *key, const uint8_t *iv, size_t ivlen,
                        const uint8_t *aad, size_t aadlen, const uint8_t *in,
                        size_t inlen, const uint8_t *out, const uint8_t *tag) {
    if (!key || !iv || ivlen == 0 || !tag) return false;
    if (aadlen > 0 && !aad) return false;
    if (inlen > 0 && (!in || !out)) return false;
    return true;
}

bool tandem_aes256_gcm_encrypt(const uint8_t key[32], const uint8_t *iv, size_t ivlen,
                               const uint8_t *aad, size_t aadlen,
                               const uint8_t *pt, size_t ptlen,
                               uint8_t *ct, uint8_t tag[16]) {
    TcAesKey k;
    TcGhash g;
    uint8_t j0[16];
    bool ok;

    if (!tc_gcm_args(key, iv, ivlen, aad, aadlen, pt, ptlen, ct, tag)) return false;

    tc_aes256_expand(&k, key);
    tc_gcm_setup(&g, &k, iv, ivlen, j0);
    tc_gcm_ctr(&k, j0, pt, ptlen, ct);
    tc_gcm_tag(&g, &k, j0, aad, aadlen, ct, ptlen, tag);
    ok = true;

    tc_zero(&k, sizeof k);
    tc_zero(&g, sizeof g);
    tc_zero(j0, sizeof j0);
    return ok;
}

bool tandem_aes256_gcm_decrypt(const uint8_t key[32], const uint8_t *iv, size_t ivlen,
                               const uint8_t *aad, size_t aadlen,
                               const uint8_t *ct, size_t ctlen,
                               const uint8_t tag[16], uint8_t *pt) {
    TcAesKey k;
    TcGhash g;
    uint8_t j0[16];
    uint8_t want[16];
    bool ok;

    if (!tc_gcm_args(key, iv, ivlen, aad, aadlen, ct, ctlen, pt, tag)) return false;

    tc_aes256_expand(&k, key);
    tc_gcm_setup(&g, &k, iv, ivlen, j0);
    tc_gcm_tag(&g, &k, j0, aad, aadlen, ct, ctlen, want);

    // Authenticate before releasing any plaintext.
    ok = tc_ct_eq(want, tag, 16);
    if (ok) tc_gcm_ctr(&k, j0, ct, ctlen, pt);

    tc_zero(&k, sizeof k);
    tc_zero(&g, sizeof g);
    tc_zero(j0, sizeof j0);
    tc_zero(want, sizeof want);
    return ok;
}

// ---- random -------------------------------------------------------------

// The only mutable global in this file: a handle opened on first use.
static struct {
    int fd;    // /dev/urandom, -1 when not open
    int state; // 0 untried, 1 open, -1 unavailable
} tc_rng = {-1, 0};

static bool tc_random_fill(uint8_t *out, size_t len) {
    size_t got = 0;

#ifdef TC_HAVE_SYS_RANDOM
    while (got < len) {
        ssize_t r = getrandom(out + got, len - got, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            break; // fall back to /dev/urandom for the rest
        }
        got += (size_t)r;
    }
    if (got == len) return true;
#endif

    if (tc_rng.state == 0) {
        int flags = O_RDONLY;
#ifdef O_CLOEXEC
        flags |= O_CLOEXEC;
#endif
        tc_rng.fd = open("/dev/urandom", flags);
        tc_rng.state = (tc_rng.fd >= 0) ? 1 : -1;
    }
    if (tc_rng.state != 1) return false;

    while (got < len) {
        ssize_t r = read(tc_rng.fd, out + got, len - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        got += (size_t)r;
    }
    return true;
}

bool tandem_random_bytes(uint8_t *out, size_t len) {
    if (len == 0) return true;
    if (!out) return false;
    return tc_random_fill(out, len);
}

uint64_t tandem_random_below(uint64_t min, uint64_t max) {
    uint64_t range, limit, r;
    uint8_t b[8];

    if (min >= max) return min;
    range = max - min;

    // Reject the low `2^64 mod range` values so the remainder is uniform.
    limit = (UINT64_MAX - range + 1u) % range;
    do {
        if (!tc_random_fill(b, sizeof b)) return min;
        r = tc_load_be64(b);
    } while (r < limit);

    tc_zero(b, sizeof b);
    return min + (r % range);
}

bool tandem_uuid_v4(char *out) {
    static const char digits[] = "0123456789abcdef";
    static const unsigned dashes[5] = {8, 13, 18, 23};
    uint8_t b[16];
    size_t o = 0;
    size_t d = 0;

    if (!out) return false;
    if (!tc_random_fill(b, sizeof b)) return false;

    b[6] = (uint8_t)((b[6] & 0x0fu) | 0x40u); // version 4
    b[8] = (uint8_t)((b[8] & 0x3fu) | 0x80u); // variant 10xx

    for (size_t i = 0; i < 16; i++) {
        if (d < 5 && o == dashes[d]) {
            out[o++] = '-';
            d++;
        }
        out[o++] = digits[b[i] >> 4];
        out[o++] = digits[b[i] & 15u];
    }
    out[o] = '\0';
    tc_zero(b, sizeof b);
    return o == 36;
}

// ---- self-test ----------------------------------------------------------
//
// Build with -DTANDEM_CRYPTO_SELFTEST to get a standalone binary that checks
// the published test vectors. It prints one "ok" or "FAIL" line per check and
// exits non-zero if anything failed.

#ifdef TANDEM_CRYPTO_SELFTEST

#include <stdio.h>
#include <stdlib.h>

static void tc_st_report(int *fails, const char *name, bool ok) {
    printf("%-4s %s\n", ok ? "ok" : "FAIL", name);
    if (!ok) *fails += 1;
}

// Independent hex comparison, so a bug in tandem_hex_encode cannot mask one in
// a digest.
static bool tc_st_hex_eq(const uint8_t *got, size_t n, const char *want) {
    static const char digits[] = "0123456789abcdef";
    if (strlen(want) != n * 2) return false;
    for (size_t i = 0; i < n; i++) {
        if (want[2 * i] != digits[got[i] >> 4]) return false;
        if (want[2 * i + 1] != digits[got[i] & 15u]) return false;
    }
    return true;
}

// Independent hex decoding for building test inputs.
static size_t tc_st_unhex(const char *hex, uint8_t *out) {
    static const char digits[] = "0123456789abcdef";
    size_t n = strlen(hex) / 2;
    for (size_t i = 0; i < n; i++) {
        const char *hi = strchr(digits, hex[2 * i]);
        const char *lo = strchr(digits, hex[2 * i + 1]);
        if (!hi || !lo) {
            fprintf(stderr, "bad test input %s\n", hex);
            exit(2);
        }
        out[i] = (uint8_t)((int)(hi - digits) * 16 + (int)(lo - digits));
    }
    return n;
}

static void tc_st_hash(int *fails, const char *name, TandemHash algo,
                       const uint8_t *data, size_t len, const char *want) {
    uint8_t out[64];
    tandem_hash(algo, data, len, out);
    tc_st_report(fails, name, tc_st_hex_eq(out, tandem_hash_size(algo), want));
}

static void tc_st_hmac(int *fails, const char *name, TandemHash algo,
                       const uint8_t *key, size_t keylen, const uint8_t *msg,
                       size_t msglen, const char *want) {
    uint8_t out[64];
    size_t outlen = 0;
    tandem_hmac(algo, key, keylen, msg, msglen, out, &outlen);
    tc_st_report(fails, name, outlen == tandem_hash_size(algo) &&
                                 tc_st_hex_eq(out, outlen, want));
}

static void tc_st_pbkdf2(int *fails, const char *name, TandemHash algo,
                         const uint8_t *pw, size_t pwlen, const uint8_t *salt,
                         size_t saltlen, uint32_t iters, size_t dklen,
                         const char *want) {
    uint8_t out[128];
    tandem_pbkdf2(algo, pw, pwlen, salt, saltlen, iters, out, dklen);
    tc_st_report(fails, name, tc_st_hex_eq(out, dklen, want));
}

// Encrypts, checks the tag (and the ciphertext when it is short enough to
// embed), decrypts, and checks that tampering is rejected.
static void tc_st_gcm(int *fails, const char *name, const uint8_t key[32],
                      const uint8_t *iv, size_t ivlen, const uint8_t *aad,
                      size_t aadlen, const uint8_t *pt, size_t ptlen,
                      const char *want_ct, const char *want_tag) {
    uint8_t ct[2048], back[2048], bad[2048];
    uint8_t tag[16], tampered[16];
    bool ok = true;

    if (ptlen > sizeof ct) {
        tc_st_report(fails, name, false);
        return;
    }

    if (!tandem_aes256_gcm_encrypt(key, iv, ivlen, aad, aadlen, pt, ptlen, ct, tag))
        ok = false;
    if (want_ct && !tc_st_hex_eq(ct, ptlen, want_ct)) ok = false;
    if (!tc_st_hex_eq(tag, 16, want_tag)) ok = false;

    if (!tandem_aes256_gcm_decrypt(key, iv, ivlen, aad, aadlen, ct, ptlen, tag, back))
        ok = false;
    if (ptlen && memcmp(back, pt, ptlen) != 0) ok = false;

    // A flipped tag byte must be rejected.
    memcpy(tampered, tag, 16);
    tampered[0] ^= 0x01u;
    if (tandem_aes256_gcm_decrypt(key, iv, ivlen, aad, aadlen, ct, ptlen, tampered, back))
        ok = false;

    // A flipped ciphertext byte must be rejected.
    if (ptlen) {
        memcpy(bad, ct, ptlen);
        bad[ptlen - 1] ^= 0x80u;
        if (tandem_aes256_gcm_decrypt(key, iv, ivlen, aad, aadlen, bad, ptlen, tag, back))
            ok = false;
        // A flipped AAD byte must be rejected too.
        if (aadlen) {
            uint8_t badaad[256];
            if (aadlen <= sizeof badaad) {
                memcpy(badaad, aad, aadlen);
                badaad[aadlen - 1] ^= 0x01u;
                if (tandem_aes256_gcm_decrypt(key, iv, ivlen, badaad, aadlen, ct, ptlen,
                                              tag, back))
                    ok = false;
            }
        }
    }

    tc_st_report(fails, name, ok);
}

static bool tc_st_b64_reject(const char *text, bool url_safe) {
    uint8_t out[64];
    return tandem_base64_decode(text, strlen(text), out, url_safe) < 0;
}

static void tc_st_base64(int *fails) {
    static const char *const vec[] = {"", "f", "fo", "foo", "foob", "fooba", "foobar"};
    static const char *const enc[] = {"", "Zg==", "Zm8=", "Zm9v", "Zm9vYg==",
                                      "Zm9vYmE=", "Zm9vYmFy"};
    bool ok = true;
    uint8_t buf[512];
    char text[1024];

    // RFC 4648 section 10.
    for (unsigned i = 0; i < 7; i++) {
        size_t n = strlen(vec[i]);
        uint8_t dec[16];
        long w = tandem_base64_encode((const uint8_t *)vec[i], n, text, false);
        if (w != (long)strlen(enc[i]) || strcmp(text, enc[i]) != 0) ok = false;
        if (tandem_base64_decode(enc[i], strlen(enc[i]), dec, false) != (long)n ||
            memcmp(dec, vec[i], n) != 0)
            ok = false;
    }
    tc_st_report(fails, "base64 RFC 4648 vectors", ok);

    // URL-safe alphabet.
    ok = true;
    {
        uint8_t three[3] = {0xfb, 0xff, 0xbf};
        if (tandem_base64_encode(three, 3, text, false) != 4 ||
            strcmp(text, "+/+/") != 0)
            ok = false;
        if (tandem_base64_encode(three, 3, text, true) != 4 ||
            strcmp(text, "-_-_") != 0)
            ok = false;
        if (tandem_base64_decode("-_-_", 4, buf, true) != 3 ||
            memcmp(buf, three, 3) != 0)
            ok = false;
        // The other alphabet must be rejected when a variant is selected.
        if (!tc_st_b64_reject("-_-_", false)) ok = false;
        if (!tc_st_b64_reject("+/+/", true)) ok = false;
    }
    tc_st_report(fails, "base64 url-safe alphabet", ok);

    // Padding, whitespace and unpadded input.
    ok = true;
    if (tandem_base64_decode("Zm9v", 4, buf, false) != 3 || memcmp(buf, "foo", 3) != 0)
        ok = false;
    if (tandem_base64_decode("Zg", 2, buf, false) != 1 || buf[0] != 'f') ok = false;
    {
        static const char spaced[] = " Zm 9v\n\r\t";
        if (tandem_base64_decode(spaced, strlen(spaced), buf, false) != 3 ||
            memcmp(buf, "foo", 3) != 0)
            ok = false;
    }
    if (tandem_base64_decode("", 0, buf, false) != 0) ok = false;
    tc_st_report(fails, "base64 unpadded and whitespace", ok);

    // Invalid input.
    ok = true;
    if (!tc_st_b64_reject("Z", false)) ok = false;         // lone final character
    if (!tc_st_b64_reject("Zg=", false)) ok = false;       // padding does not complete
    if (!tc_st_b64_reject("Zm9v=", false)) ok = false;     // excess padding
    if (!tc_st_b64_reject("Zm9v==", false)) ok = false;    // excess padding
    if (!tc_st_b64_reject("Zm9v===", false)) ok = false;   // too much padding
    if (!tc_st_b64_reject("====", false)) ok = false;      // padding only
    if (!tc_st_b64_reject("Zm9v=Zg==", false)) ok = false; // data after padding
    if (!tc_st_b64_reject("Zm9v*", false)) ok = false;     // invalid character
    if (!tc_st_b64_reject("Zm9v\n!", false)) ok = false;   // invalid after whitespace
    if (tandem_base64_decode("Zm9v", 4, NULL, false) != -1) ok = false;
    if (tandem_base64_encode(NULL, 4, text, false) != -1) ok = false;
    tc_st_report(fails, "base64 rejects invalid input", ok);

    // Round trip of random binary data, both alphabets.
    ok = true;
    for (unsigned trial = 0; trial < 200; trial++) {
        uint8_t dec[512];
        size_t n = (size_t)(trial * 7u + 3u) % 300u;
        long w;
        if (!tandem_random_bytes(buf, n)) {
            ok = false;
            break;
        }
        for (unsigned variant = 0; variant < 2; variant++) {
            w = tandem_base64_encode(buf, n, text, variant == 1);
            if (w != (long)(4 * ((n + 2) / 3))) ok = false;
            if (tandem_base64_decode(text, (size_t)w, dec, variant == 1) != (long)n ||
                (n && memcmp(dec, buf, n) != 0))
                ok = false;
        }
    }
    tc_st_report(fails, "base64 round trip of random data", ok);
}

static void tc_st_hex(int *fails) {
    uint8_t buf[64], dec[64];
    char text[160];
    bool ok = true;

    if (tandem_hex_encode((const uint8_t *)"\x00\xff\x10", 3, text) != 6 ||
        strcmp(text, "00ff10") != 0)
        ok = false;
    if (tandem_hex_decode("00FF10", 6, dec) != 3 || dec[0] != 0x00 ||
        dec[1] != 0xff || dec[2] != 0x10)
        ok = false;
    tc_st_report(fails, "hex known vectors", ok);

    ok = true;
    for (unsigned trial = 0; trial < 100; trial++) {
        size_t n = (size_t)(trial * 3u + 1u) % 64u;
        if (!tandem_random_bytes(buf, n)) {
            ok = false;
            break;
        }
        if (tandem_hex_encode(buf, n, text) != 2 * n) ok = false;
        if (tandem_hex_decode(text, 2 * n, dec) != (long)n ||
            (n && memcmp(dec, buf, n) != 0))
            ok = false;
    }
    tc_st_report(fails, "hex round trip of random data", ok);

    ok = true;
    if (tandem_hex_decode("0", 1, dec) != -1) ok = false;   // odd length
    if (tandem_hex_decode("abc", 3, dec) != -1) ok = false; // odd length
    if (tandem_hex_decode("0g", 2, dec) != -1) ok = false;  // non-hex digit
    if (tandem_hex_decode("zz", 2, dec) != -1) ok = false;  // non-hex digit
    if (tandem_hex_decode("00 1", 4, dec) != -1) ok = false; // no whitespace allowed
    tc_st_report(fails, "hex rejects invalid input", ok);
}

static void tc_st_random(int *fails) {
    uint8_t b[32];
    char uuid[40];
    bool ok = true;
    uint64_t seen = 0;

    memset(b, 0xaa, sizeof b);
    if (!tandem_random_bytes(b, sizeof b)) ok = false;
    {
        bool changed = false;
        for (unsigned i = 0; i < sizeof b; i++)
            if (b[i] != 0xaa) changed = true;
        if (!changed) ok = false; // the buffer was left untouched
    }
    tc_st_report(fails, "random bytes fill 32 bytes", ok);

    ok = true;
    if (!tandem_uuid_v4(uuid)) ok = false;
    if (strlen(uuid) != 36) ok = false;
    for (unsigned i = 0; i < 36 && ok; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (uuid[i] != '-') ok = false;
        } else {
            char c = uuid[i];
            bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            if (!hex) ok = false;
        }
    }
    if (uuid[14] != '4') ok = false; // version
    if (uuid[19] != '8' && uuid[19] != '9' && uuid[19] != 'a' && uuid[19] != 'b')
        ok = false; // variant
    tc_st_report(fails, "uuid v4 format and bits", ok);

    ok = true;
    if (tandem_random_below(5, 5) != 5) ok = false;
    if (tandem_random_below(9, 3) != 9) ok = false;
    if (tandem_random_below(0, 0) != 0) ok = false;
    for (unsigned i = 0; i < 2000; i++) {
        uint64_t v = tandem_random_below(0, 10);
        if (v >= 10) ok = false;
        seen |= 1u << v;
    }
    if (seen != 0x3ffu) ok = false; // every value in [0, 10) was produced
    tc_st_report(fails, "random_below range and coverage", ok);
}

int main(void) {
    int fails = 0;
    uint8_t *million;
    uint8_t key[32], iv[64], aad[64], pt[2048];

    million = malloc(1000000);
    if (!million) {
        fprintf(stderr, "out of memory\n");
        return 2;
    }
    memset(million, 'a', 1000000);

    // ---- algorithm table ----
    {
        TandemHash a = TANDEM_HASH_MD5;
        bool ok = tandem_hash_size(TANDEM_HASH_MD5) == 16 &&
                  tandem_hash_size(TANDEM_HASH_SHA1) == 20 &&
                  tandem_hash_size(TANDEM_HASH_SHA256) == 32 &&
                  tandem_hash_size(TANDEM_HASH_SHA512) == 64 &&
                  tandem_hash_size((TandemHash)9) == 0;
        ok = ok && tandem_hash_from_name("md5", &a) && a == TANDEM_HASH_MD5;
        ok = ok && tandem_hash_from_name("SHA1", &a) && a == TANDEM_HASH_SHA1;
        ok = ok && tandem_hash_from_name("Sha256", &a) && a == TANDEM_HASH_SHA256;
        ok = ok && tandem_hash_from_name("sHa512", &a) && a == TANDEM_HASH_SHA512;
        ok = ok && !tandem_hash_from_name("sha-256", &a) && a == TANDEM_HASH_SHA512;
        ok = ok && !tandem_hash_from_name("", &a);
        ok = ok && !tandem_hash_from_name("sha3", &a);
        ok = ok && !tandem_hash_from_name(NULL, &a);
        tc_st_report(&fails, "hash size and name table", ok);
    }

    // ---- MD5, RFC 1321 appendix A.5 ----
    tc_st_hash(&fails, "md5 \"\"", TANDEM_HASH_MD5, (const uint8_t *)"", 0,
               "d41d8cd98f00b204e9800998ecf8427e");
    tc_st_hash(&fails, "md5 \"abc\"", TANDEM_HASH_MD5, (const uint8_t *)"abc", 3,
               "900150983cd24fb0d6963f7d28e17f72");
    tc_st_hash(&fails, "md5 \"message digest\"", TANDEM_HASH_MD5,
               (const uint8_t *)"message digest", 14,
               "f96b697d7cb7938d525a2f31aaf161d0");
    tc_st_hash(&fails, "md5 a-z", TANDEM_HASH_MD5,
               (const uint8_t *)"abcdefghijklmnopqrstuvwxyz", 26,
               "c3fcd3d76192e4007dfb496cca67e13b");
    tc_st_hash(&fails, "md5 A-Z a-z 0-9 (62)", TANDEM_HASH_MD5,
               (const uint8_t *)"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                "abcdefghijklmnopqrstuvwxyz0123456789",
               62, "d174ab98d277d9f5a5611c2c9f419d9f");
    tc_st_hash(&fails, "md5 \"1234567890\" x 8 (80)", TANDEM_HASH_MD5,
               (const uint8_t *)"1234567890123456789012345678901234567890"
                                "1234567890123456789012345678901234567890",
               80, "57edf4a22be3c955ac49da2e2107b67a");

    // ---- SHA-1 ----
    tc_st_hash(&fails, "sha1 \"\"", TANDEM_HASH_SHA1, (const uint8_t *)"", 0,
               "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    tc_st_hash(&fails, "sha1 \"abc\"", TANDEM_HASH_SHA1, (const uint8_t *)"abc", 3,
               "a9993e364706816aba3e25717850c26c9cd0d89d");
    tc_st_hash(&fails, "sha1 two blocks", TANDEM_HASH_SHA1,
               (const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
               56, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    tc_st_hash(&fails, "sha1 1,000,000 x 'a'", TANDEM_HASH_SHA1, million, 1000000,
               "34aa973cd4c4daa4f61eeb2bdbad27316534016f");

    // ---- SHA-256 ----
    tc_st_hash(&fails, "sha256 \"\"", TANDEM_HASH_SHA256, (const uint8_t *)"", 0,
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    tc_st_hash(&fails, "sha256 \"abc\"", TANDEM_HASH_SHA256, (const uint8_t *)"abc", 3,
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    tc_st_hash(&fails, "sha256 two blocks", TANDEM_HASH_SHA256,
               (const uint8_t *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
               56, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    tc_st_hash(&fails, "sha256 1,000,000 x 'a'", TANDEM_HASH_SHA256, million, 1000000,
               "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    // ---- SHA-512 ----
    tc_st_hash(&fails, "sha512 \"\"", TANDEM_HASH_SHA512, (const uint8_t *)"", 0,
               "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
               "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e");
    tc_st_hash(&fails, "sha512 \"abc\"", TANDEM_HASH_SHA512, (const uint8_t *)"abc", 3,
               "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
               "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
    tc_st_hash(&fails, "sha512 two blocks", TANDEM_HASH_SHA512,
               (const uint8_t *)"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                                "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
               112,
               "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
               "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909");
    tc_st_hash(&fails, "sha512 1,000,000 x 'a'", TANDEM_HASH_SHA512, million, 1000000,
               "e718483d0ce769644e2e42c7bc15b4638e1f98b13b2044285632a803afa973eb"
               "de0ff244877ea60a4cb0432ce577c31beb009c5c2c49aa2e4eadb217ad8cc09b");

    // ---- HMAC, RFC 4231 (SHA-256 and SHA-512) ----
    {
        uint8_t k20[20], ka20[20], k131[131], k25[25], d50[50], c50[50];
        memset(k20, 0x0b, sizeof k20);   // case 1 key
        memset(ka20, 0xaa, sizeof ka20); // case 3 key
        memset(k131, 0x0c, sizeof k131);
        memset(d50, 0xdd, sizeof d50); // case 3 data
        memset(c50, 0xcd, sizeof c50); // case 4 data
        for (unsigned i = 0; i < 25; i++) k25[i] = (uint8_t)(i + 1);

        tc_st_hmac(&fails, "hmac-sha256 RFC 4231 case 1", TANDEM_HASH_SHA256, k20, 20,
                   (const uint8_t *)"Hi There", 8,
                   "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
        tc_st_hmac(&fails, "hmac-sha512 RFC 4231 case 1", TANDEM_HASH_SHA512, k20, 20,
                   (const uint8_t *)"Hi There", 8,
                   "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
                   "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854");
        tc_st_hmac(&fails, "hmac-sha256 RFC 4231 case 2", TANDEM_HASH_SHA256,
                   (const uint8_t *)"Jefe", 4,
                   (const uint8_t *)"what do ya want for nothing?", 28,
                   "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
        tc_st_hmac(&fails, "hmac-sha512 RFC 4231 case 2", TANDEM_HASH_SHA512,
                   (const uint8_t *)"Jefe", 4,
                   (const uint8_t *)"what do ya want for nothing?", 28,
                   "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea250554"
                   "9758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737");
        tc_st_hmac(&fails, "hmac-sha256 RFC 4231 case 3", TANDEM_HASH_SHA256, ka20, 20,
                   d50, 50,
                   "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");
        tc_st_hmac(&fails, "hmac-sha512 RFC 4231 case 3", TANDEM_HASH_SHA512, ka20, 20,
                   d50, 50,
                   "fa73b0089d56a284efb0f0756c890be9b1b5dbdd8ee81a3655f83e33b2279d39"
                   "bf3e848279a722c806b485a47e67c807b946a337bee8942674278859e13292fb");
        tc_st_hmac(&fails, "hmac-sha256 RFC 4231 case 4", TANDEM_HASH_SHA256, k25, 25,
                   c50, 50,
                   "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b");
        tc_st_hmac(&fails, "hmac-sha512 RFC 4231 case 4", TANDEM_HASH_SHA512, k25, 25,
                   c50, 50,
                   "b0ba465637458c6990e5a8c5f61d4af7e576d97ff94b872de76f8050361ee3db"
                   "a91ca5c11aa25eb4d679275cc5788063a5f19741120c4f2de2adebeb10a298dd");
        // Cases 5 and 6 use keys longer than the block size, so the key is
        // hashed first.
        tc_st_hmac(&fails, "hmac-sha256 RFC 4231 case 5", TANDEM_HASH_SHA256, k131, 131,
                   (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First",
                   54,
                   "bfe19bf98b9ea1f50730c5a29f4d298e81277ab2d737bc481c538024f52a4a83");
        tc_st_hmac(&fails, "hmac-sha512 RFC 4231 case 5", TANDEM_HASH_SHA512, k131, 131,
                   (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First",
                   54,
                   "19a9efffbd505acd46283b4662329393c96ab65013da1d48f5af4b25da75264"
                   "b948f007da1ac47938ede36d55417d1477b13b580fc172279b91cd4cae1763226");
        memset(k131, 0xaa, sizeof k131);
        tc_st_hmac(&fails, "hmac-sha256 RFC 4231 case 6", TANDEM_HASH_SHA256, k131, 131,
                   (const uint8_t *)"Test Using Larger Than Block-Size Key and Larger Than "
                                    "One Block-Size Data",
                   73,
                   "c9731f25665706dab8200d9ce68fad2cbac48efc4a5f72292e4eeb81e7d29298");
        tc_st_hmac(&fails, "hmac-sha512 RFC 4231 case 6", TANDEM_HASH_SHA512, k131, 131,
                   (const uint8_t *)"Test Using Larger Than Block-Size Key and Larger Than "
                                    "One Block-Size Data",
                   73,
                   "3ff49acd866b4ce9eac70d4afbdcba1b93025e79f5bc5748bce70d097939d4a7"
                   "f83be52dfc0cd0bc43d60e6d542e8d33cff7601dfac31d36c73c542836d7e15c");
    }

    // ---- HMAC, RFC 2202 (MD5 and SHA-1) ----
    {
        uint8_t k16[16], k80[80], d50[50];
        memset(k16, 0x0b, sizeof k16);
        memset(d50, 0xdd, sizeof d50);

        tc_st_hmac(&fails, "hmac-md5 RFC 2202 case 1", TANDEM_HASH_MD5, k16, 16,
                   (const uint8_t *)"Hi There", 8, "9294727a3638bb1c13f48ef8158bfc9d");
        tc_st_hmac(&fails, "hmac-sha1 RFC 2202 case 1", TANDEM_HASH_SHA1, k16, 16,
                   (const uint8_t *)"Hi There", 8, "675b0b3a1b4ddf4e124872da6c2f632bfed957e9");
        tc_st_hmac(&fails, "hmac-md5 RFC 2202 case 2", TANDEM_HASH_MD5,
                   (const uint8_t *)"Jefe", 4,
                   (const uint8_t *)"what do ya want for nothing?", 28,
                   "750c783e6ab0b503eaa86e310a5db738");
        tc_st_hmac(&fails, "hmac-sha1 RFC 2202 case 2", TANDEM_HASH_SHA1,
                   (const uint8_t *)"Jefe", 4,
                   (const uint8_t *)"what do ya want for nothing?", 28,
                   "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
        memset(k16, 0xaa, sizeof k16);
        tc_st_hmac(&fails, "hmac-md5 RFC 2202 case 3", TANDEM_HASH_MD5, k16, 16, d50, 50,
                   "56be34521d144c88dbb8c733f0e8b3f6");
        tc_st_hmac(&fails, "hmac-sha1 RFC 2202 case 3", TANDEM_HASH_SHA1, k16, 16, d50, 50,
                   "d730594d167e35d5956fd8003d0db3d3f46dc7bb");
        memset(k80, 0xaa, sizeof k80);
        tc_st_hmac(&fails, "hmac-md5 RFC 2202 case 6", TANDEM_HASH_MD5, k80, 80,
                   (const uint8_t *)"Test Using Larger Than Block-Size Key and Larger Than "
                                    "One Block-Size Data",
                   73, "6f630fad67cda0ee1fb1f562db3aa53e");
        tc_st_hmac(&fails, "hmac-sha1 RFC 2202 case 6", TANDEM_HASH_SHA1, k80, 80,
                   (const uint8_t *)"Test Using Larger Than Block-Size Key and Larger Than "
                                    "One Block-Size Data",
                   73, "e8e99d0f45237d786d6bbaa7965c7808bbff1a91");
    }

    // ---- PBKDF2 ----
    tc_st_pbkdf2(&fails, "pbkdf2-sha256 passwd/salt/1/32", TANDEM_HASH_SHA256,
                 (const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 1, 32,
                 "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc");
    tc_st_pbkdf2(&fails, "pbkdf2-sha256 passwd/salt/4096/32", TANDEM_HASH_SHA256,
                 (const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 4096, 32,
                 "21943fd5b7a10905c38fad60157ff498e1e81df1e03254325682a74dca3b2be8");
    tc_st_pbkdf2(&fails, "pbkdf2-sha256 passwd/salt/1/64", TANDEM_HASH_SHA256,
                 (const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 1, 64,
                 "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc"
                 "49ca9cccf179b645991664b39d77ef317c71b845b1e30bd509112041d3a19783");
    tc_st_pbkdf2(&fails, "pbkdf2-sha256 password/salt/1000/32", TANDEM_HASH_SHA256,
                 (const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1000, 32,
                 "632c2812e46d4604102ba7618e9d6d7d2f8128f6266b4a03264d2a0460b7dcb3");
    tc_st_pbkdf2(&fails, "pbkdf2-sha512 passwd/salt/1/64", TANDEM_HASH_SHA512,
                 (const uint8_t *)"passwd", 6, (const uint8_t *)"salt", 4, 1, 64,
                 "c74319d99499fc3e9013acff597c23c5baf0a0bec5634c46b8352b793e324723"
                 "d55caa76b2b25c43402dcfdc06cdcf66f95b7d0429420b39520006749c51a04e");
    tc_st_pbkdf2(&fails, "pbkdf2-sha1 password/salt/1/20 (RFC 6070)", TANDEM_HASH_SHA1,
                 (const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1, 20,
                 "0c60c80f961f0e71f3a9b524af6012062fe037a6");
    tc_st_pbkdf2(&fails, "pbkdf2-sha1 password/salt/2/20 (RFC 6070)", TANDEM_HASH_SHA1,
                 (const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, 20,
                 "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957");
    tc_st_pbkdf2(&fails, "pbkdf2-sha1 password/salt/4096/20 (RFC 6070)", TANDEM_HASH_SHA1,
                 (const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 4096, 20,
                 "4b007901b765489abead49d926f721d065a429c1");
    {
        // A length that is not a multiple of the digest size must be a prefix
        // of the longer output.
        uint8_t full[32], part[25];
        bool ok;
        tandem_pbkdf2(TANDEM_HASH_SHA256, (const uint8_t *)"passwd", 6,
                      (const uint8_t *)"salt", 4, 4096, full, sizeof full);
        tandem_pbkdf2(TANDEM_HASH_SHA256, (const uint8_t *)"passwd", 6,
                      (const uint8_t *)"salt", 4, 4096, part, sizeof part);
        ok = memcmp(full, part, sizeof part) == 0;
        // An iteration count of 0 is treated as 1.
        {
            uint8_t one[32], zero[32];
            tandem_pbkdf2(TANDEM_HASH_SHA256, (const uint8_t *)"passwd", 6,
                          (const uint8_t *)"salt", 4, 1, one, sizeof one);
            tandem_pbkdf2(TANDEM_HASH_SHA256, (const uint8_t *)"passwd", 6,
                          (const uint8_t *)"salt", 4, 0, zero, sizeof zero);
            if (memcmp(one, zero, sizeof one) != 0) ok = false;
        }
        tc_st_report(&fails, "pbkdf2 truncated length and zero iterations", ok);
    }

    // ---- AES-256 block primitive ----
    {
        uint8_t k[32], b[16], out[16], back[16];
        bool ok;
        for (unsigned i = 0; i < 32; i++) k[i] = (uint8_t)i;
        tc_st_unhex("00112233445566778899aabbccddeeff", b);
        tandem_aes256_encrypt_block(k, b, out);
        ok = tc_st_hex_eq(out, 16, "8ea2b7ca516745bfeafc49904b496089");
        tandem_aes256_decrypt_block(k, out, back);
        if (memcmp(back, b, 16) != 0) ok = false;
        tc_st_report(&fails, "aes-256 block FIPS-197 known answer", ok);

        tc_st_unhex("603deb1015ca71be2b73aef0857d7781"
                    "1f352c073b6108d72d9810a30914dff4", k);
        tc_st_unhex("6bc1bee22e409f96e93d7e117393172a", b);
        tandem_aes256_encrypt_block(k, b, out);
        ok = tc_st_hex_eq(out, 16, "f3eed1bdb5d2a03c064b5a7e3db181f8");
        tandem_aes256_decrypt_block(k, out, back);
        if (memcmp(back, b, 16) != 0) ok = false;
        // In-place operation must also work.
        tandem_aes256_encrypt_block(k, b, b);
        if (memcmp(b, out, 16) != 0) ok = false;
        tc_st_report(&fails, "aes-256 block SP 800-38A known answer", ok);
    }

    // ---- AES-256-GCM, McGrew/Viega appendix B, 256-bit keys ----
    memset(key, 0, sizeof key);
    memset(iv, 0, sizeof iv);
    tc_st_gcm(&fails, "gcm test case 13 (empty)", key, iv, 12, NULL, 0, NULL, 0, "",
              "530f8afbc74536b9a963b4f1c4cb738b");
    tc_st_gcm(&fails, "gcm test case 14 (one block)", key, iv, 12, NULL, 0,
              (const uint8_t *)"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16,
              "cea7403d4d606b6e074ec5d3baf39d18",
              "d0d1c8a799996bf0265b98b5d48ab919");

    tc_st_unhex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308",
                key);
    tc_st_unhex("cafebabefacedbaddecaf888", iv);
    tc_st_unhex("feedfacedeadbeeffeedfacedeadbeefabaddad2", aad);
    {
        // Test case 15: 64 bytes of plaintext and no AAD.
        size_t n = tc_st_unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2"
                               "e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16"
                               "aedf5aa0de657ba637b391aafd255", pt);
        tc_st_gcm(&fails, "gcm test case 15 (4 blocks, no aad)", key, iv, 12, NULL, 0,
                  pt, n,
                  "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
                  "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662898015ad",
                  "b094dac5d93471bdec1a502270e3cc6c");
    }
    {
        // Test case 16: 60 bytes of plaintext (partial final block) with AAD.
        size_t n = tc_st_unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2"
                               "e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16"
                               "aedf5aa0de657ba637b39", pt);
        tc_st_gcm(&fails, "gcm test case 16 (partial block, aad)", key, iv, 12, aad, 20,
                  pt, n,
                  "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
                  "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662",
                  "76fc6ece0f4e1768cddf8853bb2d551b");
    }
    {
        // Test case 17: an 8-byte IV, so J0 comes from GHASH.
        size_t n = tc_st_unhex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2"
                               "e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16"
                               "aedf5aa0de657ba637b39", pt);
        uint8_t iv8[8];
        tc_st_unhex("cafebabefacedbad", iv8);
        tc_st_gcm(&fails, "gcm test case 17 (8-byte iv)", key, iv8, 8, aad, 20, pt, n,
                  "c3762df1ca787d32ae47c13bf19844cbaf1ae14d0b976afac52ff7d79bba9de0"
                  "feb582d33934a4f0954cc2363bc73f7862ac430e64abe499f47c9b1f",
                  "3a337dbf46a792c45e454913fe2ea8f2");
    }

    // ---- AES-256-GCM, other IV and message shapes ----
    for (unsigned i = 0; i < 32; i++) key[i] = (uint8_t)i;
    tc_st_unhex("101112131415161718191a1b", iv);
    for (unsigned i = 0; i < 45; i++) aad[i] = (uint8_t)(i * 7u + 3u);
    for (unsigned i = 0; i < 1000; i++) pt[i] = (uint8_t)(i * 31u + 11u);
    tc_st_gcm(&fails, "gcm 1000 bytes with aad", key, iv, 12, aad, 45, pt, 1000, NULL,
              "46300d35d33ca37bdb75553772ca90b1");
    tc_st_gcm(&fails, "gcm 1000 bytes without aad", key, iv, 12, NULL, 0, pt, 1000, NULL,
              "8479cd457da6bd058cd2bfcd5eab85cf");
    {
        uint8_t aad20[20];
        for (unsigned i = 0; i < 20; i++) aad20[i] = (uint8_t)(i * 5u + 1u);
        tc_st_gcm(&fails, "gcm aad only", key, iv, 12, aad20, 20, NULL, 0, "",
                  "1932931edd784f88a844223e7c6a729b");

        {
            uint8_t iv64[64], iv16[16], p17[17], p33[33];
            for (unsigned i = 0; i < 64; i++) iv64[i] = (uint8_t)(i * 3u + 9u);
            for (unsigned i = 0; i < 16; i++) iv16[i] = (uint8_t)(i * 13u + 1u);
            for (unsigned i = 0; i < 17; i++) p17[i] = (uint8_t)i;
            for (unsigned i = 0; i < 33; i++) p33[i] = (uint8_t)i;
            tc_st_gcm(&fails, "gcm 64-byte iv", key, iv64, 64, NULL, 0, p17, 17,
                      "ce51dad494f4ff02a516a7c146b186f2dd",
                      "b9278938267468f44a5387bd765ecba8");
            tc_st_gcm(&fails, "gcm 16-byte iv", key, iv16, 16, aad20, 20, p33, 33,
                      "d51c5fd6833dc83eea84b2107d504d623fe64a188272014d8569db2d8df3ca3f04",
                      "1cc3c030340479a63ca62c36bbcb965e");
        }
    }

    // ---- argument checking ----
    {
        uint8_t tag[16], out[16], back[16], other[32];
        bool ok = true;
        if (tandem_aes256_gcm_encrypt(key, iv, 0, NULL, 0, pt, 16, out, tag)) ok = false;
        if (tandem_aes256_gcm_encrypt(NULL, iv, 12, NULL, 0, pt, 16, out, tag)) ok = false;
        if (tandem_aes256_gcm_encrypt(key, NULL, 12, NULL, 0, pt, 16, out, tag)) ok = false;
        if (tandem_aes256_gcm_encrypt(key, iv, 12, NULL, 4, pt, 16, out, tag)) ok = false;
        if (tandem_aes256_gcm_encrypt(key, iv, 12, NULL, 0, pt, 16, out, NULL)) ok = false;
        if (tandem_aes256_gcm_decrypt(key, iv, 0, NULL, 0, pt, 16, tag, out)) ok = false;
        // A valid message must round-trip, and a wrong key must not
        // authenticate it.
        if (!tandem_aes256_gcm_encrypt(key, iv, 12, NULL, 0, pt, 16, out, tag)) ok = false;
        if (!tandem_aes256_gcm_decrypt(key, iv, 12, NULL, 0, out, 16, tag, back)) ok = false;
        if (memcmp(back, pt, 16) != 0) ok = false;
        memcpy(other, key, 32);
        other[31] ^= 1u;
        if (tandem_aes256_gcm_decrypt(other, iv, 12, NULL, 0, out, 16, tag, back)) ok = false;
        tc_st_report(&fails, "gcm argument and key checks", ok);
    }

    tc_st_base64(&fails);
    tc_st_hex(&fails);
    tc_st_random(&fails);

    free(million);
    printf("%s: %d check(s) failed\n", fails ? "FAILED" : "all checks passed", fails);
    return fails ? 1 : 0;
}

#endif // TANDEM_CRYPTO_SELFTEST
