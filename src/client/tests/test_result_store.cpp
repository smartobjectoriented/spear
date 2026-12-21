/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the result store: content-addressed references, the sidecar
 * record and the ownership and integrity checks, against the reference output.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/result_store.h>

/**
 * @brief Storing, reading back and refusing.
 */

static void test_put_get(void)
{
	char *dir = sp_fs_mkdtemp("spearka-test-results-", NULL, NULL);
	ResultStore *store = ResultStore::create(dir);
	sp_val *metadata = spv_dict_of("a", spv_list_of(2, spv_int(1), spv_int(2)), NULL);
	ResultReference *ref = store->put((struct sp_bytes){ (const uint8_t *)"hello", 5 }, "t1",
					  metadata);
	const char *reference = "result_af1c7c89bd6359e3e93443fd5cb80451e57edd632375e016021d8b61801900a5";

	SP_EXPECT(ref != NULL);
	SP_EXPECT_STR(ref->reference, reference);
	SP_EXPECT_STR(ref->sha256,
		      "2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824");
	SP_EXPECT_STR(sp_fs_read_text(sp_path_join(store->root, sp_cat(reference, ".json", NULL),
						   NULL)),
		      "{\"byte_count\": 5, \"metadata\": {\"a\": [1, 2]}, \"reference\": "
		      "\"result_af1c7c89bd6359e3e93443fd5cb80451e57edd632375e016021d8b61801900a5\", "
		      "\"schema_version\": 1, \"sha256\": "
		      "\"2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824\", "
		      "\"task_id\": \"t1\"}");
	SP_EXPECT_STR(store->get_text(reference, "t1"), "hello");
	SP_EXPECT(store->get_text(reference, "t2") == NULL);
	SP_EXPECT(sp_err_is(&ResultStoreError));
	sp_err_clear();
	SP_EXPECT(!store->exists("../etc/passwd"));
	SP_EXPECT(store->exists(reference));
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	SP_RUN(test_put_get);

	return sp_test_report();
}
