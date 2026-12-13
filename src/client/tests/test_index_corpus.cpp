/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the checkout indexer: chunking, classification, the curated walk
 * and a whole run into a scratch store, embedded by a fake endpoint.
 */

#include <stdlib.h>
#include <unistd.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_httpd.h>
#include <common/sp_test.h>
#include <client/retrieval/index_corpus.h>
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
 * @brief Chunking, against the reference indexer's output.
 */

static void test_chunks(void)
{
	struct sp_buf *b = sp_buf_new();
	struct sp_strv *ranges = sp_strv_new(), *texts = sp_strv_new();
	sp_val *chunks, *ch;
	int i, j;

	for (i = 0; i < 60; i++) {
		for (j = 0; j < i * 37 % 160; j++)
			sp_buf_add(b, "\xc3\xa9");

		sp_buf_add(b, sp_fmt("x%d\n", i));
	}

	for (j = 0; j < 7000; j++)
		sp_buf_add(b, "L");

	sp_buf_add(b, "\nend");
	chunks = index_corpus_chunk_text(sp_buf_str(b), "f", INDEX_CORPUS_CHUNK_SIZE,
					 INDEX_CORPUS_CHUNK_OVERLAP);
	SPV_LIST_FOREACH(chunks, ch) {
		sp_strv_push(ranges, sp_fmt("(%lld, %lld, %zu)",
					    (long long)spv_get_int(ch, "start_line", 0),
					    (long long)spv_get_int(ch, "end_line", 0),
					    sp_cplen(spv_get_str(ch, "text"))));
		sp_strv_push(texts, spv_get_str(ch, "text"));
	}

	SP_EXPECT_STR(sp_join(", ", ranges),
		      "(1, 20, 1499), (19, 37, 1456), (36, 55, 1489), (53, 60, 619), "
		      "(59, 61, 1500), (59, 61, 1500), (59, 61, 1500), (59, 61, 1500), "
		      "(59, 61, 1177), (62, 62, 3)");
	SP_EXPECT_STR(sp_md5_hex(sp_join("\n", texts)), "faad87857e832d9c20f2a5553206c7f4");
	SP_EXPECT_STR(spv_repr(index_corpus_chunk_text("a\nb", NULL, 3, 2)),
		      "[{'text': 'a', 'start_line': 1, 'end_line': 1}, "
		      "{'text': 'a\\nb', 'start_line': 1, 'end_line': 2}]");

	SP_EXPECT_STR(index_corpus_classify_file("build/meta-linux/x.bb"), "kernel");
	SP_EXPECT_STR(index_corpus_classify_file("build/meta-foo/x.bb"), "product-layer");
	SP_EXPECT_STR(index_corpus_classify_file("linux/target/a.its"), "its-image");
	SP_EXPECT_STR(index_corpus_classify_file("memory/a.md"), "project-knowledge");
	SP_EXPECT_STR(index_corpus_classify_file("x"), "other");
	SP_EXPECT_STR(index_corpus_file_type("a/b.bbappend"), "bitbake-append");
	SP_EXPECT_STR(index_corpus_file_type("a/b.rst"), "unknown");
}

/**
 * @brief Picks where the scratch tree goes.
 *
 * The indexer skips every path holding a "/tmp/" or "/cache/" component,
 * the checkout's own location included, so the tree must not sit under one.
 *
 * @return A directory; NULL for the system's temporary directory.
 */

static const char *scratch_dir(void)
{
	const char *dir = getenv("TEST_TREE_DIR");

	if (dir)
		return dir;

	return sp_fs_is_dir("/dev/shm") ? "/dev/shm" : NULL;
}

/**
 * @brief The curated walk and a whole run into a scratch store.
 */

static void test_run(void)
{
	char *dir = sp_fs_mkdtemp("test_index_corpus.", NULL, scratch_dir());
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
		sp_buf_add(big, sp_fmt("VAR_%zu = \"value number %zu\"\n", i, i));

	put_file(root, "build/meta-bsp/recipes/a.bb", "SRC_URI = \"x\"\n");
	put_file(root, "build/tmp/work/b.bb", "skipped\n");
	put_file(root, "build/conf/local.conf", sp_buf_str(big));
	put_file(root, "build/meta-bsp/COPYING", "licence\n");
	put_file(root, "build/meta-rootfs/recipes-rootfs/buildroot/files/a.patch", "+x\n");
	put_file(root, "build/meta-bsp/b.patch", "+y\n");
	put_file(root, "avz/kernel/main.c", "int main;\n");
	put_file(root, "avz/net/lwip/ip.c", "skipped\n");
	put_file(root, "scripts/tool", "#!/bin/sh\necho hi\n");
	sp_fs_write_bytes(sp_path_join(root, "scripts/blob", NULL), "a\0b", 3);
	put_file(root, "doc/a.rst", "Title\n=====\n");
	put_file(root, "doc/_build/b.rst", "skipped\n");
	put_file(root, "env.sh", "export A=1\n");
	put_file(root, "linux/target/board.its", "/dts-v1/;\n");
	put_file(root, "home_assistant/conf.yaml", "a: 1\n");
	put_file(root, "home_assistant/empty", "   \n");
	SP_EXPECT_INT(sp_fs_symlink("missing", sp_path_join(root, "home_assistant/dangling", NULL)), 0);

	sp_env_set("SPEAR_DB_PATH", db);
	index_corpus_configure(sp_strv_of("--exclude", "x", root, "--include-build", NULL));
	SP_EXPECT_STR(index_corpus_project_root(), root);
	SP_EXPECT_STR(index_corpus_collection_name(),
		      sp_cat("adhoc_", sp_slice(sp_md5_hex(sp_path_realpath(root)), 0, 8), NULL));
	SP_EXPECT(index_corpus_should_index(sp_path_join(root, "avz/kernel/main.c", NULL)));
	SP_EXPECT(!index_corpus_should_index(sp_path_join(root, "avz/net/lwip/ip.c", NULL)));
	SP_EXPECT(!index_corpus_should_index(sp_path_join(root, "doc/tmp/a.rst", NULL)));

	/* A project that itself lives under a tmp directory is still indexed. */

	put_file(dir, "tmp/proj/doc/a.rst", "Title\n=====\n");
	index_corpus_configure(sp_strv_of(sp_path_join(dir, "tmp/proj", NULL), NULL));
	SP_EXPECT(index_corpus_should_index(sp_path_join(dir, "tmp/proj/doc/a.rst", NULL)));
	SP_EXPECT(!index_corpus_should_index(sp_path_join(dir, "tmp/proj/cache/a.rst", NULL)));
	index_corpus_configure(sp_strv_of("--exclude", "x", root, "--include-build", NULL));

	files = index_corpus_collect_files();
	SP_EXPECT(files != NULL);
	for (i = 0; files && i < files->len; i++)
		sp_strv_push(rels, ((struct index_corpus_file *)files->items[i])->relpath);

	sp_strv_sort(rels);
	SP_EXPECT_STR(sp_join(" ", rels),
		      "avz/kernel/main.c build/conf/local.conf build/meta-bsp/recipes/a.bb "
		      "build/meta-rootfs/recipes-rootfs/buildroot/files/a.patch doc/a.rst env.sh "
		      "home_assistant/conf.yaml home_assistant/empty linux/target/board.its "
		      "scripts/tool");

	SP_EXPECT(sp_httpd_start(server) == 0);
	sp_env_set("SPEAR_EMBED_URL", sp_fmt("http://127.0.0.1:%d", sp_httpd_port(server)));
	sp_env_set("SPEAR_EMBED_REMOTE", "");
	sp_env_unset("SPEAR_EMBED_MODEL");
	SP_EXPECT_INT(index_corpus_main(4, SP_ARRAY(char *, { (char*)"spear-corpus index", root, (char*)"--collection",
						      (char*)"corpus_test", NULL })), 0);

	store = vector_store_open(db);
	coll = vector_store_get_collection(store, "corpus_test");
	SP_EXPECT(coll != NULL);
	SP_EXPECT(coll && vector_collection_count(coll) > 10);
	got = vector_collection_get(coll, SP_TEMP(struct vector_store_get_opts, {
		.ids = sp_strv_of(sp_slice(sp_md5_hex("env.sh"), 0, 16), NULL) }));
	SP_EXPECT_STR(spv_as_str(spv_at(spv_get(got, "documents"), 0)),
		      "# File: env.sh\n# Type: shell-script | Category: other\n\nexport A=1\n");
	SP_EXPECT_STR(sp_json_dumps(spv_at(spv_get(got, "metadatas"), 0)),
		      "{\"filepath\": \"env.sh\", \"category\": \"other\", \"filetype\": "
		      "\"shell-script\", \"chunk\": \"full\"}");
	got = vector_collection_get(coll, SP_TEMP(struct vector_store_get_opts, {
		.ids = sp_strv_of(sp_slice(sp_md5_hex("build/conf/local.conf:0"), 0, 16), NULL) }));
	SP_EXPECT(sp_startswith(spv_as_str(spv_at(spv_get(got, "documents"), 0)),
				"# File: build/conf/local.conf (lines 1-"));
	vector_store_close(store);

	SP_EXPECT_INT(index_corpus_main(2, SP_ARRAY(char *, { (char*)"spear-corpus index", (char*)"--help", NULL })), 0);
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
	SP_RUN(test_chunks);
	SP_RUN(test_run);

	return sp_test_report();
}
