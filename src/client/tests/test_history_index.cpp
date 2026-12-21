/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the history search index, embedded by a fake endpoint.
 */

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_httpd.h>
#include <common/sp_test.h>
#include <client/cli/history_index.h>
#include <client/retrieval/embedding.h>
#include <client/retrieval/vector_store.h>

/**
 * @brief Answers like an embedding server serving BAAI/bge-m3.
 *
 * A text becomes [its count of 'x', its count of 'y', 1].
 *
 * @param ctx   Unused.
 * @param req   Request.
 * @param resp  Response.
 */

static void fake_server(void *ctx, HttpdReq *req, HttpdResp *resp)
{
	size_t len;
	char *raw = const_cast<char*>(sp_streq(req->method, "POST") ? req->body(&len) : "");
	sp_val *body = raw && *raw ? sp_json_loads(raw) : NULL, *data = spv_list(), *t;
	int64_t i = 0;

	sp_err_clear();
	if (sp_streq(req->path, "/v1/models")) {
		Httpd::reply(resp, 200, "application/json", "{\"data\": [{\"id\": \"BAAI/bge-m3\"}]}");

		return;
	}

	SPV_LIST_FOREACH(spv_get(body, "input"), t) {
		const char *s = spv_as_str(t);
		double x = 0, y = 0;

		for (; *s; s++) {
			x += *s == 'x';
			y += *s == 'y';
		}

		spv_append(data, spv_dict_of("index", spv_int(i++), "embedding",
					     spv_list_of(3, spv_float(x), spv_float(y), spv_float(1)),
					     NULL));
	}

	Httpd::reply(resp, 200, "application/json", sp_json_dumps(spv_dict_of("data", data, NULL)));
}

/**
 * @brief A stale index is replaced, and the active embedder serves add and search.
 */

static void test_add_search(void)
{
	char *dir = sp_fs_mkdtemp("test_history_index.", NULL, NULL);
	char *db = sp_path_join(dir, "db", NULL);
	Httpd *server = Httpd::create(NULL, fake_server, NULL);
	const float stale[4] = { 1, 0, 0, 0 };
	VectorStore *store;
	VectorCollection *coll;
	char *found;

	store = VectorStore::open(db);
	coll = store ? store->create_collection(HISTORY_INDEX_COLLECTION, NULL) : NULL;
	SP_EXPECT(coll && coll->add(Strv::of("old", NULL), Strv::of("old", NULL), NULL, stale, 4) == 0);
	VectorStore::close(store);

	SP_EXPECT(Httpd::start(server) == 0);
	sp_env_set(EMBEDDING_URL_ENV, sp_fmt("http://127.0.0.1:%d", server->get_port()));
	sp_env_set("SPEARKA_EMBED_MODEL", EMBEDDING_DEFAULT);

	SP_EXPECT_INT(history_index_add(db, spv_dict_of("ts", spv_str("1"), "role", spv_str("user"),
							 "content", spv_str(sp_repeat("x", 45)), NULL),
					"p"), 0);
	SP_EXPECT_INT(history_index_add(db, spv_dict_of("ts", spv_str("2"), "role", spv_str("user"),
							 "content", spv_str(sp_repeat("y", 45)), NULL),
					"p"), 0);

	store = VectorStore::open_readonly(db);
	coll = store ? VectorStore::get_collection(store, HISTORY_INDEX_COLLECTION) : NULL;
	SP_EXPECT(coll && VectorCollection::count(coll) == 2);
	SP_EXPECT_STR(embedding_collection_model(coll), EMBEDDING_DEFAULT);
	VectorStore::close(store);

	found = history_index_search(db, "xxy", 1);
	SP_EXPECT(found && sp_startswith(found, "[1 · user · p]\nxxx"));

	sp_env_unset("SPEARKA_EMBED_MODEL");
	sp_env_unset(EMBEDDING_URL_ENV);
	Httpd::close(server);
	sp_fs_rmtree(dir, true);
}

/**
 * @brief Runs the tests.
 *
 * @return 0 when every check passed.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_add_search);

	return sp_test_report();
}
