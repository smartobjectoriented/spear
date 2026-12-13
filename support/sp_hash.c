/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Digests and HMAC on OpenSSL's EVP interface, BLAKE2b with its parameters,
 * tokens from the system's random source, UUIDs, Base64, and the Mersenne
 * Twister generator with the derivations that make seeded sequences
 * reproducible.
 */

#include "sp_hash.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sys/random.h>

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#define BLAKE2B_BLOCK 128
#define BLAKE2B_MAX_OUT 64
#define BLAKE2B_MAX_KEY 64

#define MT_N 624
#define MT_M 397

/** State of a BLAKE2b computation (RFC 7693). */

struct blake2b {
	uint64_t h[8];
	uint64_t t[2];                /**< Bytes compressed so far, 128-bit counter. */
	uint8_t buf[BLAKE2B_BLOCK];   /**< Last block, kept until more data or the end. */
	size_t buflen;
	size_t outlen;
};

/** Incremental digest: an EVP context, or the BLAKE2b state. */

struct sp_hash {
	enum sp_hash_alg alg;
	EVP_MD_CTX *ctx;              /**< NULL for BLAKE2b. */
	struct blake2b b2;
};

/** Incremental HMAC. */

struct sp_hmac {
	EVP_MAC_CTX *ctx;
};

/** Mersenne Twister MT19937 state. */

struct sp_random {
	uint32_t mt[MT_N];
	int index;
	bool shared;                  /**< The process-wide generator: draws take the lock. */
};

static const uint64_t blake2b_iv[8] = {
	0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
	0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
};

static const uint8_t blake2b_sigma[12][16] = {
	{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
	{ 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
	{ 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
	{ 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
	{ 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
	{ 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
	{ 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
	{ 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
	{ 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
	{ 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
	{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
	{ 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
};

static const char b64_std[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char b64_url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

static struct sp_random shared_rng;
static pthread_mutex_t shared_rng_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t shared_rng_once = PTHREAD_ONCE_INIT;

/**
 * @brief Wraps a buffer as a byte result.
 *
 * @param data  Buffer, already followed by a NUL byte.
 * @param len   Number of bytes.
 * @return The byte string.
 */

static struct sp_bytes bytes_of(const uint8_t *data, size_t len)
{
	struct sp_bytes out = { data, len };

	return out;
}

/**
 * @brief Copies bytes into collected memory, with a NUL byte after them.
 *
 * @param data  Bytes to copy.
 * @param len   Number of bytes.
 * @return The byte string.
 */

static struct sp_bytes bytes_dup(const void *data, size_t len)
{
	uint8_t *copy = sp_alloc_atomic(len + 1);

	if (len)
		memcpy(copy, data, len);

	return bytes_of(copy, len);
}

char *sp_hex(const void *data, size_t len)
{
	static const char digits[] = "0123456789abcdef";
	const uint8_t *in = data;
	char *out = sp_alloc_atomic(len * 2 + 1);
	size_t i;

	for (i = 0; i < len; i++) {
		out[2 * i] = digits[in[i] >> 4];
		out[2 * i + 1] = digits[in[i] & 15];
	}

	return out;
}

/**
 * @brief Reads a little-endian 64-bit word.
 *
 * @param p  Eight bytes.
 * @return The word.
 */

static uint64_t load64(const uint8_t *p)
{
	uint64_t v = 0;
	int i;

	for (i = 7; i >= 0; i--)
		v = v << 8 | p[i];

	return v;
}

/**
 * @brief Rotates a 64-bit word to the right.
 *
 * @param v  Word.
 * @param n  Bit count, 1 to 63.
 * @return The rotated word.
 */

static uint64_t rotr64(uint64_t v, int n)
{
	return v >> n | v << (64 - n);
}

/**
 * @brief BLAKE2b compression of one block into the chaining value.
 *
 * @param s      State.
 * @param block  128 bytes of message.
 * @param last   Whether this is the final block.
 */

static void blake2b_compress(struct blake2b *s, const uint8_t *block, bool last)
{
	uint64_t m[16], v[16];
	int i, round;

	for (i = 0; i < 16; i++)
		m[i] = load64(block + 8 * i);

	for (i = 0; i < 8; i++) {
		v[i] = s->h[i];
		v[i + 8] = blake2b_iv[i];
	}

	v[12] ^= s->t[0];
	v[13] ^= s->t[1];

	if (last)
		v[14] = ~v[14];

#define G(a, b, c, d, x, y)                         \
	do {                                        \
		v[a] = v[a] + v[b] + (x);           \
		v[d] = rotr64(v[d] ^ v[a], 32);     \
		v[c] = v[c] + v[d];                 \
		v[b] = rotr64(v[b] ^ v[c], 24);     \
		v[a] = v[a] + v[b] + (y);           \
		v[d] = rotr64(v[d] ^ v[a], 16);     \
		v[c] = v[c] + v[d];                 \
		v[b] = rotr64(v[b] ^ v[c], 63);     \
	} while (0)

	for (round = 0; round < 12; round++) {
		const uint8_t *sg = blake2b_sigma[round];

		G(0, 4, 8, 12, m[sg[0]], m[sg[1]]);
		G(1, 5, 9, 13, m[sg[2]], m[sg[3]]);
		G(2, 6, 10, 14, m[sg[4]], m[sg[5]]);
		G(3, 7, 11, 15, m[sg[6]], m[sg[7]]);
		G(0, 5, 10, 15, m[sg[8]], m[sg[9]]);
		G(1, 6, 11, 12, m[sg[10]], m[sg[11]]);
		G(2, 7, 8, 13, m[sg[12]], m[sg[13]]);
		G(3, 4, 9, 14, m[sg[14]], m[sg[15]]);
	}

#undef G

	for (i = 0; i < 8; i++)
		s->h[i] ^= v[i] ^ v[i + 8];
}

/**
 * @brief Adds to the 128-bit count of compressed bytes.
 *
 * @param s    State.
 * @param inc  Bytes about to be compressed.
 */

static void blake2b_count(struct blake2b *s, uint64_t inc)
{
	s->t[0] += inc;

	if (s->t[0] < inc)
		s->t[1]++;
}

/**
 * @brief Feeds bytes to a BLAKE2b state.
 *
 * The last block stays in the buffer: it must be compressed with the final
 * flag, and only the end of the input tells which block is the last.
 *
 * @param s     State.
 * @param data  Bytes to add.
 * @param len   Number of bytes.
 */

static void blake2b_update(struct blake2b *s, const uint8_t *data, size_t len)
{
	size_t fill;

	if (!len)
		return;

	fill = BLAKE2B_BLOCK - s->buflen;

	if (len > fill) {
		memcpy(s->buf + s->buflen, data, fill);
		blake2b_count(s, BLAKE2B_BLOCK);
		blake2b_compress(s, s->buf, false);
		s->buflen = 0;
		data += fill;
		len -= fill;

		while (len > BLAKE2B_BLOCK) {
			blake2b_count(s, BLAKE2B_BLOCK);
			blake2b_compress(s, data, false);
			data += BLAKE2B_BLOCK;
			len -= BLAKE2B_BLOCK;
		}
	}

	memcpy(s->buf + s->buflen, data, len);
	s->buflen += len;
}

/**
 * @brief Sets up a BLAKE2b state.
 *
 * @param s        State to initialise.
 * @param key      Key, may be NULL when key_len is 0.
 * @param key_len  Key length, at most 64.
 * @param outlen   Digest length, 1 to 64.
 */

static void blake2b_init(struct blake2b *s, const uint8_t *key, size_t key_len, size_t outlen)
{
	uint8_t block[BLAKE2B_BLOCK];

	memset(s, 0, sizeof(*s));
	memcpy(s->h, blake2b_iv, sizeof(s->h));
	s->h[0] ^= 0x01010000ULL ^ (uint64_t)key_len << 8 ^ (uint64_t)outlen;
	s->outlen = outlen;

	if (key_len) {
		memset(block, 0, sizeof(block));
		memcpy(block, key, key_len);
		blake2b_update(s, block, sizeof(block));
		OPENSSL_cleanse(block, sizeof(block));
	}
}

/**
 * @brief Finishes a copy of a BLAKE2b state, leaving the state usable.
 *
 * @param state  State to read.
 * @param out    Receives the digest, state->outlen bytes.
 */

static void blake2b_final(const struct blake2b *state, uint8_t *out)
{
	struct blake2b s = *state;
	size_t i;

	blake2b_count(&s, s.buflen);
	memset(s.buf + s.buflen, 0, BLAKE2B_BLOCK - s.buflen);
	blake2b_compress(&s, s.buf, true);

	for (i = 0; i < s.outlen; i++)
		out[i] = (uint8_t)(s.h[i / 8] >> (8 * (i % 8)));
}

/**
 * @brief OpenSSL's descriptor of an algorithm.
 *
 * @param alg  Algorithm.
 * @return The EVP message digest.
 */

static const EVP_MD *evp_md(enum sp_hash_alg alg)
{
	switch (alg) {
	case SP_HASH_MD5:
		return EVP_md5();
	case SP_HASH_SHA1:
		return EVP_sha1();
	case SP_HASH_SHA224:
		return EVP_sha224();
	case SP_HASH_SHA256:
		return EVP_sha256();
	case SP_HASH_SHA384:
		return EVP_sha384();
	case SP_HASH_SHA512:
		return EVP_sha512();
	case SP_HASH_BLAKE2B:
		return EVP_blake2b512();
	}

	sp_panic("unknown digest algorithm %d", (int)alg);
}

/**
 * @brief Releases the EVP context of a collected digest object.
 *
 * @param obj  The struct sp_hash.
 * @param ctx  Unused.
 */

static void hash_finalize(void *obj, void *ctx)
{
	struct sp_hash *h = obj;

	EVP_MD_CTX_free(h->ctx);
	h->ctx = NULL;
}

struct sp_hash *sp_hash_new(enum sp_hash_alg alg)
{
	struct sp_hash *h;

	if (alg == SP_HASH_BLAKE2B)
		return sp_hash_blake2b(NULL, 0, BLAKE2B_MAX_OUT);

	h = SP_NEW(struct sp_hash);
	h->alg = alg;
	h->ctx = EVP_MD_CTX_new();

	if (!h->ctx || EVP_DigestInit_ex(h->ctx, evp_md(alg), NULL) != 1)
		sp_panic("cannot start digest %d", (int)alg);

	sp_set_finalizer(h, hash_finalize, NULL);

	return h;
}

struct sp_hash *sp_hash_blake2b(const void *key, size_t key_len, size_t digest_size)
{
	struct sp_hash *h;

	if (digest_size < 1 || digest_size > BLAKE2B_MAX_OUT)
		return sp_raise(&ValueError, "digest_size must be between 1 and %d bytes",
				BLAKE2B_MAX_OUT);

	if (key_len > BLAKE2B_MAX_KEY)
		return sp_raise(&ValueError, "maximum key length is %d bytes", BLAKE2B_MAX_KEY);

	h = SP_NEW(struct sp_hash);
	h->alg = SP_HASH_BLAKE2B;
	blake2b_init(&h->b2, key, key ? key_len : 0, digest_size);

	return h;
}

void sp_hash_update(struct sp_hash *h, const void *data, size_t len)
{
	if (!len)
		return;

	if (!h->ctx)
		blake2b_update(&h->b2, data, len);
	else if (EVP_DigestUpdate(h->ctx, data, len) != 1)
		sp_panic("digest update failed");
}

void sp_hash_update_str(struct sp_hash *h, const char *s)
{
	if (s)
		sp_hash_update(h, s, strlen(s));
}

size_t sp_hash_digest_size(const struct sp_hash *h)
{
	return h->ctx ? (size_t)EVP_MD_get_size(evp_md(h->alg)) : h->b2.outlen;
}

struct sp_bytes sp_hash_digest(const struct sp_hash *h)
{
	uint8_t out[EVP_MAX_MD_SIZE];
	unsigned int len = 0;
	EVP_MD_CTX *tmp;

	if (!h->ctx) {
		blake2b_final(&h->b2, out);

		return bytes_dup(out, h->b2.outlen);
	}

	tmp = EVP_MD_CTX_new();

	if (!tmp || EVP_MD_CTX_copy_ex(tmp, h->ctx) != 1 || EVP_DigestFinal_ex(tmp, out, &len) != 1)
		sp_panic("digest finalisation failed");

	EVP_MD_CTX_free(tmp);

	return bytes_dup(out, len);
}

char *sp_hash_hexdigest(const struct sp_hash *h)
{
	struct sp_bytes digest = sp_hash_digest(h);

	return sp_hex(digest.data, digest.len);
}

struct sp_hash *sp_hash_copy(const struct sp_hash *h)
{
	struct sp_hash *copy = SP_NEW(struct sp_hash);

	copy->alg = h->alg;
	copy->b2 = h->b2;

	if (h->ctx) {
		copy->ctx = EVP_MD_CTX_new();

		if (!copy->ctx || EVP_MD_CTX_copy_ex(copy->ctx, h->ctx) != 1)
			sp_panic("digest copy failed");

		sp_set_finalizer(copy, hash_finalize, NULL);
	}

	return copy;
}

struct sp_bytes sp_hash_bytes(enum sp_hash_alg alg, const void *data, size_t len)
{
	uint8_t out[EVP_MAX_MD_SIZE];
	unsigned int outlen = 0;
	struct blake2b b2;

	if (alg == SP_HASH_BLAKE2B) {
		blake2b_init(&b2, NULL, 0, BLAKE2B_MAX_OUT);
		blake2b_update(&b2, data, len);
		blake2b_final(&b2, out);

		return bytes_dup(out, BLAKE2B_MAX_OUT);
	}

	if (EVP_Digest(len ? data : "", len, out, &outlen, evp_md(alg), NULL) != 1)
		sp_panic("digest %d failed", (int)alg);

	return bytes_dup(out, outlen);
}

char *sp_hash_hex(enum sp_hash_alg alg, const void *data, size_t len)
{
	struct sp_bytes digest = sp_hash_bytes(alg, data, len);

	return sp_hex(digest.data, digest.len);
}

char *sp_sha256_hex(const char *text)
{
	return sp_hash_hex(SP_HASH_SHA256, text, text ? strlen(text) : 0);
}

char *sp_sha256_hex_bytes(const void *data, size_t len)
{
	return sp_hash_hex(SP_HASH_SHA256, data, len);
}

char *sp_md5_hex(const char *text)
{
	return sp_hash_hex(SP_HASH_MD5, text, text ? strlen(text) : 0);
}

char *sp_md5_hex_bytes(const void *data, size_t len)
{
	return sp_hash_hex(SP_HASH_MD5, data, len);
}

char *sp_blake2b_hex(const void *data, size_t len, const void *key, size_t key_len,
		     size_t digest_size)
{
	struct sp_hash *h = sp_hash_blake2b(key, key_len, digest_size);

	if (!h)
		return NULL;

	sp_hash_update(h, data, len);

	return sp_hash_hexdigest(h);
}

/**
 * @brief Releases the EVP context of a collected HMAC object.
 *
 * @param obj  The struct sp_hmac.
 * @param ctx  Unused.
 */

static void hmac_finalize(void *obj, void *ctx)
{
	struct sp_hmac *h = obj;

	EVP_MAC_CTX_free(h->ctx);
	h->ctx = NULL;
}

struct sp_hmac *sp_hmac_new(enum sp_hash_alg alg, const void *key, size_t key_len)
{
	struct sp_hmac *h = SP_NEW(struct sp_hmac);
	EVP_MAC *mac = EVP_MAC_fetch(NULL, "HMAC", NULL);
	OSSL_PARAM params[2];

	if (!mac)
		sp_panic("HMAC is not available");

	params[0] = OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST,
						     (char *)EVP_MD_get0_name(evp_md(alg)), 0);
	params[1] = OSSL_PARAM_construct_end();
	h->ctx = EVP_MAC_CTX_new(mac);
	EVP_MAC_free(mac);

	/* A NULL key means "keep the previous key" to the library: never pass NULL. */

	if (!h->ctx || EVP_MAC_init(h->ctx, key_len ? key : (const void *)"", key_len, params) != 1)
		sp_panic("cannot start HMAC");

	sp_set_finalizer(h, hmac_finalize, NULL);

	return h;
}

void sp_hmac_update(struct sp_hmac *h, const void *data, size_t len)
{
	if (len && EVP_MAC_update(h->ctx, data, len) != 1)
		sp_panic("HMAC update failed");
}

struct sp_bytes sp_hmac_digest(const struct sp_hmac *h)
{
	uint8_t out[EVP_MAX_MD_SIZE];
	EVP_MAC_CTX *tmp = EVP_MAC_CTX_dup(h->ctx);
	size_t len = 0;

	if (!tmp || EVP_MAC_final(tmp, out, &len, sizeof(out)) != 1)
		sp_panic("HMAC finalisation failed");

	EVP_MAC_CTX_free(tmp);

	return bytes_dup(out, len);
}

char *sp_hmac_hexdigest(const struct sp_hmac *h)
{
	struct sp_bytes digest = sp_hmac_digest(h);

	return sp_hex(digest.data, digest.len);
}

struct sp_bytes sp_hmac_bytes(enum sp_hash_alg alg, const void *key, size_t key_len,
			      const void *msg, size_t msg_len)
{
	struct sp_hmac *h = sp_hmac_new(alg, key, key_len);

	sp_hmac_update(h, msg, msg_len);

	return sp_hmac_digest(h);
}

char *sp_hmac_hex(enum sp_hash_alg alg, const void *key, size_t key_len, const void *msg,
		  size_t msg_len)
{
	struct sp_bytes digest = sp_hmac_bytes(alg, key, key_len, msg, msg_len);

	return sp_hex(digest.data, digest.len);
}

bool sp_compare_digest(const void *a, size_t a_len, const void *b, size_t b_len)
{
	const volatile uint8_t *left = a, *right = b;
	uint8_t diff = a_len != b_len;
	size_t i;

	/* Unequal lengths still walk the second operand, so only its length shows in the timing. */

	if (a_len != b_len)
		left = right;

	for (i = 0; i < b_len; i++)
		diff |= left[i] ^ right[i];

	return diff == 0;
}

bool sp_compare_digest_str(const char *a, const char *b)
{
	a = a ? a : "";
	b = b ? b : "";

	return sp_compare_digest(a, strlen(a), b, strlen(b));
}

void sp_urandom(void *out, size_t len)
{
	uint8_t *p = out;
	ssize_t got;

	while (len) {
		got = getrandom(p, len, 0);

		if (got < 0) {
			if (errno == EINTR)
				continue;

			if (RAND_bytes(p, (int)len) != 1)
				sp_panic("no source of random bytes");

			return;
		}

		p += got;
		len -= (size_t)got;
	}
}

struct sp_bytes sp_token_bytes(size_t n)
{
	uint8_t *out = sp_alloc_atomic(n + 1);

	sp_urandom(out, n);

	return bytes_of(out, n);
}

char *sp_token_hex(size_t n)
{
	struct sp_bytes token = sp_token_bytes(n);

	return sp_hex(token.data, token.len);
}

/**
 * @brief Base64 with a given alphabet.
 *
 * @param data      Bytes to encode.
 * @param len       Number of bytes.
 * @param alphabet  The 64 digits.
 * @param pad       Whether to complete the last group with '='.
 * @return The encoded text.
 */

static char *b64_encode(const uint8_t *data, size_t len, const char *alphabet, bool pad)
{
	char *out = sp_alloc_atomic((len + 2) / 3 * 4 + 1);
	size_t i, n = 0;
	uint32_t v;

	for (i = 0; i + 2 < len; i += 3) {
		v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8 | data[i + 2];
		out[n++] = alphabet[v >> 18];
		out[n++] = alphabet[v >> 12 & 63];
		out[n++] = alphabet[v >> 6 & 63];
		out[n++] = alphabet[v & 63];
	}

	if (len - i == 1) {
		v = (uint32_t)data[i] << 16;
		out[n++] = alphabet[v >> 18];
		out[n++] = alphabet[v >> 12 & 63];

		if (pad) {
			out[n++] = '=';
			out[n++] = '=';
		}
	} else if (len - i == 2) {
		v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8;
		out[n++] = alphabet[v >> 18];
		out[n++] = alphabet[v >> 12 & 63];
		out[n++] = alphabet[v >> 6 & 63];

		if (pad)
			out[n++] = '=';
	}

	out[n] = '\0';

	return out;
}

char *sp_token_urlsafe(size_t n)
{
	struct sp_bytes token = sp_token_bytes(n);

	return b64_encode(token.data, token.len, b64_url, false);
}

/**
 * @brief Number of bits needed to write a value.
 *
 * @param n  Value.
 * @return 0 for 0, else the position of the highest set bit plus one.
 */

static int bit_length(uint64_t n)
{
	return n ? 64 - __builtin_clzll(n) : 0;
}

int64_t sp_secrets_randbelow(int64_t n)
{
	uint64_t r;
	int k;

	if (n <= 0)
		return SP_RAISE_INT(&ValueError, "Upper bound must be positive.");

	k = bit_length((uint64_t)n);

	do {
		sp_urandom(&r, sizeof(r));
		r >>= 64 - k;
	} while (r >= (uint64_t)n);

	return (int64_t)r;
}

/**
 * @brief Sixteen random bytes carrying the version 4 and variant bits.
 *
 * @param out  Receives the UUID bytes.
 */

static void uuid4_bytes(uint8_t out[16])
{
	sp_urandom(out, 16);
	out[6] = (out[6] & 0x0f) | 0x40;
	out[8] = (out[8] & 0x3f) | 0x80;
}

/**
 * @brief Inserts the dashes of the canonical UUID form.
 *
 * @param hex  32 hexadecimal digits.
 * @return The 8-4-4-4-12 form.
 */

static char *uuid_dashed(const char *hex)
{
	return sp_fmt("%.8s-%.4s-%.4s-%.4s-%.12s", hex, hex + 8, hex + 12, hex + 16, hex + 20);
}

char *sp_uuid4_hex(void)
{
	uint8_t raw[16];

	uuid4_bytes(raw);

	return sp_hex(raw, sizeof(raw));
}

char *sp_uuid4(void)
{
	return uuid_dashed(sp_uuid4_hex());
}

/**
 * @brief Value of a hexadecimal digit.
 *
 * @param c  Character.
 * @return 0 to 15, or -1 when c is not a hexadecimal digit.
 */

static int hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';

	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;

	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;

	return -1;
}

char *sp_uuid_parse(const char *text)
{
	char *hex = sp_replace(sp_replace(text, "urn:", ""), "uuid:", "");
	char digits[33], *body;
	bool negative = false, nonzero = false;
	size_t n = 0;
	const char *p;

	hex = sp_replace(sp_strip_chars(hex, "{}"), "-", "");

	if (sp_cplen(hex) != 32)
		return sp_raise(&ValueError, "badly formed hexadecimal UUID string");

	/*
	 * The 32 characters are read as a base 16 integer literal: blanks around
	 * it, a sign, a 0x prefix and single underscores between digits all pass.
	 */

	body = sp_strip(hex);
	p = body;

	if (*p == '+' || *p == '-')
		negative = *p++ == '-';

	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
		p += 2;

		if (*p == '_')
			p++;
	}

	if (hex_value(*p) < 0)
		goto invalid;

	for (; *p; p++) {
		if (*p == '_') {
			if (hex_value(p[1]) < 0)
				goto invalid;

			continue;
		}

		if (hex_value(*p) < 0)
			goto invalid;

		nonzero = nonzero || *p != '0';
		digits[n++] = *p;
	}

	if (negative && nonzero)
		return sp_raise(&ValueError, "int is out of range (need a 128-bit value)");

	digits[n] = '\0';

	return uuid_dashed(sp_lower(sp_zfill(digits, 32)));

invalid:
	return sp_raise(&ValueError, "invalid literal for int() with base 16: %s", sp_repr(hex));
}

char *sp_b64encode(const void *data, size_t len)
{
	return b64_encode(data, len, b64_std, true);
}

char *sp_urlsafe_b64encode(const void *data, size_t len)
{
	return b64_encode(data, len, b64_url, true);
}

/**
 * @brief Value of a Base64 digit of the standard alphabet.
 *
 * @param c  Character.
 * @return 0 to 63, or -1 when c is not in the alphabet.
 */

static int b64_value(unsigned char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';

	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;

	if (c >= '0' && c <= '9')
		return c - '0' + 52;

	if (c == '+')
		return 62;

	if (c == '/')
		return 63;

	return -1;
}

/**
 * @brief Records a decoding error and builds the failed result.
 *
 * @param msg  Error message.
 * @return A byte string whose data is NULL.
 */

static struct sp_bytes b64_fail(const char *msg)
{
	sp_raise(&ValueError, "%s", msg);

	return bytes_of(NULL, 0);
}

struct sp_bytes sp_b64decode(const char *text, bool validate)
{
	const unsigned char *in = (const unsigned char *)(text ? text : "");
	size_t len = strlen((const char *)in), i, n = 0;
	uint8_t *out, left = 0;
	bool padding_started = false;
	int quad = 0, pads = 0, v;

	for (i = 0; i < len; i++) {
		if (in[i] >= 0x80)
			return b64_fail("string argument should contain only ASCII characters");
	}

	if (validate && len && in[0] == '=')
		return b64_fail("Leading padding not allowed");

	out = sp_alloc_atomic((len + 3) / 4 * 3 + 1);

	for (i = 0; i < len; i++) {
		if (in[i] == '=') {
			padding_started = true;

			/* Enough padding to close the group ends the data. */

			if (quad >= 2 && quad + ++pads >= 4) {
				if (validate && i + 1 < len)
					return b64_fail("Excess data after padding");

				return bytes_of(out, n);
			}

			continue;
		}

		v = b64_value(in[i]);

		if (v < 0) {
			if (validate)
				return b64_fail("Only base64 data is allowed");

			continue;
		}

		if (validate && padding_started)
			return b64_fail("Discontinuous padding not allowed");

		pads = 0;

		switch (quad) {
		case 0:
			quad = 1;
			left = (uint8_t)v;
			break;
		case 1:
			quad = 2;
			out[n++] = (uint8_t)(left << 2 | v >> 4);
			left = v & 0x0f;
			break;
		case 2:
			quad = 3;
			out[n++] = (uint8_t)(left << 4 | v >> 2);
			left = v & 0x03;
			break;
		default:
			quad = 0;
			out[n++] = (uint8_t)(left << 6 | v);
			left = 0;
			break;
		}
	}

	if (quad == 1) {
		sp_raise(&ValueError,
			 "Invalid base64-encoded string: number of data characters (%zu) cannot be "
			 "1 more than a multiple of 4", n / 3 * 4 + 1);

		return bytes_of(NULL, 0);
	}

	if (quad)
		return b64_fail("Incorrect padding");

	out[n] = '\0';

	return bytes_of(out, n);
}

struct sp_bytes sp_urlsafe_b64decode(const char *text)
{
	char *std = sp_strdup(text);
	char *p;

	for (p = std; *p; p++) {
		if (*p == '-')
			*p = '+';
		else if (*p == '_')
			*p = '/';
	}

	return sp_b64decode(std, false);
}

/**
 * @brief Seeds the Mersenne Twister state from one 32-bit word.
 *
 * @param r  Generator.
 * @param s  Seed word.
 */

static void mt_init_genrand(struct sp_random *r, uint32_t s)
{
	int i;

	r->mt[0] = s;

	for (i = 1; i < MT_N; i++)
		r->mt[i] = 1812433253U * (r->mt[i - 1] ^ (r->mt[i - 1] >> 30)) + (uint32_t)i;

	r->index = MT_N;
}

/**
 * @brief Seeds the Mersenne Twister state from an array of words.
 *
 * @param r    Generator.
 * @param key  Seed words, least significant first.
 * @param len  Number of words, at least 1.
 */

static void mt_init_by_array(struct sp_random *r, const uint32_t *key, size_t len)
{
	uint32_t *mt = r->mt;
	size_t i = 1, j = 0, k;

	mt_init_genrand(r, 19650218U);

	for (k = MT_N > len ? MT_N : len; k; k--) {
		mt[i] = (mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1664525U)) + key[j] +
			(uint32_t)j;
		i++;
		j++;

		if (i >= MT_N) {
			mt[0] = mt[MT_N - 1];
			i = 1;
		}

		if (j >= len)
			j = 0;
	}

	for (k = MT_N - 1; k; k--) {
		mt[i] = (mt[i] ^ ((mt[i - 1] ^ (mt[i - 1] >> 30)) * 1566083941U)) - (uint32_t)i;
		i++;

		if (i >= MT_N) {
			mt[0] = mt[MT_N - 1];
			i = 1;
		}
	}

	mt[0] = 0x80000000U;
}

/**
 * @brief Next 32-bit output of a generator, regenerating the state when exhausted.
 *
 * @param r  Generator.
 * @return The tempered word.
 */

static uint32_t mt_next_unlocked(struct sp_random *r)
{
	static const uint32_t mag01[2] = { 0U, 0x9908b0dfU };
	uint32_t *mt = r->mt, y;
	int kk;

	if (r->index >= MT_N) {
		for (kk = 0; kk < MT_N - MT_M; kk++) {
			y = (mt[kk] & 0x80000000U) | (mt[kk + 1] & 0x7fffffffU);
			mt[kk] = mt[kk + MT_M] ^ (y >> 1) ^ mag01[y & 1];
		}

		for (; kk < MT_N - 1; kk++) {
			y = (mt[kk] & 0x80000000U) | (mt[kk + 1] & 0x7fffffffU);
			mt[kk] = mt[kk + (MT_M - MT_N)] ^ (y >> 1) ^ mag01[y & 1];
		}

		y = (mt[MT_N - 1] & 0x80000000U) | (mt[0] & 0x7fffffffU);
		mt[MT_N - 1] = mt[MT_M - 1] ^ (y >> 1) ^ mag01[y & 1];
		r->index = 0;
	}

	y = mt[r->index++];
	y ^= y >> 11;
	y ^= (y << 7) & 0x9d2c5680U;
	y ^= (y << 15) & 0xefc60000U;
	y ^= y >> 18;

	return y;
}

/**
 * @brief Next 32-bit output, under the lock for the process-wide generator.
 *
 * @param r  Generator.
 * @return The word.
 */

static uint32_t mt_next(struct sp_random *r)
{
	uint32_t y;

	if (!r->shared)
		return mt_next_unlocked(r);

	pthread_mutex_lock(&shared_rng_lock);
	y = mt_next_unlocked(r);
	pthread_mutex_unlock(&shared_rng_lock);

	return y;
}

/**
 * @brief Seeds a generator with a full state's worth of system entropy.
 *
 * @param r  Generator.
 */

static void mt_seed_system(struct sp_random *r)
{
	uint32_t key[MT_N];

	sp_urandom(key, sizeof(key));
	mt_init_by_array(r, key, MT_N);
}

/**
 * @brief One-time seeding of the process-wide generator.
 */

static void shared_rng_init(void)
{
	mt_seed_system(&shared_rng);
	shared_rng.shared = true;
}

/**
 * @brief The generator a call works on.
 *
 * @param r  Caller's generator, or NULL.
 * @return r, or the process-wide generator.
 */

static struct sp_random *rng(struct sp_random *r)
{
	if (r)
		return r;

	pthread_once(&shared_rng_once, shared_rng_init);

	return &shared_rng;
}

struct sp_random *sp_random_new(void)
{
	struct sp_random *r = sp_alloc_atomic(sizeof(*r));

	mt_seed_system(r);

	return r;
}

struct sp_random *sp_random_new_int(int64_t seed)
{
	struct sp_random *r = sp_alloc_atomic(sizeof(*r));
	uint64_t n = seed < 0 ? 0 - (uint64_t)seed : (uint64_t)seed;
	uint32_t key[2] = { (uint32_t)n, (uint32_t)(n >> 32) };

	mt_init_by_array(r, key, key[1] ? 2 : 1);

	return r;
}

struct sp_random *sp_random_new_str(const char *seed)
{
	struct sp_random *r = sp_alloc_atomic(sizeof(*r));
	size_t seed_len = seed ? strlen(seed) : 0, len = seed_len + 64, skip = 0, words, i, j;
	struct sp_bytes digest = sp_hash_bytes(SP_HASH_SHA512, seed, seed_len);
	uint8_t *big = sp_alloc_atomic(len);
	uint32_t *key;

	/*
	 * The seed is the big-endian integer made of the text followed by its
	 * SHA-512; the state is initialised from its 32-bit words, lowest first.
	 */

	if (seed_len)
		memcpy(big, seed, seed_len);

	memcpy(big + seed_len, digest.data, 64);

	while (skip < len && !big[skip])
		skip++;

	words = (len - skip + 3) / 4;

	if (!words)
		words = 1;

	key = sp_alloc_atomic(words * sizeof(*key));

	for (i = 0; i < len - skip; i++) {
		j = len - 1 - i;
		key[i / 4] |= (uint32_t)big[j] << (8 * (i % 4));
	}

	mt_init_by_array(r, key, words);

	return r;
}

double sp_random_random(struct sp_random *r)
{
	uint32_t a, b;

	r = rng(r);
	a = mt_next(r) >> 5;
	b = mt_next(r) >> 6;

	return (a * 67108864.0 + b) * (1.0 / 9007199254740992.0);
}

double sp_random_uniform(struct sp_random *r, double a, double b)
{
	return a + (b - a) * sp_random_random(r);
}

uint64_t sp_random_getrandbits(struct sp_random *r, int k)
{
	uint64_t low, high;

	if (k < 0) {
		sp_raise(&ValueError, "number of bits must be non-negative");

		return 0;
	}

	if (k > 64) {
		sp_raise(&ValueError, "number of bits must be at most 64");

		return 0;
	}

	if (k == 0)
		return 0;

	r = rng(r);

	if (k <= 32)
		return mt_next(r) >> (32 - k);

	low = mt_next(r);
	high = mt_next(r) >> (64 - k);

	return high << 32 | low;
}

int64_t sp_random_randbelow(struct sp_random *r, int64_t n)
{
	uint64_t v;
	int k;

	if (n <= 0)
		return 0;

	k = bit_length((uint64_t)n);

	do {
		v = sp_random_getrandbits(r, k);
	} while (v >= (uint64_t)n);

	return (int64_t)v;
}

/**
 * @brief Floor division, rounding towards minus infinity.
 *
 * @param a  Dividend.
 * @param b  Divisor, not zero.
 * @return floor(a / b).
 */

static int64_t floor_div(int64_t a, int64_t b)
{
	int64_t q = a / b;

	if ((a % b != 0) && ((a < 0) != (b < 0)))
		q--;

	return q;
}

int64_t sp_random_randrange(struct sp_random *r, int64_t start, int64_t stop, int64_t step)
{
	int64_t width = stop - start, n;

	if (step == 1) {
		if (width > 0)
			return start + sp_random_randbelow(r, width);

		sp_raise(&ValueError, "empty range in randrange(%lld, %lld)", (long long)start,
			 (long long)stop);

		return 0;
	}

	if (step > 0) {
		n = floor_div(width + step - 1, step);
	} else if (step < 0) {
		n = floor_div(width + step + 1, step);
	} else {
		sp_raise(&ValueError, "zero step for randrange()");

		return 0;
	}

	if (n <= 0) {
		sp_raise(&ValueError, "empty range in randrange(%lld, %lld, %lld)",
			 (long long)start, (long long)stop, (long long)step);

		return 0;
	}

	return start + step * sp_random_randbelow(r, n);
}

int64_t sp_random_randint(struct sp_random *r, int64_t a, int64_t b)
{
	return sp_random_randrange(r, a, b + 1, 1);
}

ssize_t sp_random_choice(struct sp_random *r, size_t n)
{
	if (!n)
		return SP_RAISE_INT(&IndexError, "Cannot choose from an empty sequence");

	return (ssize_t)sp_random_randbelow(r, (int64_t)n);
}

const char *sp_random_choice_str(struct sp_random *r, const struct sp_strv *items)
{
	ssize_t i = sp_random_choice(r, items ? items->len : 0);

	return i < 0 ? NULL : items->items[i];
}

void sp_random_shuffle(struct sp_random *r, void **items, size_t n)
{
	size_t i, j;
	void *tmp;

	for (i = n; i-- > 1;) {
		j = (size_t)sp_random_randbelow(r, (int64_t)i + 1);
		tmp = items[i];
		items[i] = items[j];
		items[j] = tmp;
	}
}

void sp_random_shuffle_strv(struct sp_random *r, struct sp_strv *items)
{
	if (items)
		sp_random_shuffle(r, (void **)items->items, items->len);
}

void sp_random_shuffle_vec(struct sp_random *r, struct sp_vec *items)
{
	if (items)
		sp_random_shuffle(r, items->items, items->len);
}

size_t *sp_random_sample(struct sp_random *r, size_t n, size_t k)
{
	size_t *result, *pool, *seen, setsize = 21, cap, mask, slot, i, j;
	double exponent;

	if (k > n)
		return sp_raise(&ValueError, "Sample larger than population or is negative");

	result = sp_alloc_atomic((k ? k : 1) * sizeof(*result));

	/*
	 * Small populations are drawn from a shrinking pool; large ones by
	 * rejecting positions already taken. The threshold is part of the
	 * sequence: it decides how many draws each selection costs.
	 */

	if (k > 5) {
		exponent = ceil(log((double)(k * 3)) / log(4.0));
		setsize = exponent >= 31 ? SIZE_MAX : setsize + ((size_t)1 << (2 * (int)exponent));
	}

	if (n <= setsize) {
		pool = sp_alloc_atomic((n ? n : 1) * sizeof(*pool));

		for (i = 0; i < n; i++)
			pool[i] = i;

		for (i = 0; i < k; i++) {
			j = (size_t)sp_random_randbelow(r, (int64_t)(n - i));
			result[i] = pool[j];
			pool[j] = pool[n - i - 1];
		}

		return result;
	}

	for (cap = 16; cap < 2 * k; cap *= 2)
		;

	mask = cap - 1;
	seen = sp_alloc_atomic(cap * sizeof(*seen));

	for (i = 0; i < k;) {
		j = (size_t)sp_random_randbelow(r, (int64_t)n);

		/* Positions are stored plus one, 0 marking a free slot. */

		for (slot = (j * 0x9e3779b97f4a7c15ULL >> 20) & mask;
		     seen[slot] && seen[slot] != j + 1; slot = (slot + 1) & mask)
			;

		if (seen[slot])
			continue;

		seen[slot] = j + 1;
		result[i++] = j;
	}

	return result;
}

struct sp_strv *sp_random_sample_strv(struct sp_random *r, const struct sp_strv *items, size_t k)
{
	size_t n = items ? items->len : 0, i;
	size_t *picked = sp_random_sample(r, n, k);
	struct sp_strv *out;

	if (!picked)
		return NULL;

	out = sp_strv_new();

	for (i = 0; i < k; i++)
		sp_strv_push(out, items->items[picked[i]]);

	return out;
}
