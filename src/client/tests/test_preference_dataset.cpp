/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Checks of preference_dataset: context fingerprints, a whole dataset
 * compared byte for byte with the reference, and the context index.
 */

#include <common/sp_test.h>
#include <common/sp_hash.h>
#include <client/training/preference_dataset.h>
#include <client/tests/training_fixture.h>

/**
 * @brief The fingerprint of a decision context is the reference's.
 */

static void test_fingerprint(void)
{
	sp_val *prompt = spv_list_of(1, spv_dict_of("role", spv_str("user"),
						    "content", spv_str("hi"), NULL));

	SP_EXPECT_STR(decision_context_fingerprint_compute(prompt, spv_list(), "main",
							   "primary_agent"),
		      "context_f114a0bc061e8c58c19532eacfd7c0adb20f0acafa77ddd49ffdb164bf2548aa");
}

/**
 * @brief The approved and rejected answers to one question make the one pair.
 */

static void test_dataset(void)
{
	char *root = sp_fs_mkdtemp("test-preference-", NULL, NULL);
	struct training_store *store = training_fixture_store(sp_path_div(root, "store", NULL));
	struct preference_dataset_builder *builder;
	struct preference_build_result *result;
	struct decision_context_index *index;
	const char *directory = NULL;
	sp_val *loaded;

	SP_EXPECT(store != NULL);
	builder = preference_dataset_builder_new(store, NULL, training_redaction_policy_new(NULL),
						 NULL);
	SP_EXPECT(builder != NULL);
	result = preference_dataset_builder_materialize(builder, sp_path_div(root, "out", NULL),
							false, false, &directory);
	SP_EXPECT(result != NULL);
	SP_EXPECT_INT(result ? result->paired->len : 0, 1);
	SP_EXPECT_STR(directory ? sp_path_name(directory) : NULL,
		      "preference_b94a942757284698b81b");
	SP_EXPECT_STR(sp_sha256_hex(sp_fs_read_text(sp_path_div(directory, "train.jsonl", NULL))),
		      "d940de7541f7da79c723c7994e5d37a9ce81f55dbf41915958d0b2d7d0cbea00");
	SP_EXPECT_STR(sp_sha256_hex(sp_fs_read_text(sp_path_div(directory, "sample-manifest.jsonl",
								 NULL))),
		      "fbfe0b79254605a469436e87937581985cfc52da6301d7bbc057f7c180a15a94");
	SP_EXPECT_STR(sp_sha256_hex(sp_fs_read_text(sp_path_div(directory, "quality-report.md",
								 NULL))),
		      "72cb73d814b306fce3cb0a31fffa84b98088c7e2d27acdfa5fe126c856d33842");

	/* The index loads back, its checksum verified. */

	SP_EXPECT_INT(preference_dataset_builder_rebuild_index(builder), 0);
	index = decision_context_index_new(store->root);
	loaded = decision_context_index_load(index);
	SP_EXPECT(loaded && spv_len(spv_get(loaded, "contexts")) > 0);
	sp_fs_rmtree(root, true);
}

/**
 * @brief An unknown profile is refused.
 */

static void test_configuration(void)
{
	struct preference_configuration *config = preference_configuration_new();

	config->profile = "listwise";
	SP_EXPECT_INT(preference_configuration_validate(config), -1);
	SP_EXPECT_STR(sp_err_msg(), "unsupported preference profile: listwise");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_fingerprint);
	SP_RUN(test_dataset);
	SP_RUN(test_configuration);

	return sp_test_report();
}
