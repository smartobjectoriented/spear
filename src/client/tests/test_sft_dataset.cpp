/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Checks of sft_dataset: canonical bytes, structure validation, and a whole
 * dataset compared byte for byte with the reference.
 */

#include <common/sp_test.h>
#include <common/sp_hash.h>
#include <client/training/sft_dataset.h>
#include <client/tests/training_fixture.h>

/**
 * @brief Canonical bytes sort keys, keep non-ASCII text and format numbers as the reference.
 */

static void test_canonical(void)
{
	sp_val *value = sp_json_loads("{\"b\": [1, 2.5, null, true], \"a\": \"\\u00e9\\u2028\\\"\\\\\","
				      " \"c\": {\"z\": -0.0, \"y\": 1e20}}");

	SP_EXPECT_STR(sft_dataset_canonical_bytes(value),
		      "{\"a\":\"\xc3\xa9\xe2\x80\xa8\\\"\\\\\",\"b\":[1,2.5,null,true],"
		      "\"c\":{\"y\":1e+20,\"z\":-0.0}}");
	SP_EXPECT_STR(sft_dataset_hash(value),
		      "81906e8a959d985d18935f22a6f3241302792a76fa4dcdfed14e282a2e95e3e6");
}

/**
 * @brief Gives a conversation whose assistant turn calls f with some arguments.
 *
 * @param arguments  The arguments, as JSON text.
 * @return The two messages.
 */

static sp_val *conversation(const char *arguments)
{
	return spv_list_of(2, spv_dict_of("role", spv_str("user"), "content", spv_str("q"), NULL),
			   spv_dict_of("role", spv_str("assistant"), "content", spv_str(""),
				       "tool_calls", spv_list_of(1, spv_dict_of(
					       "id", spv_str("c1"), "type", spv_str("function"),
					       "function", spv_dict_of(
						       "name", spv_str("f"),
						       "arguments", spv_str(arguments), NULL),
					       NULL)),
				       NULL));
}

/**
 * @brief Arguments are checked against the schema; a list of types is not an error.
 */

static void test_validate_structure(void)
{
	sp_val *tools = sp_json_loads(
		"[{\"type\": \"function\", \"function\": {\"name\": \"f\", \"description\": \"\","
		" \"parameters\": {\"type\": \"object\", \"properties\": {\"p\": {\"type\":"
		" [\"string\", \"null\"]}, \"n\": {\"type\": \"integer\"}}, \"required\": [\"n\"]}}}]");

	SP_EXPECT_INT(sft_dataset_validate_structure(conversation("{\"n\":1}"), tools, 1, false), 0);
	SP_EXPECT_INT(sft_dataset_validate_structure(conversation("{\"n\":\"x\"}"), tools, 1,
						     false), -1);
	SP_EXPECT_STR(sp_err_msg(), "tool argument has wrong type: n");
	sp_err_clear();
	SP_EXPECT_INT(sft_dataset_validate_structure(conversation("{}"), tools, 1, false), -1);
	SP_EXPECT_STR(sp_err_msg(), "tool arguments omit required field: n");
	sp_err_clear();

	/* The reference crashed here on the unhashable list. */

	SP_EXPECT_INT(sft_dataset_validate_structure(conversation("{\"p\":\"s\",\"n\":1}"), tools,
						     1, false), 0);
	sp_err_clear();
}

/**
 * @brief A dataset built from the fixture store is the reference's, byte for byte.
 */

static void test_dataset(void)
{
	char *root = sp_fs_mkdtemp("test-sft-", NULL, NULL);
	TrainingStore *store = training_fixture_store(sp_path_div(root, "store", NULL));
	SftExportConfiguration *config = SftExportConfiguration::create();
	SftDatasetBuilder *builder;
	const char *directory = NULL;

	SP_EXPECT(store != NULL);
	SP_EXPECT_STR(config->profile, "qwen_axolotl");
	builder = SftDatasetBuilder::create(store, config, TrainingRedactionPolicy::create(NULL),
					  NULL);
	SP_EXPECT(builder && builder->materialize(sp_path_div(root, "out", NULL),
							     false, false, &directory));
	SP_EXPECT_STR(directory ? sp_path_name(directory) : NULL, "sft_e2c39c55d09e1f903522");
	SP_EXPECT_STR(sp_sha256_hex(sp_fs_read_text(sp_path_div(directory, "train.jsonl", NULL))),
		      "0169d280d516d2aa6fb723ac82a1c6629ca8368c04a20ae4b563565994f9e033");
	SP_EXPECT_STR(sp_sha256_hex(sp_fs_read_text(sp_path_div(directory, "sample-manifest.jsonl",
								 NULL))),
		      "6d0167d2a9fe32285a6876135c790db1bef53bd68eb573fa03ccc1e4294f62b4");
	SP_EXPECT_STR(sp_fs_read_text(sp_path_div(directory, "test.jsonl", NULL)), "");
	sp_fs_rmtree(root, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_canonical);
	SP_RUN(test_validate_structure);
	SP_RUN(test_dataset);

	return sp_test_report();
}
