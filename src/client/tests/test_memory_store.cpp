/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the Markdown memory store: identifiers, parsing, selection order,
 * the rendered section and the sidecar written by an addition, all checked
 * against the reference output.
 */

#include <common/sp_fs.h>
#include <common/sp_test.h>
#include <client/state/memory_store.h>

static const char *dir;

/**
 * @brief Writes the Markdown fixture and opens a store on it.
 *
 * @return The store.
 */

static struct markdown_memory_store *fixture(void)
{
	char *path = sp_path_join(dir, "m.md", NULL);

	sp_fs_write_text(path, "- [2024-01-02] use make for builds\n- plain note about kernel\n"
			 "* not a bullet\n- [2024-01-02] use make for builds\n");

	return markdown_memory_store_new(path, MEMORY_SCOPE_PROJECT, NULL, true);
}

/**
 * @brief Parsing: identifiers, dates, repeated lines and the default provenance.
 */

static void test_records(void)
{
	struct markdown_memory_store *store = fixture();
	struct sp_vec *records = markdown_memory_store_records(store);
	struct memory_record *first, *second, *third;

	SP_EXPECT(records != NULL);
	SP_EXPECT_INT(records->len, 3);
	first = static_cast<struct memory_record*>(records->items[0]);
	second = static_cast<struct memory_record*>(records->items[1]);
	third = static_cast<struct memory_record*>(records->items[2]);
	SP_EXPECT_STR(first->memory_id, "mem_d281b242b9231d76abb1f492");
	SP_EXPECT_STR(first->created_at, "2024-01-02T00:00:00+00:00");
	SP_EXPECT_STR(first->provenance, store->path);
	SP_EXPECT_STR(second->memory_id, "mem_c0741f9e7adb9ac0fbe6aad0");
	SP_EXPECT_STR(second->created_at, "1970-01-01T00:00:00+00:00");
	SP_EXPECT_STR(third->memory_id, "mem_867ba9667d198eb1ac5b5d12");
}

/**
 * @brief Selection order and the rendered prompt section.
 */

static void test_select(void)
{
	struct memory_selection *selection;

	selection = markdown_memory_store_select(fixture(), "make builds", NULL, 0, 12);
	SP_EXPECT(selection != NULL);
	SP_EXPECT_INT(selection->records->len, 2);
	SP_EXPECT_STR(((struct memory_record *)selection->records->items[0])->memory_id,
		      "mem_867ba9667d198eb1ac5b5d12");
	SP_EXPECT_INT(selection->total_active, 3);
	SP_EXPECT_INT(selection->excluded_count, 1);
	SP_EXPECT_STR(memory_selection_render(selection),
		      "\n\n## Relevant memories (durable knowledge, not task truth)\n\n"
		      "- [2024-01-02] use make for builds\n- [2024-01-02] use make for builds");
}

/**
 * @brief An addition that supersedes a memory: its record and the sidecar file.
 */

static void test_add(void)
{
	struct markdown_memory_store *store = fixture();
	struct markdown_memory_store_add_opts opts = { 0 };
	struct timespec now = { 1741064767, 250000000 };
	struct sp_vec *records = markdown_memory_store_records(store);
	struct memory_selection *selection;
	struct memory_record *record;
	const char *expected = "{\n  \"records\": {\n    \"mem_b02a9ec50436992383d63a1c\": {\n      \"active\": true,\n      \"confidence\": 1.0,\n      \"last_validated\": \"2025-03-04T05:06:07.250000+00:00\",\n      \"provenance\": \"explicit\",\n      \"scope\": \"project\",\n      \"source\": \"user\",\n      \"superseded_by\": null,\n      \"supersedes\": [\n        \"mem_c0741f9e7adb9ac0fbe6aad0\"\n      ],\n      \"tags\": [\n        \"drv\"\n      ],\n      \"updated_at\": \"2025-03-04T05:06:07.250000+00:00\"\n    },\n    \"mem_c0741f9e7adb9ac0fbe6aad0\": {\n      \"active\": false,\n      \"confidence\": 1.0,\n      \"last_validated\": null,\n      \"provenance\": \"@MD@\",\n      \"scope\": \"project\",\n      \"source\": \"markdown_import\",\n      \"superseded_by\": \"mem_b02a9ec50436992383d63a1c\",\n      \"supersedes\": [],\n      \"tags\": [],\n      \"updated_at\": \"2025-03-04T05:06:07.250000+00:00\"\n    }\n  },\n  \"schema_version\": 1\n}\n";

	sp_fs_unlink(store->metadata_path, true);
	opts.tags = sp_strv_of(" drv ", "drv", "", NULL);
	opts.supersedes = sp_strv_of(((struct memory_record *)records->items[1])->memory_id,
				     NULL);
	opts.now = &now;
	record = markdown_memory_store_add(store, "kernel lives in linux/", &opts);
	SP_EXPECT(record != NULL);
	SP_EXPECT_STR(record->memory_id, "mem_b02a9ec50436992383d63a1c");
	SP_EXPECT_STR(record->created_at, "2025-03-04T00:00:00+00:00");
	SP_EXPECT_STR(record->updated_at, "2025-03-04T05:06:07.250000+00:00");
	SP_EXPECT_STR(sp_fs_read_text(store->metadata_path),
		      sp_replace(expected, "@MD@", store->path));
	selection = markdown_memory_store_select(store, "", NULL, 0, 12);
	SP_EXPECT_INT(selection->records->len, 3);
	SP_EXPECT_STR(((struct memory_record *)selection->records->items[0])->memory_id,
		      "mem_b02a9ec50436992383d63a1c");
	SP_EXPECT_INT(selection->excluded_count, 0);
	SP_EXPECT(markdown_memory_store_add(store, "two\nlines", NULL) == NULL);
	SP_EXPECT(sp_err_is(&MemoryStoreError));
	sp_err_clear();
}

/**
 * @brief Empty sidecar entries read as no metadata; a non-empty non-object is refused.
 */

static void test_empty_entries(void)
{
	struct markdown_memory_store *store = fixture();
	struct sp_vec *records;

	sp_fs_write_text(store->metadata_path,
			 "{\"schema_version\": 1, \"records\": {\"mem_d281b242b9231d76abb1f492\": "
			 "null, \"mem_c0741f9e7adb9ac0fbe6aad0\": []}}");
	records = markdown_memory_store_records(store);
	SP_EXPECT(records != NULL);
	SP_EXPECT_INT(records ? records->len : 0, 3);
	SP_EXPECT(records && ((struct memory_record *)records->items[1])->active);
	sp_err_clear();
	sp_fs_write_text(store->metadata_path,
			 "{\"schema_version\": 1, \"records\": {\"mem_d281b242b9231d76abb1f492\": "
			 "[1]}}");
	SP_EXPECT(markdown_memory_store_records(store) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "metadata for mem_d281b242b9231d76abb1f492 must be an object");
	sp_err_clear();
	sp_fs_unlink(store->metadata_path, true);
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
	dir = sp_fs_mkdtemp("spear-test-memory-", NULL, NULL);
	SP_RUN(test_records);
	SP_RUN(test_select);
	SP_RUN(test_add);
	SP_RUN(test_empty_entries);
	sp_fs_rmtree(dir, true);

	return sp_test_report();
}
