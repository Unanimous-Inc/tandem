// Tandem runtime: raw cryptographic primitives.
//
// Self-contained C11 module: depends only on libc and POSIX, uses no runtime
// allocator or tandem_* runtime function, and has no global mutable state
// apart from one lazily initialised RNG handle. It can be compiled on its own:
//
//   cc -O2 -std=c11 -Wall -Wextra -Werror -c runtime/crypto.c -o crypto.o
//
// Define TANDEM_CRYPTO_SELFTEST to build the file as a standalone test binary
// that checks the published test vectors.
//
// All functions take caller-provided output buffers; nothing here allocates.

#ifndef TANDEM_CRYPTO_H
#define TANDEM_CRYPTO_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- base64 (RFC 4648) ----

// Writes NUL-terminated output. `out` must have room for 4*((inlen+2)/3)+1
// bytes. `url_safe` selects the URL/filename-safe alphabet ('-' and '_'
// instead of '+' and '/'); both variants always emit '=' padding.
// `in` may be NULL when inlen == 0; `out` must not be NULL.
// Returns the number of characters written (excluding the NUL), or -1 on bad
// arguments.
long tandem_base64_encode(const uint8_t *in, size_t inlen, char *out, bool url_safe);

// Decodes standard or URL-safe base64, with or without '=' padding, ignoring
// ASCII whitespace. `url_safe` selects which alphabet is accepted: with
// url_safe == false '-' and '_' are rejected, with url_safe == true '+' and
// '/' are rejected. Padding is optional but, when present, must complete the
// final 4-character group. A final group of a single character is invalid.
// Non-zero bits left over in the final group are ignored, as in most decoders.
// `out` must have room for 3*((inlen+3)/4) bytes; `in` may be NULL when
// inlen == 0.
// Returns the number of bytes written, or -1 if the input is not valid base64.
long tandem_base64_decode(const char *in, size_t inlen, uint8_t *out, bool url_safe);

// ---- hex ----

// Writes lowercase hex digits followed by a NUL: `out` needs 2*len+1 bytes.
// Returns the number of characters written (2*len).
size_t tandem_hex_encode(const uint8_t *in, size_t len, char *out);

// Decodes hex, accepting either case. `out` needs len/2 bytes.
// Returns the number of bytes written, or -1 on invalid input (odd length or
// a character that is not a hex digit).
long tandem_hex_decode(const char *in, size_t len, uint8_t *out);

// ---- hashes (one-shot) ----

// One-shot digests. `data` may be NULL when len == 0.
void tandem_md5(const uint8_t *data, size_t len, uint8_t out[16]);
void tandem_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void tandem_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void tandem_sha512(const uint8_t *data, size_t len, uint8_t out[64]);
void tandem_sha224(const uint8_t *data, size_t len, uint8_t out[28]);
void tandem_sha384(const uint8_t *data, size_t len, uint8_t out[48]);

typedef enum {
    TANDEM_HASH_MD5 = 0,
    TANDEM_HASH_SHA1,
    TANDEM_HASH_SHA256,
    TANDEM_HASH_SHA512,
    // The truncated forms of the same two compression functions, added after
    // the four above so no existing value moved.
    TANDEM_HASH_SHA224,
    TANDEM_HASH_SHA384
} TandemHash;

// Digest length in bytes for an algorithm (16, 20, 32, 64, 28, 48); 0 if `algo`
// is not a known algorithm.
size_t tandem_hash_size(TandemHash algo);

// Generic one-shot hash. `out` must have room for tandem_hash_size(algo)
// bytes. A length of 0 is passed through untouched.
void tandem_hash(TandemHash algo, const uint8_t *data, size_t len, uint8_t *out);

// Maps "md5" | "sha1" | "sha256" | "sha512" | "sha224" | "sha384"
// (case-insensitive) to an
// algorithm. Returns false for anything else, leaving *out untouched.
bool tandem_hash_from_name(const char *name, TandemHash *out);

// ---- HMAC and PBKDF2 ----

// HMAC (RFC 2104). `out` must have room for tandem_hash_size(algo) bytes;
// *outlen is set to that. `key` may be NULL when keylen == 0 and `msg` may be
// NULL when msglen == 0.
void tandem_hmac(TandemHash algo, const uint8_t *key, size_t keylen,
                 const uint8_t *msg, size_t msglen, uint8_t *out, size_t *outlen);

// PBKDF2 (RFC 8018) with HMAC as the pseudorandom function. `out` receives
// `outlen` bytes; outlen must not exceed (2^32 - 1) * tandem_hash_size(algo).
// `salt` may be NULL when saltlen == 0. An iteration count of 0 is treated as
// 1, since the specification requires at least one iteration.
void tandem_pbkdf2(TandemHash algo, const uint8_t *password, size_t pwlen,
                   const uint8_t *salt, size_t saltlen, uint32_t iterations,
                   uint8_t *out, size_t outlen);

// ---- AES-256-GCM ----

// key is exactly 32 bytes. iv may be any length >= 1 (12 bytes is the standard
// case; other lengths use the GHASH derivation from the GCM spec).
// Encrypt: `ct` must have room for ptlen bytes; `tag` receives 16 bytes.
// aad may be NULL when aadlen == 0, as may pt/ct when ptlen == 0.
// Decrypt: verifies `tag` in constant time; `pt` must have room for ctlen
// bytes. `pt` is left untouched when authentication fails, so no unauthenticated
// plaintext is ever produced.
// Both return true on success, false on failure (bad arguments or
// authentication failure). The plaintext limit of the GCM specification
// (2^39 - 256 bits) applies.
bool tandem_aes256_gcm_encrypt(const uint8_t key[32], const uint8_t *iv, size_t ivlen,
                               const uint8_t *aad, size_t aadlen,
                               const uint8_t *pt, size_t ptlen,
                               uint8_t *ct, uint8_t tag[16]);
bool tandem_aes256_gcm_decrypt(const uint8_t key[32], const uint8_t *iv, size_t ivlen,
                               const uint8_t *aad, size_t aadlen,
                               const uint8_t *ct, size_t ctlen,
                               const uint8_t tag[16], uint8_t *pt);

// Single-block AES-256 primitives (only needed for the self-test; may be static).
// `in` and `out` may alias.
void tandem_aes256_encrypt_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]);
void tandem_aes256_decrypt_block(const uint8_t key[32], const uint8_t in[16], uint8_t out[16]);

// ---- random ----

// Fills `out` with cryptographically secure bytes (getrandom(2), falling back
// to /dev/urandom). Returns false if no secure source is available.
bool tandem_random_bytes(uint8_t *out, size_t len);

// Uniform integer in [min, max) without modulo bias; returns min when
// min >= max. Returns min if no secure random source is available.
uint64_t tandem_random_below(uint64_t min, uint64_t max);

// RFC 4122 version 4 UUID, NUL-terminated, 37 bytes including the NUL.
// Returns false if no secure random source is available.
bool tandem_uuid_v4(char *out);

#ifdef __cplusplus
}
#endif

#endif // TANDEM_CRYPTO_H
