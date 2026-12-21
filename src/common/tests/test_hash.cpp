/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* The expected values are what the reference interpreter prints for the same input. */

#include <common/sp_test.h>

#include <common/sp_hash.h>

#define FOX "The quick brown fox jumps over the lazy dog \xC3\xA9\xE4\xB8\xAD"

/**
 * @brief Every algorithm on the empty input and on one UTF-8 sentence.
 */

static void test_digests(void)
{
	static const struct {
		enum sp_hash_alg alg;
		const char *empty;
		const char *fox;
	} cases[] = {
		{ SP_HASH_MD5, "d41d8cd98f00b204e9800998ecf8427e",
		  "2bdce3b679dec3cc8aa2635e0a20cb50" },
		{ SP_HASH_SHA1, "da39a3ee5e6b4b0d3255bfef95601890afd80709",
		  "0c1bde6fa82581551cacdd91d2e03b5cde2b22bc" },
		{ SP_HASH_SHA224, "d14a028c2a3a2bc9476102bb288234c415a2b01f828ea62ac5b3e42f",
		  "2aa6a6e7af9b8039142f3966d14976b4f1a90452dbd5b1b481165523" },
		{ SP_HASH_SHA256,
		  "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
		  "524ef43bf556629590d479e7e16817639e8e3ab4e95d2dab15f8bc9a5b0f7dc3" },
		{ SP_HASH_SHA384,
		  "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da"
		  "274edebfe76f65fbd51ad2f14898b95b",
		  "f1b5668b788a33c65c7532ec44a04a94a603b03860a2120b7e4554c8b5c8e4af"
		  "bc2b5d9a3e7d0217c7e64178253b4e14" },
		{ SP_HASH_SHA512,
		  "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
		  "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e",
		  "5a32c1bb4ad99c8e0e1620b31ba0cc20be5daee22b0fcdd3f286d62838e547df"
		  "26a9fb89710d965f26c8234490b3a414ac0c349dc1b6d3aba0c9faea31394cc6" },
		{ SP_HASH_BLAKE2B,
		  "786a02f742015903c6c6fd852552d272912f4740e15847618a86e217f71f5419"
		  "d25e1031afee585313896444934eb04b903a685b1448b755d56f701afe9be2ce",
		  "b4e77e387890384e31cce21ce6c47ec7f3094d75f01e79409d64682562a75762"
		  "10f7468596b8f28e25d0159a248e4bef98b076f8fb77d040ff9834b99c97fe3d" },
	};
	Hash *h;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT_STR(Hash::hex(cases[i].alg, "", 0), cases[i].empty);
		SP_EXPECT_STR(Hash::hex(cases[i].alg, FOX, strlen(FOX)), cases[i].fox);

		h = Hash::create(cases[i].alg);
		Hash::update(h, FOX, 10);
		h->update_str(FOX + 10);
		SP_EXPECT_STR(h->hexdigest(), cases[i].fox);
		SP_EXPECT_INT(h->digest_size(), strlen(cases[i].fox) / 2);
		SP_EXPECT_INT(Hash::digest(h).len, strlen(cases[i].fox) / 2);
	}

	SP_EXPECT_STR(sp_sha256_hex(FOX), cases[3].fox);
	SP_EXPECT_STR(sp_sha256_hex(NULL), cases[3].empty);
	SP_EXPECT_STR(sp_sha256_hex_bytes(FOX, strlen(FOX)), cases[3].fox);
	SP_EXPECT_STR(sp_md5_hex(FOX), cases[0].fox);
	SP_EXPECT_STR(sp_slice(sp_md5_hex("docs/readme.md:3"), 0, 16), "3f3b0b0b8f60281a");
	SP_EXPECT_STR(sp_hex("\x00\xff\x10", 3), "00ff10");
}

/**
 * @brief A digest read in the middle of the input keeps accepting data.
 */

static void test_incremental(void)
{
	Hash *h = Hash::create(SP_HASH_SHA256), *copy;
	int i;

	Hash::update(h, "abc", 3);
	SP_EXPECT_STR(h->hexdigest(),
		      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	copy = h->copy();

	for (i = 0; i < 100; i++)
		Hash::update(h, "def", 3);

	SP_EXPECT_STR(h->hexdigest(),
		      "8f5c8cfab90b55c118ca9624fa11e15f90f28a037632f5feac798f00683b2d00");
	SP_EXPECT_STR(copy->hexdigest(),
		      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

/**
 * @brief BLAKE2b with a key and a shortened output, one-shot and in pieces.
 */

static void test_blake2b(void)
{
	uint8_t key[32], big[300];
	Hash *h;
	size_t i;

	for (i = 0; i < sizeof(key); i++)
		key[i] = (uint8_t)i;

	memset(big, 'x', sizeof(big));

	SP_EXPECT_STR(sp_blake2b_hex("causal value", 12, key, sizeof(key), 32),
		      "d872562faae328481c125eb881505c54dc20c50274df7903b618bb1306e3fb7c");
	SP_EXPECT_STR(sp_blake2b_hex(big, sizeof(big), "k", 1, 20),
		      "5309d4b9de7c253bb964ac09055a007e51b2b733");
	SP_EXPECT_STR(sp_blake2b_hex("abc", 3, NULL, 0, 16), "cf4ab791c62b8d2b2109c90275287816");

	h = Hash::blake2b("k", 1, 20);

	for (i = 0; i < sizeof(big); i += 7)
		Hash::update(h, big + i, sizeof(big) - i < 7 ? sizeof(big) - i : 7);

	SP_EXPECT_STR(h->hexdigest(), "5309d4b9de7c253bb964ac09055a007e51b2b733");
	SP_EXPECT_INT(h->digest_size(), 20);

	SP_EXPECT(Hash::blake2b(NULL, 0, 0) == NULL && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "digest_size must be between 1 and 64 bytes");
	sp_err_clear();
	SP_EXPECT(sp_blake2b_hex("", 0, big, 65, 32) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "maximum key length is 64 bytes");
	sp_err_clear();
}

/**
 * @brief HMAC one-shot and incremental, long and empty keys, digest comparison.
 */

static void test_hmac(void)
{
	static const char signed_body[] = "msg_1.1700000000.{\"a\":1}";
	char long_key[200];
	struct sp_bytes mac;
	Hmac *h;

	memset(long_key, 'k', sizeof(long_key));

	SP_EXPECT_STR(Hmac::hex(SP_HASH_SHA256, "key", 3,
				  "The quick brown fox jumps over the lazy dog", 43),
		      "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
	SP_EXPECT_STR(Hmac::hex(SP_HASH_SHA512, long_key, sizeof(long_key), "msg", 3),
		      "b5245971beb52a5a986812c4666a05c735bf5bb7aba32eae2192adad605df411"
		      "2d6c285d1c46cf81ccb7ab8c2c3b7b3c6793216909b5add05223ed21f24cdb1e");
	SP_EXPECT_STR(Hmac::hex(SP_HASH_MD5, "", 0, "", 0), "74e6f7298a9c2d168935f58c001bad88");

	mac = Hmac::bytes(SP_HASH_SHA256, "secret", 6, signed_body, strlen(signed_body));
	SP_EXPECT_STR(sp_b64encode(mac.data, mac.len),
		      "Q5nZ7DiOGwijBBqvBVAK6c0zDr2JLkXI7TaV4f+Q2vY=");

	h = Hmac::create(SP_HASH_SHA1, "key", 3);
	h->update("part one, ", 10);
	SP_EXPECT_STR(h->hexdigest(), "95b9b61931435aede473f0165b607a1d311a4363");
	h->update("part two", 8);
	SP_EXPECT_STR(h->hexdigest(), "b986a459958b86a816e677c0376a8ddb234da70b");
	SP_EXPECT_INT(h->digest().len, 20);

	SP_EXPECT(sp_compare_digest("abc", 3, "abc", 3));
	SP_EXPECT(!sp_compare_digest("abc", 3, "abd", 3));
	SP_EXPECT(!sp_compare_digest("abc", 3, "abcd", 4));
	SP_EXPECT(!sp_compare_digest("abcd", 4, "abc", 3));
	SP_EXPECT(sp_compare_digest("", 0, "", 0));
	SP_EXPECT(sp_compare_digest_str("token", "token"));
	SP_EXPECT(!sp_compare_digest_str("token", "tokeN"));
	SP_EXPECT(sp_compare_digest_str(NULL, "") && !sp_compare_digest_str(NULL, "x"));
}

/**
 * @brief Decodes text and returns the result as a string, or the error message.
 *
 * @param text      Encoded text.
 * @param validate  Strict alphabet and padding.
 * @return The decoded bytes as text, or "!" followed by the error message.
 */

static const char *decoded(const char *text, bool validate)
{
	struct sp_bytes out = sp_b64decode(text, validate);
	const char *msg;

	if (out.data)
		return (const char *)out.data;

	msg = sp_cat("!", sp_err_msg(), NULL);
	sp_err_clear();

	return msg;
}

/**
 * @brief Base64 in both alphabets, with the lenient and the strict decoder.
 */

static void test_base64(void)
{
	struct sp_bytes raw;

	SP_EXPECT_STR(sp_b64encode("", 0), "");
	SP_EXPECT_STR(sp_b64encode("f", 1), "Zg==");
	SP_EXPECT_STR(sp_b64encode("fo", 2), "Zm8=");
	SP_EXPECT_STR(sp_b64encode("foo", 3), "Zm9v");
	SP_EXPECT_STR(sp_b64encode("foob", 4), "Zm9vYg==");
	SP_EXPECT_STR(sp_b64encode("\xfb\xff\xfe\x00\x01", 5), "+//+AAE=");

	SP_EXPECT_STR(decoded("Zm9v\nYmFy", false), "foobar");
	SP_EXPECT_STR(decoded("Zm9v\nYmFy", true), "!Only base64 data is allowed");
	SP_EXPECT_STR(decoded("Zg==", true), "f");
	SP_EXPECT_STR(decoded("Zg=", true), "!Incorrect padding");
	SP_EXPECT_STR(decoded("Zg", false), "!Incorrect padding");
	SP_EXPECT_STR(decoded("Z", false),
		      "!Invalid base64-encoded string: number of data characters (1) "
		      "cannot be 1 more than a multiple of 4");
	SP_EXPECT_STR(decoded("Zm9vY", false),
		      "!Invalid base64-encoded string: number of data characters (5) "
		      "cannot be 1 more than a multiple of 4");
	SP_EXPECT_STR(decoded("=Zg==", true), "!Leading padding not allowed");
	SP_EXPECT_STR(decoded("=Zg==", false), "f");
	SP_EXPECT_STR(decoded("Zg==Zg==", true), "!Excess data after padding");
	SP_EXPECT_STR(decoded("Zg==Zg==", false), "f");
	SP_EXPECT_STR(decoded("Zg=a=", true), "!Discontinuous padding not allowed");
	SP_EXPECT_STR(decoded("Zm9v!", true), "!Only base64 data is allowed");
	SP_EXPECT_STR(decoded("Zm9v!", false), "foo");
	SP_EXPECT_STR(decoded("Zm\xC3\xA9" "9v", false),
		      "!string argument should contain only ASCII characters");
	SP_EXPECT_STR(decoded("", true), "");
	SP_EXPECT_STR(decoded("-_-_", false), "");

	sp_b64decode("Zg=", true);
	SP_EXPECT(sp_err_is(&ValueError));
	sp_err_clear();

	raw = sp_b64decode("+/+/", true);
	SP_EXPECT_STR(sp_hex(raw.data, raw.len), "fbffbf");
}

/**
 * @brief Tells whether a text is made of hexadecimal digits only.
 *
 * @param s  Text.
 * @return true when every character is 0-9 or a-f.
 */

static bool all_hex(const char *s)
{
	return strspn(s, "0123456789abcdef") == strlen(s);
}

/**
 * @brief Tokens and UUIDs: lengths, alphabets and version bits.
 */

static void test_tokens(void)
{
	char *hex = sp_token_hex(12), *url = sp_token_urlsafe(32);
	char *id = sp_uuid4(), *bare = sp_uuid4_hex();
	struct sp_bytes raw = sp_token_bytes(32);
	int i;

	SP_EXPECT(strlen(hex) == 24 && all_hex(hex));
	SP_EXPECT_INT(strlen(url), 43);
	SP_EXPECT(strspn(url, "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
			       "abcdefghijklmnopqrstuvwxyz0123456789-_") == 43);
	SP_EXPECT(raw.len == 32 && raw.data != NULL);
	SP_EXPECT(!sp_streq(sp_token_hex(16), sp_token_hex(16)));
	SP_EXPECT_STR(sp_token_hex(0), "");

	SP_EXPECT_INT(strlen(id), 36);
	SP_EXPECT(id[8] == '-' && id[13] == '-' && id[18] == '-' && id[23] == '-');
	SP_EXPECT(id[14] == '4' && strchr("89ab", id[19]) != NULL);
	SP_EXPECT(all_hex(sp_replace(id, "-", "")));
	SP_EXPECT(strlen(bare) == 32 && all_hex(bare));
	SP_EXPECT(bare[12] == '4' && strchr("89ab", bare[16]));
	SP_EXPECT(!sp_streq(sp_uuid4(), sp_uuid4()));

	for (i = 0; i < 200; i++)
		SP_EXPECT(sp_secrets_randbelow(7) >= 0 && sp_secrets_randbelow(7) < 7);

	SP_EXPECT(sp_secrets_randbelow(0) == -1);
	SP_EXPECT_STR(sp_err_msg(), "Upper bound must be positive.");
	sp_err_clear();
}

/**
 * @brief Draws one value from each derived method, in a fixed order.
 *
 * @param r  Seeded generator.
 * @return The values, separated by spaces.
 */

static const char *sequence(Random *r)
{
	Buf *out = Buf::create();
	size_t *picked;
	size_t i;

	out->addf("%s ", sp_float_repr(Random::random(r)));
	out->addf("%s ", sp_float_repr(Random::random(r)));
	out->addf("%llu ", (unsigned long long)Random::getrandbits(r, 32));
	out->addf("%llu ", (unsigned long long)Random::getrandbits(r, 64));
	out->addf("%lld ", (long long)r->randrange(0, 100, 5));
	out->addf("%lld ", (long long)r->randrange(0, 1000000000000LL, 1));
	out->addf("%s ", sp_float_repr(Random::uniform(r, 1.5, 9.5)));

	picked = r->sample(10, 4);

	for (i = 0; i < 4; i++)
		out->addf("%zu%s", picked[i], i < 3 ? "," : " ");

	picked = r->sample(1000, 12);

	for (i = 0; i < 12; i++)
		out->addf("%zu%s", picked[i], i < 11 ? "," : "");

	return out->str();
}

/**
 * @brief Seeded sequences, from integers and from strings, bit for bit.
 */

static void test_random(void)
{
	Random *r = Random::new_int(1);
	double x;
	int i;

	SP_EXPECT_STR(sequence(Random::new_int(0)),
		      "0.8444218515250481 0.7579544029403025 1806341205 4776171008201404212 80 "
		      "444468675045 8.845874654281054 4,7,5,9 "
		      "913,929,223,516,142,288,143,773,97,633,818,256");
	SP_EXPECT_STR(sequence(Random::new_int(42)),
		      "0.6394267984578837 0.025010755222666936 1181241943 4117511471858006928 20 "
		      "114832269481 6.91359589938329 8,1,6,0 "
		      "30,95,223,238,517,616,27,574,203,733,665,718");
	SP_EXPECT_STR(sequence(Random::new_int(-42)), sequence(Random::new_int(42)));
	SP_EXPECT_STR(sequence(Random::new_int(1099511627783LL)),
		      "0.6137037779936511 0.8149162973309487 4058793509 10521851240000246337 75 "
		      "140082890609 5.634516619161959 8,5,6,3 "
		      "460,884,918,381,230,862,915,455,768,608,184,140");
	SP_EXPECT_STR(sequence(Random::new_str("")),
		      "0.9602256525641875 0.595411957851699 1666497616 13532181612435214026 35 "
		      "377339697177 7.693332828480332 0,5,8,6 "
		      "49,470,399,314,197,839,172,522,272,401,679,26");
	SP_EXPECT_STR(sequence(Random::new_str("spearka")),
		      "0.7339449125271651 0.9276600968001357 1740593450 1347832575504178420 30 "
		      "712403286877 8.545019701044016 8,2,3,7 "
		      "365,17,441,169,157,431,270,743,804,574,90,238");
	SP_EXPECT_STR(sequence(Random::new_str("s\xC3\xA9\xE4\xB8\xAD")),
		      "0.832619876088828 0.14751480649505067 79839666 12166203984377486535 40 "
		      "695381142172 4.407765134184671 2,1,9,0 "
		      "811,875,265,946,408,557,360,839,547,918,725,636");

	r->randrange(5, 5, 1);
	SP_EXPECT(sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "empty range in randrange(5, 5)");
	sp_err_clear();
	r->randrange(5, 1, 2);
	SP_EXPECT_STR(sp_err_msg(), "empty range in randrange(5, 1, 2)");
	sp_err_clear();
	r->randrange(1, 5, 0);
	SP_EXPECT_STR(sp_err_msg(), "zero step for randrange()");
	sp_err_clear();
	SP_EXPECT(r->choice(0) == -1 && sp_err_is(&IndexError));
	SP_EXPECT_STR(sp_err_msg(), "Cannot choose from an empty sequence");
	sp_err_clear();
	SP_EXPECT(r->sample(2, 3) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "Sample larger than population or is negative");
	sp_err_clear();
	Random::getrandbits(r, -1);
	SP_EXPECT_STR(sp_err_msg(), "number of bits must be non-negative");
	sp_err_clear();
	SP_EXPECT_INT(Random::getrandbits(r, 0), 0);

	for (i = 0; i < 100; i++) {
		x = Random::uniform(NULL, 0, 2.5);
		SP_EXPECT(x >= 0 && x <= 2.5);
	}

	x = Random::random(Random::create());
	SP_EXPECT(x >= 0 && x < 1);
}

/**
 * @brief Runs every check of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_digests);
	SP_RUN(test_incremental);
	SP_RUN(test_blake2b);
	SP_RUN(test_hmac);
	SP_RUN(test_base64);
	SP_RUN(test_tokens);
	SP_RUN(test_random);

	return sp_test_report();
}
