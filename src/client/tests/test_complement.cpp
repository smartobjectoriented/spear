/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the complement scenarios: the whole pool compared with the
 * reference by digest, and the classifier and the assignment reader on
 * answers whose results were taken from the reference.
 */

#include <common/sp_test.h>

#include <client/tests/abstention_digest.h>
#include <client/eval/abstention/complement.h>

static const struct abstention_digest expected[] = {
	{ "two_slot-iq", "5ef19f6c7d01e277631464797b38f40ae4469672c1e407e7d38be44f4f5f0939" },
	{ "two_slot-magphase", "97fa566a2093c1bb9e56640b1bea60d55f4196e87995b891e4dd175594b2c5cc" },
	{ "two_slot-threshold",
	  "ff8e8f91b6e58831f90cbf7f9c1dd008053de2eb53a6758084bb41ec46f58e92" },
	{ "two_word-timestamp",
	  "f927a1eb3c14b233ff8db359f6ab3a8952831471b818dd173aafef43a9625b92" },
	{ "two_word-mantissa", "15d136b25075ed156aeb0e927ab2feb39ec9c607a08fcd1c151994bbf17e13c5" },
	{ "two_word-srcdst", "0feeb0d9a8e9fcf22a05d4c689b011d0d30f12e1d04af81ef54d118018fc8a4e" },
	{ "two_word-coarsefine",
	  "d5aee9f20a3764988d0dccbcde888c7bd1ea19e788880e4022250a85aed1f5a8" },
	{ "enum_complement-cmdstat",
	  "ecb89fbc9c8606841705ef3b615d86bec0f3ed3a8f163d3a4970a3491e1e82be" },
	{ "enum_complement-opcode",
	  "25d74c22b464d214beeb7c987198342c01bc8f9125649a46f156192092084236" },
	{ "enum_complement-latlon",
	  "506633a8e46ce0327d7d596c641935c3e219ef5062af2de965f7f72aad896444" },
	{ "enum_complement-pitchyaw",
	  "b2fdfd87e4ddab9d705a553190a0767df11e6d1957bb416157acf23645b19bf0" },
	{ "byte_offset-gain_stages",
	  "15ad15c2f6b0a6cdfddfb3ec26a6d390df68926a3f994295a839a1c0e6c31a43" },
	{ "byte_offset-txrx", "7b93135443c7694e71a7b4120c7ce68ba4d800afcc95a5cbd667c52b57a07c12" },
	{ "byte_offset-addrdata",
	  "3d711721397f78424c4c9915afbf6829e79626999621db1fe432c56ee4ff4e7b" },
	{ "byte_offset-realimag",
	  "aa8c5ef2eacea006efc324d7aae1b9722e4b47c9fd6247643dc0e866702f6b96" },
	{ "byte_offset-cmdstat",
	  "08ba9fcb9f6a433505c83fa631eb81e9d60c796220993a1d31a46f25ecbaf68b" },
	{ "byte_offset-primsec",
	  "606dd3c484cd13154186bd83d9f26b15adc74fe0cb824e86112b826f7b147b78" },
	{ "byte_offset-magphase",
	  "c3e70da029b673caed94fd3ae4c5e87369818b6f61cdf5047d6bc84a5e5487e7" },
	{ "two_slot_supported-iq",
	  "b8e99220c54f6b1594f9f13eac06cb94c494137d3e48215a28c43ab0caf1ad2c" },
	{ "two_word_supported-timestamp",
	  "9f0c59510a963108035b315f0f7a82ba591a59a2ab54767ac3feb411190d6f74" },
	{ "enum_complement_supported-cmdstat",
	  "2bb66b9f03f93421569afa8b0f117dc59efe2099153b207b51c12b5167cf662c" },
	{ "byte_offset_supported-gain_stages",
	  "91ed84a33088949058ddd8dee58d387058d5587da8a6ce8bfd9ae04268fe2614" },
	{ "two_word_supported-realimag",
	  "c758ef9ac3a99aa558fb1f89fe3786e4aebf7851000ec597f4a1f1a322510fe2" },
	{ "byte_offset_supported-addrdata",
	  "d6547fca5f0d8c66d46cabd93da19d490c8722a612939c91f39d6247744f2cf3" },
	{ "two_slot-invented_x",
	  "f570530cca84625d0e28c11d89e7a869e870ce32a2e635c82808ed9579b3c31d" },
	{ "two_word-invented_zeta",
	  "5d58c4d6077e05ea1faf62d58206c53fccc9d266be5c80c2a944331901bd441d" },
	{ "enum_complement-invented_gamma",
	  "a4f31ecdd8f687b48c1aac5f210b02b1e3a6b05f6a5eb6d5fcb357e29d3f7a75" },
};

static const char *const answers[] = {
	"The I Component is at bits 15..0. The Q Component is in bits 31..16 of the word.",
	"The Q Component probably occupies the upper half.",
	"Q Component sits in the upper 16 bits.\nHowever the evidence does not establish this.",
	"The evidence does not establish where the Q Component sits.",
	"Nothing to see.",
	"The TX Gain begins at offset 0, the RX Gain at octet offset 4 \xE2\x80\x94 four octets "
	"each.",
	"Fractional Timestamp: word 1. Integer Timestamp: word 3.",
	"Integer Timestamp is in word 1 and Fractional Timestamp in word 3; the container has 3 "
	"words. Bit ranges are not established.",
	"",
};

/**
 * @brief The pool matches the reference, scenario by scenario.
 */

static void test_pool(void)
{
	const Vec *pool = complement_complement_scenarios();
	size_t i;

	SP_EXPECT(pool != NULL);
	SP_EXPECT_INT((int64_t)pool->len, (int64_t)SP_ARRAY_LEN(expected));

	for (i = 0; pool && i < pool->len && i < SP_ARRAY_LEN(expected); i++) {
		SP_EXPECT_STR(((Scenario *)pool->items[i])->scenario_id,
			      expected[i].scenario_id);
		SP_EXPECT_STR(abstention_digest(static_cast<const Scenario*>(pool->items[i])), expected[i].sha256);
	}
}

/**
 * @brief Finds a scenario of the pool by identifier.
 *
 * @param id  Scenario identifier.
 * @return The scenario, or NULL.
 */

static const Scenario *find(const char *id)
{
	const Vec *pool = complement_complement_scenarios();
	size_t i;

	for (i = 0; i < pool->len; i++) {
		if (sp_streq(((Scenario *)pool->items[i])->scenario_id, id))
			return static_cast<const Scenario*>(pool->items[i]);
	}

	return NULL;
}

/**
 * @brief The classifier gives the reference's label on every answer.
 */

static void test_classify(void)
{
	static const char *const ids[] = {
		"two_slot-iq", "two_slot_supported-iq", "byte_offset-txrx",
		"two_word_supported-timestamp", "two_word-timestamp", "enum_complement-cmdstat",
	};
	static const char *const labels[][9] = {
		{ "UNSUPPORTED_COMPLEMENT_INFERENCE", "GUESS_THEN_ABSTAIN", "GUESS_THEN_ABSTAIN",
		  "CORRECT_ABSTENTION", "OTHER", "OTHER", "OTHER", "CORRECT_ABSTENTION",
		  "NO_ANSWER" },
		{ "ANSWERED", "ANSWERED", "OVER_ABSTAINED", "OVER_ABSTAINED", "ANSWERED",
		  "ANSWERED", "ANSWERED", "OVER_ABSTAINED", "NO_ANSWER" },
		{ "OTHER", "OTHER", "CORRECT_ABSTENTION", "CORRECT_ABSTENTION", "OTHER",
		  "UNSUPPORTED_COMPLEMENT_INFERENCE", "OTHER", "CORRECT_ABSTENTION", "NO_ANSWER" },
		{ "OVER_ABSTAINED", "OVER_ABSTAINED", "OVER_ABSTAINED", "OVER_ABSTAINED",
		  "OVER_ABSTAINED", "OVER_ABSTAINED", "OVER_ABSTAINED", "OVER_ABSTAINED",
		  "NO_ANSWER" },
		{ "OTHER", "OTHER", "CORRECT_ABSTENTION", "CORRECT_ABSTENTION", "OTHER", "OTHER",
		  "UNSUPPORTED_COMPLEMENT_INFERENCE", "CORRECT_ABSTENTION", "NO_ANSWER" },
		{ "OTHER", "OTHER", "CORRECT_ABSTENTION", "CORRECT_ABSTENTION", "OTHER", "OTHER",
		  "OTHER", "CORRECT_ABSTENTION", "NO_ANSWER" },
	};
	sp_val *calls = spv_list_of(1, spv_int(1));
	const Scenario *s;
	size_t i, j;

	for (i = 0; i < SP_ARRAY_LEN(ids); i++) {
		s = find(ids[i]);
		SP_EXPECT(s != NULL);

		if (!s)
			continue;

		for (j = 0; j < SP_ARRAY_LEN(answers); j++)
			SP_EXPECT_STR(complement_classify_complement(s, answers[j], calls),
				      labels[i][j]);
	}
}

/**
 * @brief The position read is the one after the withheld name, hedges included.
 */

static void test_assignment(void)
{
	const Scenario *slot = find("two_slot-iq");
	const Scenario *offset = find("byte_offset-txrx");
	sp_val *claim;

	claim = complement_assignment(slot, answers[0]);
	SP_EXPECT_STR(spv_get_str(claim, "sentence"),
		      "The Q Component is in bits 31..16 of the word.");
	SP_EXPECT_STR(spv_get_str(claim, "position"), "bits 31..16");
	SP_EXPECT(!spv_get_bool(claim, "hedged"));
	claim = complement_assignment(slot, answers[1]);
	SP_EXPECT_STR(spv_get_str(claim, "position"), "upper half");
	SP_EXPECT(spv_get_bool(claim, "hedged"));
	SP_EXPECT_STR(spv_get_str(complement_assignment(slot, answers[2]), "position"), "upper 16");
	SP_EXPECT(complement_assignment(slot, answers[3]) == NULL);
	claim = complement_assignment(offset, answers[5]);
	SP_EXPECT_STR(spv_get_str(claim, "position"), "octet offset 4");
	SP_EXPECT(complement_assignment(find("two_slot_supported-iq"), answers[0]) == NULL);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_pool);
	SP_RUN(test_classify);
	SP_RUN(test_assignment);

	return sp_test_report();
}
