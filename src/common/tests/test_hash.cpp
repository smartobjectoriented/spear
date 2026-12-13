/* SPDX-License-Identifier: Apache-2.0 */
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
	struct sp_hash *h;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT_STR(sp_hash_hex(cases[i].alg, "", 0), cases[i].empty);
		SP_EXPECT_STR(sp_hash_hex(cases[i].alg, FOX, strlen(FOX)), cases[i].fox);

		h = sp_hash_new(cases[i].alg);
		sp_hash_update(h, FOX, 10);
		sp_hash_update_str(h, FOX + 10);
		SP_EXPECT_STR(sp_hash_hexdigest(h), cases[i].fox);
		SP_EXPECT_INT(sp_hash_digest_size(h), strlen(cases[i].fox) / 2);
		SP_EXPECT_INT(sp_hash_digest(h).len, strlen(cases[i].fox) / 2);
	}

	SP_EXPECT_STR(sp_sha256_hex(FOX), cases[3].fox);
	SP_EXPECT_STR(sp_sha256_hex(NULL), cases[3].empty);
	SP_EXPECT_STR(sp_sha256_hex_bytes(FOX, strlen(FOX)), cases[3].fox);
	SP_EXPECT_STR(sp_md5_hex(FOX), cases[0].fox);
	SP_EXPECT_STR(sp_slice(sp_md5_hex("docs/readme.md:3"), 0, 16), "3f3b0b0b8f60281a");
	SP_EXPECT_STR(sp_md5_hex_bytes("", 0), cases[0].empty);
	SP_EXPECT_STR(sp_hex("\x00\xff\x10", 3), "00ff10");
}

/**
 * @brief A digest read in the middle of the input keeps accepting data.
 */

static void test_incremental(void)
{
	struct sp_hash *h = sp_hash_new(SP_HASH_SHA256), *copy;
	int i;

	sp_hash_update(h, "abc", 3);
	SP_EXPECT_STR(sp_hash_hexdigest(h),
		      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	copy = sp_hash_copy(h);

	for (i = 0; i < 100; i++)
		sp_hash_update(h, "def", 3);

	SP_EXPECT_STR(sp_hash_hexdigest(h),
		      "8f5c8cfab90b55c118ca9624fa11e15f90f28a037632f5feac798f00683b2d00");
	SP_EXPECT_STR(sp_hash_hexdigest(copy),
		      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

/**
 * @brief BLAKE2b with a key and a shortened output, one-shot and in pieces.
 */

static void test_blake2b(void)
{
	uint8_t key[32], big[300];
	struct sp_hash *h;
	size_t i;

	for (i = 0; i < sizeof(key); i++)
		key[i] = (uint8_t)i;

	memset(big, 'x', sizeof(big));

	SP_EXPECT_STR(sp_blake2b_hex("causal value", 12, key, sizeof(key), 32),
		      "d872562faae328481c125eb881505c54dc20c50274df7903b618bb1306e3fb7c");
	SP_EXPECT_STR(sp_blake2b_hex(big, sizeof(big), "k", 1, 20),
		      "5309d4b9de7c253bb964ac09055a007e51b2b733");
	SP_EXPECT_STR(sp_blake2b_hex("abc", 3, NULL, 0, 16), "cf4ab791c62b8d2b2109c90275287816");

	h = sp_hash_blake2b("k", 1, 20);

	for (i = 0; i < sizeof(big); i += 7)
		sp_hash_update(h, big + i, sizeof(big) - i < 7 ? sizeof(big) - i : 7);

	SP_EXPECT_STR(sp_hash_hexdigest(h), "5309d4b9de7c253bb964ac09055a007e51b2b733");
	SP_EXPECT_INT(sp_hash_digest_size(h), 20);

	SP_EXPECT(sp_hash_blake2b(NULL, 0, 0) == NULL && sp_err_is(&ValueError));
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
	struct sp_hmac *h;

	memset(long_key, 'k', sizeof(long_key));

	SP_EXPECT_STR(sp_hmac_hex(SP_HASH_SHA256, "key", 3,
				  "The quick brown fox jumps over the lazy dog", 43),
		      "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8");
	SP_EXPECT_STR(sp_hmac_hex(SP_HASH_SHA512, long_key, sizeof(long_key), "msg", 3),
		      "b5245971beb52a5a986812c4666a05c735bf5bb7aba32eae2192adad605df411"
		      "2d6c285d1c46cf81ccb7ab8c2c3b7b3c6793216909b5add05223ed21f24cdb1e");
	SP_EXPECT_STR(sp_hmac_hex(SP_HASH_MD5, "", 0, "", 0), "74e6f7298a9c2d168935f58c001bad88");

	mac = sp_hmac_bytes(SP_HASH_SHA256, "secret", 6, signed_body, strlen(signed_body));
	SP_EXPECT_STR(sp_b64encode(mac.data, mac.len),
		      "Q5nZ7DiOGwijBBqvBVAK6c0zDr2JLkXI7TaV4f+Q2vY=");

	h = sp_hmac_new(SP_HASH_SHA1, "key", 3);
	sp_hmac_update(h, "part one, ", 10);
	SP_EXPECT_STR(sp_hmac_hexdigest(h), "95b9b61931435aede473f0165b607a1d311a4363");
	sp_hmac_update(h, "part two", 8);
	SP_EXPECT_STR(sp_hmac_hexdigest(h), "b986a459958b86a816e677c0376a8ddb234da70b");
	SP_EXPECT_INT(sp_hmac_digest(h).len, 20);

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
	SP_EXPECT_STR(sp_urlsafe_b64encode("\xfb\xff\xfe\x00\x01", 5), "-__-AAE=");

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
	raw = sp_urlsafe_b64decode("-_-_");
	SP_EXPECT_STR(sp_hex(raw.data, raw.len), "fbffbf");
	raw = sp_urlsafe_b64decode("-_-");
	SP_EXPECT(raw.data == NULL);
	SP_EXPECT_STR(sp_err_msg(), "Incorrect padding");
	sp_err_clear();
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
 * @brief Tokens and UUIDs: lengths, alphabets, version bits and parsing.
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
	SP_EXPECT_STR(sp_uuid_parse(id), id);
	SP_EXPECT(!sp_streq(sp_uuid4(), sp_uuid4()));

	SP_EXPECT_STR(sp_uuid_parse("{12345678-1234-5678-1234-567812345678}"),
		      "12345678-1234-5678-1234-567812345678");
	SP_EXPECT_STR(sp_uuid_parse("urn:uuid:12345678-1234-5678-1234-567812345678"),
		      "12345678-1234-5678-1234-567812345678");
	SP_EXPECT_STR(sp_uuid_parse("12345678123456781234567812345678"),
		      "12345678-1234-5678-1234-567812345678");
	SP_EXPECT_STR(sp_uuid_parse("ABCDEF00-0000-0000-0000-00000000000F"),
		      "abcdef00-0000-0000-0000-00000000000f");
	SP_EXPECT(sp_uuid_parse("1234") == NULL && sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "badly formed hexadecimal UUID string");
	sp_err_clear();
	SP_EXPECT(sp_uuid_parse("1234567812345678123456781234567g") == NULL);
	SP_EXPECT_STR(sp_err_msg(),
		      "invalid literal for int() with base 16: '1234567812345678123456781234567g'");
	sp_err_clear();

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

static const char *sequence(struct sp_random *r)
{
	struct sp_strv *letters =
		sp_strv_of("a", "b", "c", "d", "e", "f", "g", "h", "i", "j", NULL);
	struct sp_buf *out = sp_buf_new();
	size_t *picked;
	size_t i;

	sp_buf_addf(out, "%s ", sp_float_repr(sp_random_random(r)));
	sp_buf_addf(out, "%s ", sp_float_repr(sp_random_random(r)));
	sp_buf_addf(out, "%llu ", (unsigned long long)sp_random_getrandbits(r, 32));
	sp_buf_addf(out, "%llu ", (unsigned long long)sp_random_getrandbits(r, 64));
	sp_buf_addf(out, "%lld ", (long long)sp_random_randint(r, 1, 6));
	sp_buf_addf(out, "%lld ", (long long)sp_random_randrange(r, 0, 100, 5));
	sp_buf_addf(out, "%lld ", (long long)sp_random_randrange(r, 0, 1000000000000LL, 1));
	sp_buf_addf(out, "%s ", sp_float_repr(sp_random_uniform(r, 1.5, 9.5)));
	sp_buf_addf(out, "%s ", sp_random_choice_str(r, letters));
	sp_random_shuffle_strv(r, letters);
	sp_buf_addf(out, "%s ", sp_join("", letters));

	picked = sp_random_sample(r, 10, 4);

	for (i = 0; i < 4; i++)
		sp_buf_addf(out, "%zu%s", picked[i], i < 3 ? "," : " ");

	picked = sp_random_sample(r, 1000, 12);

	for (i = 0; i < 12; i++)
		sp_buf_addf(out, "%zu%s", picked[i], i < 11 ? "," : " ");

	sp_buf_add(out, sp_join("", sp_random_sample_strv(r, letters, 10)));

	return sp_buf_str(out);
}

/**
 * @brief Seeded sequences, from integers and from strings, bit for bit.
 */

static void test_random(void)
{
	struct sp_random *r = sp_random_new_int(1);
	struct sp_vec *vec = sp_vec_new();
	double x;
	int i;

	SP_EXPECT_STR(sequence(sp_random_new_int(0)),
		      "0.8444218515250481 0.7579544029403025 1806341205 4776171008201404212 5 75 "
		      "913899456057 3.9265018086314196 h jeigabhcdf 4,1,8,6 "
		      "700,338,483,573,103,362,444,323,625,655,934,209 dcfhaijbge");
	SP_EXPECT_STR(sequence(sp_random_new_int(42)),
		      "0.6394267984578837 0.025010755222666936 1181241943 4117511471858006928 2 15 "
		      "814655221101 8.637436541638763 b dfcebihagj 8,3,6,1 "
		      "459,603,284,828,890,6,777,825,163,714,432,348 bcehgdjfai");
	SP_EXPECT_STR(sequence(sp_random_new_int(-42)), sequence(sp_random_new_int(42)));
	SP_EXPECT_STR(sequence(sp_random_new_int(1099511627783LL)),
		      "0.6137037779936511 0.8149162973309487 4058793509 10521851240000246337 6 75 "
		      "140082890609 5.634516619161959 i eajibcdhgf 2,8,9,0 "
		      "258,77,772,376,136,133,735,591,601,31,862,579 jecfbigadh");
	SP_EXPECT_STR(sequence(sp_random_new_str("")),
		      "0.9602256525641875 0.595411957851699 1666497616 13532181612435214026 2 50 "
		      "686224820300 1.5581089835198778 j eihbcgdajf 6,0,3,5 "
		      "942,323,213,248,178,898,949,828,846,332,249,403 faejhbcigd");
	SP_EXPECT_STR(sequence(sp_random_new_str("spear")),
		      "0.6260917069030331 0.29548612930659957 274324713 18190712103638308650 1 55 "
		      "751564003553 2.014166309334059 a difachebjg 0,9,6,8 "
		      "546,846,627,732,27,893,348,629,774,552,810,126 ejdghcibaf");
	SP_EXPECT_STR(sequence(sp_random_new_str("s\xC3\xA9\xE4\xB8\xAD")),
		      "0.832619876088828 0.14751480649505067 79839666 12166203984377486535 3 55 "
		      "196423823341 2.1945935310569062 c jadfhcigeb 6,3,5,4 "
		      "788,342,220,892,918,24,118,454,689,430,358,753 cibaegfhjd");

	sp_random_randrange(r, 5, 5, 1);
	SP_EXPECT(sp_err_is(&ValueError));
	SP_EXPECT_STR(sp_err_msg(), "empty range in randrange(5, 5)");
	sp_err_clear();
	sp_random_randrange(r, 5, 1, 2);
	SP_EXPECT_STR(sp_err_msg(), "empty range in randrange(5, 1, 2)");
	sp_err_clear();
	sp_random_randrange(r, 1, 5, 0);
	SP_EXPECT_STR(sp_err_msg(), "zero step for randrange()");
	sp_err_clear();
	sp_random_randint(r, 3, 2);
	SP_EXPECT_STR(sp_err_msg(), "empty range in randrange(3, 3)");
	sp_err_clear();
	SP_EXPECT(sp_random_choice(r, 0) == -1 && sp_err_is(&IndexError));
	SP_EXPECT_STR(sp_err_msg(), "Cannot choose from an empty sequence");
	sp_err_clear();
	SP_EXPECT(sp_random_sample(r, 2, 3) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "Sample larger than population or is negative");
	sp_err_clear();
	sp_random_getrandbits(r, -1);
	SP_EXPECT_STR(sp_err_msg(), "number of bits must be non-negative");
	sp_err_clear();
	SP_EXPECT_INT(sp_random_getrandbits(r, 0), 0);

	for (i = 0; i < 100; i++) {
		x = sp_random_uniform(NULL, 0, 2.5);
		SP_EXPECT(x >= 0 && x <= 2.5);
	}

	x = sp_random_random(sp_random_new());
	SP_EXPECT(x >= 0 && x < 1);

	sp_vec_push(vec, (void *)("x"));
	sp_vec_push(vec, (void *)("y"));
	sp_vec_push(vec, (void *)("z"));
	sp_random_shuffle_vec(sp_random_new_int(3), vec);
	SP_EXPECT_INT(vec->len, 3);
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
