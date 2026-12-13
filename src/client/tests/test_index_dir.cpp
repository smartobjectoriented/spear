/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the generic directory indexer: arguments, pruning, the file cap
 * and a whole run into a scratch store, embedded by a fake endpoint.
 */

#include <stdlib.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_httpd.h>
#include <common/sp_test.h>
#include <client/retrieval/index_dir.h>
#include <client/retrieval/vector_store.h>

/**
 * @brief Answers like an embedding server serving all-MiniLM-L6-v2 and
 *        BAAI/bge-m3: a text becomes [length, 1].
 *
 * @param ctx   Unused.
 * @param req   Request.
 * @param resp  Response.
 */

static void fake_server(void *ctx, struct sp_httpd_req *req, struct sp_httpd_resp *resp)
{
	size_t len;
	char *raw = const_cast<char*>(sp_streq(req->method, "POST") ? sp_httpd_req_body(req, &len) : "");
	sp_val *body = raw && *raw ? sp_json_loads(raw) : NULL, *data = spv_list(), *t;
	int64_t i = 0;

	sp_err_clear();
	if (sp_streq(req->path, "/v1/models")) {
		sp_httpd_reply(resp, 200, "application/json",
			       "{\"data\": [{\"id\": \"all-MiniLM-L6-v2\"}, {\"id\": \"BAAI/bge-m3\"}]}");

		return;
	}

	SPV_LIST_FOREACH(spv_get(body, "input"), t)
		spv_append(data, spv_dict_of("index", spv_int(i++), "embedding",
					     spv_list_of(2, spv_float((double)strlen(spv_as_str(t))),
							 spv_float(1)),
					     NULL));

	sp_httpd_reply(resp, 200, "application/json", sp_json_dumps(spv_dict_of("data", data, NULL)));
}

/**
 * @brief Writes a file, creating its directory.
 *
 * @param root  Tree.
 * @param rel   Path of the file in the tree.
 * @param text  Content.
 */

static void put_file(const char *root, const char *rel, const char *text)
{
	char *path = sp_path_join(root, rel, NULL);

	sp_fs_makedirs(sp_path_dirname(path), 0777, true);
	sp_fs_write_text(path, text);
}

/**
 * @brief Arguments, exclusions and the truncation report.
 */

static void test_settings(void)
{
	struct index_dir_parse_args_result *r;
	sp_val *payload;

	r = index_dir_parse_args(sp_strv_of("x", "--max-files", "12", "--exclude", "doc/build",
					    "--exclude", "lvgl", "--collection", "c",
					    "--include-build", "--allow-partial", "y", NULL));
	SP_EXPECT(r && sp_streq(r->root, "x") && r->max_files == 12);
	SP_EXPECT(r && sp_streq(sp_join(",", r->excludes), "doc/build,lvgl"));
	SP_EXPECT(r && r->include_build && r->allow_partial && sp_streq(r->collection, "c"));
	SP_EXPECT(index_dir_parse_args(sp_strv_of("--max-files", "z", NULL)) == NULL);
	SP_EXPECT_STR(sp_err_msg(), "invalid literal for int() with base 10: 'z'");
	sp_err_clear();

	sp_env_unset("SPEAR_INDEX_MAX_FILES");
	SP_EXPECT_INT(index_dir_configure(sp_strv_of("/", "--exclude", "lvgl", "--exclude",
						     "./doc/build", "--include-build", NULL)), 0);
	SP_EXPECT_INT(index_dir_max_files(), 60000);
	SP_EXPECT(index_dir_skip_dir("lvgl", "a/lvgl"));
	SP_EXPECT(index_dir_skip_dir("build", "doc/build"));
	SP_EXPECT(!index_dir_skip_dir("build", "build"));
	SP_EXPECT(index_dir_skip_dir("tmp", "build/tmp"));
	SP_EXPECT(index_dir_skip_dir("linux.orig", "linux.orig"));
	SP_EXPECT(index_dir_wanted("imx8_defconfig") && index_dir_wanted("Kconfig"));
	SP_EXPECT(index_dir_wanted("a.dtsi") && !index_dir_wanted("a.o"));
	SP_EXPECT_STR(index_dir_collection_name(), sp_cat("adhoc_", sp_slice(sp_md5_hex("/"), 0, 8),
							  NULL));

	payload = sp_json_loads("{\"files\": [[\"/r/a/x\", \"a/x\"], [\"/r/b/y\", \"b/y\"], "
				"[\"/r/b/z\", \"b/z\"], [\"/r/top\", \"top\"]]}");
	SP_EXPECT_STR(tree_truncated_report(payload),
		      "ERROR: file cap reached (60000) \xe2\x80\x94 REFUSING to build a partial "
		      "index.\n"
		      "  The walk stopped mid-tree, so what it collected is not a sample of the "
		      "corpus,\n"
		      "  it is whichever directories came first. The existing index is left "
		      "untouched.\n"
		      "  Fix it with --exclude DIR (vendored trees usually belong in their own "
		      "corpus),\n"
		      "  raise --max-files N, or accept a partial index on purpose with "
		      "--allow-partial.\n"
		      "  Reached so far, by top-level directory:\n"
		      "         2  b\n"
		      "         1  a\n"
		      "         1  top");
	SP_EXPECT_INT(index_dir_main(2, SP_ARRAY(char *, { (char*)"spear-corpus index-dir", (char*)"-h", NULL })), 0);
}

/**
 * @brief The walk, the file cap and a whole run into a scratch store.
 */

static void test_run(void)
{
	char *dir = sp_fs_mkdtemp("test_index_dir.", NULL, NULL);
	char *root = sp_path_join(dir, "tree", NULL), *db = sp_path_join(dir, "db", NULL);
	struct sp_httpd *server = sp_httpd_new(NULL, fake_server, NULL);
	struct sp_strv *rels = sp_strv_new();
	struct sp_vec *files;
	struct vector_store *store;
	struct vector_collection *coll;
	struct sp_buf *big = sp_buf_new();
	sp_val *got;
	size_t i;

	for (i = 0; i < 200; i++)
		sp_buf_add(big, sp_fmt("int v%zu = %zu;\n", i, i));

	put_file(root, "src/main.c", "int main(void) { return 0; }\n");
	put_file(root, "src/big.c", sp_buf_str(big));
	put_file(root, "src/obj.o", "binary");
	put_file(root, "Makefile", "all:\n");
	put_file(root, "build/out.c", "skipped\n");
	put_file(root, "vendor/lib.c", "skipped by exclusion\n");
	put_file(root, "linux.orig/a.c", "skipped by suffix\n");
	put_file(root, "empty.txt", "\n\n");
	SP_EXPECT_INT(sp_fs_symlink("missing.c", sp_path_join(root, "dangling.c", NULL)), 0);

	sp_env_set("SPEAR_DB_PATH", db);
	SP_EXPECT_INT(index_dir_configure(sp_strv_of(root, "--exclude", "./vendor", NULL)), 0);
	files = index_dir_collect();
	SP_EXPECT(files != NULL);
	for (i = 0; files && i < files->len; i++)
		sp_strv_push(rels, ((struct index_dir_file *)files->items[i])->relpath);

	sp_strv_sort(rels);
	SP_EXPECT_STR(sp_join(" ", rels), "Makefile empty.txt src/big.c src/main.c");

	SP_EXPECT_INT(index_dir_configure(sp_strv_of(root, "--max-files", "2", NULL)), 0);
	SP_EXPECT(index_dir_collect() == NULL && sp_err_is(&TreeTruncated));
	SP_EXPECT_INT(spv_len(spv_get(sp_err_payload(), "files")), 2);
	SP_EXPECT_STR(sp_err_msg(), "file cap reached");
	sp_err_clear();
	SP_EXPECT_INT(index_dir_main(4, SP_ARRAY(char *, { (char*)"spear-corpus index-dir", root, (char*)"--max-files", (char*)"2",
						   NULL })), 2);
	SP_EXPECT_INT(index_dir_configure(sp_strv_of(root, "--max-files", "2", "--allow-partial",
						     NULL)), 0);
	files = index_dir_collect();
	SP_EXPECT(files && files->len == 5);

	SP_EXPECT(sp_httpd_start(server) == 0);
	sp_env_set("SPEAR_EMBED_URL", sp_fmt("http://127.0.0.1:%d", sp_httpd_port(server)));
	sp_env_set("SPEAR_EMBED_REMOTE", "");
	SP_EXPECT_INT(index_dir_main(4, SP_ARRAY(char *, { (char*)"spear-corpus index-dir", root, (char*)"--collection",
						   (char*)"dir_test", NULL })), 0);
	store = vector_store_open(db);
	coll = vector_store_get_collection(store, "dir_test");
	SP_EXPECT(coll && vector_collection_count(coll) > 3);
	got = vector_collection_get(coll, SP_TEMP(struct vector_store_get_opts, {
		.ids = sp_strv_of(sp_slice(sp_md5_hex("Makefile"), 0, 16), NULL) }));
	SP_EXPECT_STR(sp_json_dumps(got),
		      sp_json_dumps(sp_json_loads("{\"ids\": [\"b67911656ef5d18c\"], "
						  "\"embeddings\": null, \"documents\": "
						  "[\"# File: Makefile\\n\\nall:\\n\"], \"uris\": null, "
						  "\"included\": [\"metadatas\", \"documents\"], "
						  "\"data\": null, \"metadatas\": [{\"filepath\": "
						  "\"Makefile\", \"chunk\": \"full\"}]}")));
	got = vector_collection_get(coll, SP_TEMP(struct vector_store_get_opts, {
		.ids = sp_strv_of(sp_slice(sp_md5_hex("src/big.c:1"), 0, 16), NULL) }));
	SP_EXPECT(sp_startswith(spv_as_str(spv_at(spv_get(got, "documents"), 0)),
				"# File: src/big.c (lines "));
	vector_store_close(store);
	sp_httpd_close(server);
	if (!getenv("KEEP"))
		sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs the tests.
 *
 * @param argc  Argument count.
 * @param argv  Arguments.
 * @return 0 when every check passed.
 */

int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);
	SP_RUN(test_settings);
	SP_RUN(test_run);

	return sp_test_report();
}
