/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Digests, message authentication, secure tokens, UUIDs, Base64 and the
 * pseudo-random generator.
 *
 * Digests and tokens are returned as fresh collected memory. A byte result is
 * a struct sp_bytes whose data is never NULL on success and is followed by a
 * NUL byte, so that decoded text can be used as a string once validated.
 */

#ifndef SP_HASH_H
#define SP_HASH_H

#include <common/sp_coll.h>
#include <common/sp_core.h>
#include <common/sp_str.h>

class Hash;
class Hmac;
class Random;

typedef struct evp_md_ctx_st EVP_MD_CTX;
typedef struct evp_mac_ctx_st EVP_MAC_CTX;

/** Digest algorithms. */

enum sp_hash_alg {
	SP_HASH_MD5,
	SP_HASH_SHA1,
	SP_HASH_SHA224,
	SP_HASH_SHA256,
	SP_HASH_SHA384,
	SP_HASH_SHA512,
	SP_HASH_BLAKE2B, /**< 64-byte output, no key: see Hash::blake2b() for the rest. */
};

/**
 * @brief Lowercase hexadecimal text of a byte string.
 *
 * @param data  Bytes to write.
 * @param len   Number of bytes.
 * @return 2 * len hexadecimal digits.
 */

char *sp_hex(const void *data, size_t len);

#define BLAKE2B_BLOCK 128

/** State of a BLAKE2b computation (RFC 7693). */

struct blake2b {
	uint64_t h[8];
	uint64_t t[2];                /**< Bytes compressed so far, 128-bit counter. */
	uint8_t buf[BLAKE2B_BLOCK];   /**< Last block, kept until more data or the end. */
	size_t buflen;
	size_t outlen;
};

/** Incremental digest: an EVP context, or the BLAKE2b state. */

class Hash {
public:
	enum sp_hash_alg alg;
	EVP_MD_CTX *ctx;              /**< NULL for BLAKE2b. */
	struct blake2b b2;

	/**
	 * @brief Starts an incremental digest.
	 *
	 * @param alg  Algorithm.
	 * @return The digest object, fed with Hash::update().
	 */

	static Hash *create(enum sp_hash_alg alg);

	/**
	 * @brief Starts an incremental BLAKE2b digest with a key and an output size.
	 *
	 * @param key          Key, NULL for none.
	 * @param key_len      Key length, at most 64.
	 * @param digest_size  Output length in bytes, 1 to 64.
	 * @return The digest object; NULL with a pending error on bad parameters.
	 * @exception ValueError when the key or the digest size is out of range.
	 */

	static Hash *blake2b(const void *key, size_t key_len, size_t digest_size);

	/**
	 * @brief Feeds bytes to a digest.
	 *
	 * @param h     Digest object.
	 * @param data  Bytes to add.
	 * @param len   Number of bytes.
	 */

	static void update(Hash *h, const void *data, size_t len);

	/**
	 * @brief Feeds the bytes of a string to a digest.
	 *
	 * @param s  Text; NULL reads as "".
	 */

	void update_str(const char *s);

	/**
	 * @brief Digest of what was fed so far; the object can still be updated.
	 *
	 * @param h  Digest object.
	 * @return The raw digest.
	 */

	static struct sp_bytes digest(const Hash *h);

	/**
	 * @brief Hexadecimal digest of what was fed so far.
	 *
	 * @return Lowercase hexadecimal text.
	 */

	char *hexdigest() const;

	/**
	 * @brief Output length of a digest object.
	 *
	 * @return Length in bytes.
	 */

	size_t digest_size() const;

	/**
	 * @brief Independent copy of a digest object, with the same data fed.
	 *
	 * @return The copy.
	 */

	Hash *copy() const;

	/**
	 * @brief One-shot digest of a byte string.
	 *
	 * @param alg   Algorithm.
	 * @param data  Bytes to hash.
	 * @param len   Number of bytes.
	 * @return The raw digest.
	 */

	static struct sp_bytes bytes(enum sp_hash_alg alg, const void *data, size_t len);

	/**
	 * @brief One-shot hexadecimal digest of a byte string.
	 *
	 * @param alg   Algorithm.
	 * @param data  Bytes to hash.
	 * @param len   Number of bytes.
	 * @return Lowercase hexadecimal text.
	 */

	static char *hex(enum sp_hash_alg alg, const void *data, size_t len);
};

/**
 * @brief SHA-256 of the bytes of a string, in hexadecimal.
 *
 * @param text  Text; NULL reads as "".
 * @return 64 hexadecimal digits.
 */

char *sp_sha256_hex(const char *text);

/**
 * @brief SHA-256 of a byte string, in hexadecimal.
 *
 * @param data  Bytes to hash.
 * @param len   Number of bytes.
 * @return 64 hexadecimal digits.
 */

char *sp_sha256_hex_bytes(const void *data, size_t len);

/**
 * @brief MD5 of the bytes of a string, in hexadecimal.
 *
 * @param text  Text; NULL reads as "".
 * @return 32 hexadecimal digits.
 */

char *sp_md5_hex(const char *text);

/**
 * @brief MD5 of a byte string, in hexadecimal.
 *
 * @param data  Bytes to hash.
 * @param len   Number of bytes.
 * @return 32 hexadecimal digits.
 */

char *sp_md5_hex_bytes(const void *data, size_t len);

/**
 * @brief One-shot BLAKE2b with a key and an output size, in hexadecimal.
 *
 * @param data         Bytes to hash.
 * @param len          Number of bytes.
 * @param key          Key, NULL for none.
 * @param key_len      Key length, at most 64.
 * @param digest_size  Output length in bytes, 1 to 64.
 * @return 2 * digest_size hexadecimal digits; NULL with a pending error.
 * @exception ValueError when the key or the digest size is out of range.
 */

char *sp_blake2b_hex(const void *data, size_t len, const void *key, size_t key_len,
		     size_t digest_size);

/** Incremental HMAC. */

class Hmac {
public:
	EVP_MAC_CTX *ctx;

	/**
	 * @brief Starts an incremental HMAC.
	 *
	 * @param alg      Digest algorithm.
	 * @param key      Secret key.
	 * @param key_len  Key length.
	 * @return The HMAC object, fed with Hmac::update().
	 */

	static Hmac *create(enum sp_hash_alg alg, const void *key, size_t key_len);

	/**
	 * @brief Feeds bytes to an HMAC.
	 *
	 * @param data  Bytes to add.
	 * @param len   Number of bytes.
	 */

	void update(const void *data, size_t len);

	/**
	 * @brief Authentication code of what was fed so far; the object stays usable.
	 *
	 * @return The raw code.
	 */

	struct sp_bytes digest() const;

	/**
	 * @brief Hexadecimal authentication code of what was fed so far.
	 *
	 * @return Lowercase hexadecimal text.
	 */

	char *hexdigest() const;

	/**
	 * @brief One-shot HMAC of a message.
	 *
	 * @param alg      Digest algorithm.
	 * @param key      Secret key.
	 * @param key_len  Key length.
	 * @param msg      Message.
	 * @param msg_len  Message length.
	 * @return The raw code.
	 */

	static struct sp_bytes bytes(enum sp_hash_alg alg, const void *key, size_t key_len,
				     const void *msg, size_t msg_len);

	/**
	 * @brief One-shot HMAC of a message, in hexadecimal.
	 *
	 * @param alg      Digest algorithm.
	 * @param key      Secret key.
	 * @param key_len  Key length.
	 * @param msg      Message.
	 * @param msg_len  Message length.
	 * @return Lowercase hexadecimal text.
	 */

	static char *hex(enum sp_hash_alg alg, const void *key, size_t key_len, const void *msg,
			 size_t msg_len);
};

/**
 * @brief Compares two byte strings in a time that does not depend on where they differ.
 *
 * @param a      First byte string.
 * @param a_len  Its length.
 * @param b      Second byte string.
 * @param b_len  Its length.
 * @return true when both have the same length and content.
 */

bool sp_compare_digest(const void *a, size_t a_len, const void *b, size_t b_len);

/**
 * @brief Constant-time comparison of two strings.
 *
 * @param a  First string; NULL reads as "".
 * @param b  Second string; NULL reads as "".
 * @return true when they are equal.
 */

bool sp_compare_digest_str(const char *a, const char *b);

/**
 * @brief Fills a buffer from the operating system's secure random source.
 *
 * @param out  Buffer to fill.
 * @param len  Number of bytes wanted.
 */

void sp_urandom(void *out, size_t len);

/**
 * @brief Secure random bytes.
 *
 * @param n  Number of bytes.
 * @return The bytes.
 */

struct sp_bytes sp_token_bytes(size_t n);

/**
 * @brief Secure random token in hexadecimal.
 *
 * @param n  Number of random bytes; the text is twice as long.
 * @return The token.
 */

char *sp_token_hex(size_t n);

/**
 * @brief Secure random token in URL-safe Base64, without padding.
 *
 * @param n  Number of random bytes.
 * @return The token.
 */

char *sp_token_urlsafe(size_t n);

/**
 * @brief Secure random integer in [0, n).
 *
 * @param n  Exclusive upper bound, positive.
 * @return The integer; -1 with a pending error when n is not positive.
 * @exception ValueError when n <= 0.
 */

int64_t sp_secrets_randbelow(int64_t n);

/**
 * @brief Random (version 4) UUID in its canonical 36-character form.
 *
 * @return "xxxxxxxx-xxxx-4xxx-yxxx-xxxxxxxxxxxx".
 */

char *sp_uuid4(void);

/**
 * @brief Random (version 4) UUID as 32 hexadecimal digits.
 *
 * @return The digits, without dashes.
 */

char *sp_uuid4_hex(void);

/**
 * @brief Parses a UUID and writes it back in canonical form.
 *
 * Accepts what a UUID constructor accepts: braces, an "urn:uuid:" prefix,
 * dashes anywhere, either letter case.
 *
 * @param text  UUID text.
 * @return The canonical lowercase form with dashes; NULL with a pending error.
 * @exception ValueError when the text is not 32 hexadecimal digits.
 */

char *sp_uuid_parse(const char *text);

/**
 * @brief Standard Base64 with padding.
 *
 * @param data  Bytes to encode.
 * @param len   Number of bytes.
 * @return The encoded text.
 */

char *sp_b64encode(const void *data, size_t len);

/**
 * @brief URL-safe Base64 ('-' and '_') with padding.
 *
 * @param data  Bytes to encode.
 * @param len   Number of bytes.
 * @return The encoded text.
 */

char *sp_urlsafe_b64encode(const void *data, size_t len);

/**
 * @brief Decodes standard Base64.
 *
 * Without validation, characters outside the alphabet are skipped and
 * anything after complete padding is ignored. With validation they are
 * errors, as are leading, interrupted or trailing-garbage padding.
 *
 * @param text      Encoded text.
 * @param validate  Refuse characters outside the alphabet.
 * @return The bytes; data is NULL with a pending error on failure.
 * @exception ValueError on bad padding, bad length, non-ASCII text or, when
 *            validating, a character outside the alphabet.
 */

struct sp_bytes sp_b64decode(const char *text, bool validate);

/**
 * @brief Decodes URL-safe Base64, without validation.
 *
 * @param text  Encoded text.
 * @return The bytes; data is NULL with a pending error on failure.
 * @exception ValueError on bad padding, bad length or non-ASCII text.
 */

struct sp_bytes sp_urlsafe_b64decode(const char *text);

#define MT_N 624

/** Mersenne Twister MT19937 state. */

class Random {
public:
	uint32_t mt[MT_N];
	int index;
	bool shared;                  /**< The process-wide generator: draws take the lock. */

	/**
	 * @brief Generator seeded from the operating system.
	 *
	 * @return A Mersenne Twister generator.
	 */

	static Random *create();

	/**
	 * @brief Generator seeded from an integer; the sign is ignored.
	 *
	 * @param seed  Seed.
	 * @return A generator whose sequence depends only on the seed.
	 */

	static Random *new_int(int64_t seed);

	/**
	 * @brief Generator seeded from a string.
	 *
	 * @param seed  Seed text; NULL reads as "".
	 * @return A generator whose sequence depends only on the seed.
	 */

	static Random *new_str(const char *seed);

	/**
	 * @brief Next float in [0.0, 1.0), with 53 random bits.
	 *
	 * @param r  Generator; NULL is the process-wide one, seeded from the system.
	 * @return The float.
	 */

	static double random(Random *r);

	/**
	 * @brief Float between a and b.
	 *
	 * @param r  Generator; NULL is the process-wide one.
	 * @param a  One end of the range.
	 * @param b  The other end.
	 * @return a + (b - a) * random().
	 */

	static double uniform(Random *r, double a, double b);

	/**
	 * @brief Integer with k random bits.
	 *
	 * @param r  Generator; NULL is the process-wide one.
	 * @param k  Number of bits, 0 to 64.
	 * @return The integer; 0 with a pending error when k is out of range.
	 * @exception ValueError when k is negative or above 64.
	 */

	static uint64_t getrandbits(Random *r, int k);

	/**
	 * @brief Integer in [0, n).
	 *
	 * @param n  Exclusive upper bound; 0 or less yields 0.
	 * @return The integer.
	 */

	int64_t randbelow(int64_t n);

	/**
	 * @brief Integer from range(start, stop, step).
	 *
	 * @param start  First value of the range.
	 * @param stop   Exclusive end of the range.
	 * @param step   Stride, not zero.
	 * @return The integer; test sp_err(), any value being valid.
	 * @exception ValueError when the range is empty or the step is zero.
	 */

	int64_t randrange(int64_t start, int64_t stop, int64_t step);

	/**
	 * @brief Integer in [a, b], both ends included.
	 *
	 * @param a  Lowest value.
	 * @param b  Highest value.
	 * @return The integer; test sp_err(), any value being valid.
	 * @exception ValueError when b < a.
	 */

	int64_t randint(int64_t a, int64_t b);

	/**
	 * @brief Index of a random element of a sequence of n items.
	 *
	 * @param n  Length of the sequence.
	 * @return The index; -1 with a pending error when the sequence is empty.
	 * @exception IndexError when n is 0.
	 */

	ssize_t choice(size_t n);

	/**
	 * @brief Random element of a list of strings.
	 *
	 * @param items  List to pick from.
	 * @return The element; NULL with a pending error when the list is empty.
	 * @exception IndexError when the list is empty.
	 */

	const char *choice_str(const Strv *items);

	/**
	 * @brief Shuffles an array of pointers in place.
	 *
	 * @param items  Array to shuffle.
	 * @param n      Number of items.
	 */

	void shuffle(void **items, size_t n);

	/**
	 * @brief Shuffles a list of strings in place.
	 *
	 * @param items  List to shuffle.
	 */

	void shuffle_strv(Strv *items);

	/**
	 * @brief Shuffles a vector in place.
	 *
	 * @param items  Vector to shuffle.
	 */

	void shuffle_vec(Vec *items);

	/**
	 * @brief Picks k distinct positions out of a population of n, in selection order.
	 *
	 * @param n  Size of the population.
	 * @param k  Number of positions wanted.
	 * @return An array of k indices; NULL with a pending error when k > n.
	 * @exception ValueError when the sample is larger than the population.
	 */

	size_t *sample(size_t n, size_t k);

	/**
	 * @brief Picks k distinct elements of a list of strings, in selection order.
	 *
	 * @param items  Population.
	 * @param k      Number of elements wanted.
	 * @return The sample; NULL with a pending error when k exceeds the population.
	 * @exception ValueError when the sample is larger than the population.
	 */

	Strv *sample_strv(const Strv *items, size_t k);
};

#endif
