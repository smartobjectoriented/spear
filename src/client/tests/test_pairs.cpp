/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the synthetic preference items: the whole list compared with the
 * reference by digest, and registration after the built-in items.
 */

#include <common/sp_test.h>
#include <common/sp_hash.h>

#include <client/eval/abstention/pairs.h>

/**
 * @brief The built-in items match the reference, evidence included.
 */

static void test_pairs(void)
{
	const sp_val *pairs = pairs_pairs();

	SP_EXPECT_INT((int64_t)spv_len(pairs), 36);
	SP_EXPECT_STR(sp_sha256_hex(sp_json_dumps_ex(spv_at(pairs, 0), SP_JSON_SORT_KEYS, -1)),
		      "edf8d5908d98793497c43bcab32acdc702a2c53f2181e0bddf3dfbdd85f3a7a3");
	SP_EXPECT_STR(sp_sha256_hex(sp_json_dumps_ex(pairs, SP_JSON_SORT_KEYS, -1)),
		      "046ac6a4b5e9d700a0de6d31d6d4fe6b1b7a230c6644b3d9df3bcc1d6d3bd9ea");
}

/**
 * @brief An item registered later is not one of the built-in items.
 */

static void test_registration(void)
{
	sp_val *step = pairs_e("standard.search", spv_dict(), spv_dict());

	SP_EXPECT_STR(sp_json_dumps(step), "{\"tool\": \"standard.search\", \"args\": {}, "
					   "\"result\": {}}");
	pairs_item("late", PAIRS_SUPPORTED, "q", spv_list(), "a", NULL, NULL);
	SP_EXPECT_INT((int64_t)spv_len(pairs_pairs()), 36);
	SP_EXPECT_STR(spv_get_str(spv_at(pairs_pairs(), -1), "pair_id"), "syn-sup-11");
	SP_EXPECT_STR(spv_get_str(spv_at(pairs_pairs(), 0), "note"), "");
	SP_EXPECT(spv_get(spv_at(pairs_pairs(), 0), "rejected") == NULL);
}

/**
 * @brief Runs every test.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_pairs);
	SP_RUN(test_registration);

	return sp_test_report();
}
