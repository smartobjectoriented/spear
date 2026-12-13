/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Tests of the embedding module: configuration resolution, the wire format
 * spoken with the remote worker, and the embedding endpoint, served here by
 * a fake OpenAI-compatible server whose vectors are easy to predict.
 */

#include <math.h>
#include <stdlib.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_httpd.h>
#include <common/sp_test.h>
#include <client/retrieval/embedding.h>

static int requests;
static sp_val *last_inputs;

/**
 * @brief Answers like an embedding server: a text becomes [length, 1, 0].
 *
 * The vectors are listed in reverse order with their "index", and the
 * tokenizer counts one token per byte.
 *
 * @param ctx   Unused.
 * @param req   Request.
 * @param resp  Response.
 */

static void fake_server(void *ctx, struct sp_httpd_req *req, struct sp_httpd_resp *resp)
{
	size_t len;
	char *raw = const_cast<char*>(sp_streq(req->method, "POST") ? sp_httpd_req_body(req, &len) : "");
	sp_val *body = raw && *raw ? sp_json_loads(raw) : NULL, *out, *data, *item;
	size_t i;

	sp_err_clear();
	if (sp_streq(req->path, "/v1/models")) {
		sp_httpd_reply(resp, 200, "application/json",
			       "{\"data\": [{\"id\": \"BAAI/bge-m3\"}, {\"id\": \"all-MiniLM-L6-v2\"},"
			       " {\"id\": \"intfloat/multilingual-e5-large\"}]}");

		return;
	}

	if (sp_streq(req->path, "/tokenize")) {
		const char *text = spv_str_or(spv_get(body, "content"), "");

		out = spv_list();
		for (i = 0; text[i]; i++)
			spv_append(out, spv_int((unsigned char)text[i]));

		sp_httpd_reply(resp, 200, "application/json",
			       sp_json_dumps(spv_dict_of("tokens", out, NULL)));

		return;
	}

	if (sp_streq(req->path, "/detokenize")) {
		struct sp_buf *b = sp_buf_new();

		SPV_LIST_FOREACH(spv_get(body, "tokens"), item)
			sp_buf_addc(b, (char)spv_as_int(item, 0));

		sp_httpd_reply(resp, 200, "application/json",
			       sp_json_dumps(spv_dict_of("content", spv_str(sp_buf_str(b)), NULL)));

		return;
	}

	requests++;
	last_inputs = spv_get(body, "input");
	data = spv_list();
	for (i = spv_len(last_inputs); i-- > 0;) {
		const char *t = spv_as_str(spv_at(last_inputs, (int64_t)i));

		spv_append(data, spv_dict_of("index", spv_int((int64_t)i), "embedding",
					     spv_list_of(3, spv_float((double)strlen(t)), spv_float(1),
							 spv_float(0)),
					     NULL));
	}

	sp_httpd_reply(resp, 200, "application/json",
		       sp_json_dumps(spv_dict_of("data", data, NULL)));
}

/**
 * @brief Configuration resolution and the remote wire format.
 */

static void test_config_and_protocol(void)
{
	struct sp_map *env = sp_map_new();
	struct sp_bytes req;
	struct vector_store_vectors *v;
	const char *ok = "{\"spear_embed_protocol\":1,\"status\":\"ok\",\"count\":2,\"dim\":2,"
			 "\"byte_count\":16}\n";
	uint8_t raw[200];
	float f[4] = { 1, 2, 3, 4.5f };
	struct sp_strv *argv;

	sp_map_set(env, "XDG_CACHE_HOME", (void*)("/x"));
	SP_EXPECT_STR(embedding_hub_cache_dir(env), "/x/huggingface/hub");
	sp_map_set(env, "HF_HOME", (void*)("/h"));
	SP_EXPECT_STR(embedding_hub_cache_dir(env), "/h/hub");
	sp_map_set(env, "HF_HUB_OFFLINE", (void*)("0"));
	SP_EXPECT(!embedding_should_go_offline("BAAI/bge-m3", env));

	sp_env_set("SPEAR_EMBED_MODEL", "BAAI/bge-m3");
	SP_EXPECT_STR(embedding_active_model(), "BAAI/bge-m3");
	sp_env_set("SPEAR_EMBED_MODEL", "nope/model");
	SP_EXPECT_STR(embedding_active_model(), EMBEDDING_DEFAULT);
	sp_env_unset("SPEAR_EMBED_MODEL");

	sp_env_set("SPEAR_EMBED_REMOTE_CMD", "  run \"~/w x/worker.bin\" ");
	argv = embedding_remote_command();
	SP_EXPECT_STR(sp_json_dumps(spv_from_strv(argv)), "[\"run\", \"~/w x/worker.bin\"]");
	sp_env_set("SPEAR_EMBED_REMOTE_CMD", " ");
	SP_EXPECT(embedding_remote_command() == NULL && !sp_err());
	sp_env_set("SPEAR_EMBED_REMOTE", " ");
	SP_EXPECT(embedding_remote_target() == NULL);
	sp_env_set("SPEAR_EMBED_REMOTE", " gpu-host ");
	SP_EXPECT_STR(embedding_remote_target(), "gpu-host");
	sp_env_unset("SPEAR_EMBED_REMOTE");

	req = embedding_protocol_request(sp_strv_of("a", "\xc3\xa9", NULL),
					 embedding_document_semantics("intfloat/multilingual-e5-large",
								      16));
	SP_EXPECT_STR((const char *)req.data,
		      "{\"model\": \"intfloat/multilingual-e5-large\", \"prefix\": \"passage: \", "
		      "\"max_seq_length\": 1024, \"normalize\": true, \"batch_size\": 16, "
		      "\"trust_remote_code\": false, \"spear_embed_protocol\": 1, \"texts\": "
		      "[\"a\", \"\\u00e9\"]}");
	SP_EXPECT(embedding_document_semantics("nope", 1) == NULL && sp_err_is(&KeyError));
	sp_err_clear();

	SP_EXPECT(embedding_protocol_response((const uint8_t *)"nonl", 4, 1, "gpu") == NULL);
	SP_EXPECT_STR(sp_err_msg(), "remote embedding on gpu returned no protocol header — the "
				    "command ran, but it is not a SPEAR embedding worker");
	sp_err_clear();
	SP_EXPECT(embedding_protocol_response((const uint8_t *)"{\"spear_embed_protocol\":2}\n", 27,
					      1, "gpu") == NULL);
	SP_EXPECT_STR(sp_err_msg(), "protocol version mismatch with the worker on gpu: it speaks "
				    "version 2 and this client speaks version 1. Deploy them "
				    "together.");
	sp_err_clear();
	{
		const char *e = "{\"spear_embed_protocol\":1,\"status\":\"error\",\"kind\":\"encoding\","
				"\"error\":\"boom\"}\n";

		SP_EXPECT(embedding_protocol_response((const uint8_t *)e, strlen(e), 1, "gpu") == NULL);
		SP_EXPECT_STR(sp_err_msg(), "remote embedding on gpu failed (encoding): boom");
		sp_err_clear();
	}
	{
		const char *e = "{\"spear_embed_protocol\":1,\"status\":\"ok\",\"count\":1,\"dim\":2,"
				"\"byte_count\":8}\nabc";

		SP_EXPECT(embedding_protocol_response((const uint8_t *)e, strlen(e), 1, "gpu") == NULL);
		SP_EXPECT_STR(sp_err_msg(), "remote embedding on gpu returned 1 vectors of 2 dimensions "
					    "in 3 bytes, for 1 texts — truncated or out of protocol");
		sp_err_clear();
	}
	{
		/* A dimension that does not match the body is refused, not left to crash. */

		const char *e = "{\"spear_embed_protocol\":1,\"status\":\"ok\",\"count\":1,\"dim\":3,"
				"\"byte_count\":8}\nabcdefgh";

		SP_EXPECT(embedding_protocol_response((const uint8_t *)e, strlen(e), 1, "gpu") == NULL);
		SP_EXPECT(sp_err_is(&RemoteEmbeddingError));
		sp_err_clear();
	}

	memcpy(raw, ok, strlen(ok));
	memcpy(raw + strlen(ok), f, sizeof(f));
	v = embedding_protocol_response(raw, strlen(ok) + sizeof(f), 2, "gpu");
	SP_EXPECT(v && v->count == 2 && v->dim == 2 && v->data[3] == 4.5f);
}

/**
 * @brief Vectors from the endpoint: prefixes, truncation, order, normalisation.
 */

static void test_endpoint(void)
{
	struct sp_httpd *server = sp_httpd_new(NULL, fake_server, NULL);
	struct vector_store_vectors *v;
	sp_val *semantics;
	float *q;
	size_t dim = 0;
	char *dir;
	struct vector_store *store;
	struct vector_collection *coll;
	sp_val *r;

	sp_env_unset(EMBEDDING_URL_ENV);
	SP_EXPECT(embedding_endpoint_embed(sp_strv_of("x", NULL),
					   embedding_document_semantics("BAAI/bge-m3", 2),
					   false) == NULL);
	SP_EXPECT(sp_err_is(&EmbeddingEndpointError));
	sp_err_clear();

	SP_EXPECT(sp_httpd_start(server) == 0);
	sp_env_set(EMBEDDING_URL_ENV, sp_fmt("http://127.0.0.1:%d/v1/", sp_httpd_port(server)));
	sp_env_set("SPEAR_EMBED_REMOTE", "");

	semantics = embedding_document_semantics("intfloat/multilingual-e5-large", 2);
	spv_set(semantics, "normalize", spv_bool(false));
	spv_set(semantics, "max_seq_length", spv_int(12));
	v = embedding_endpoint_embed(sp_strv_of("ab", "abcdefghijklmnop", "c", NULL), semantics, false);
	SP_EXPECT(v && v->count == 3 && v->dim == 3);
	SP_EXPECT(v && v->data[0] == 11.0f && v->data[3] == 12.0f && v->data[6] == 10.0f);
	SP_EXPECT_INT(requests, 2);
	SP_EXPECT_STR(spv_as_str(spv_at(last_inputs, 0)), "passage: c");

	SP_EXPECT(!embedding_loaded("BAAI/bge-m3", false));
	q = embedding_embed_query("hello", "intfloat/multilingual-e5-large", &dim);
	SP_EXPECT(q && dim == 3);
	SP_EXPECT_STR(spv_as_str(spv_at(last_inputs, 0)), "query: hello");
	SP_EXPECT(q && fabsf(q[0] * q[0] + q[1] * q[1] - 1.0f) < 1e-5f);
	SP_EXPECT(embedding_loaded("intfloat/multilingual-e5-large", false));
	SP_EXPECT(embedding_embed_query("hello", EMBEDDING_DEFAULT, &dim) == NULL && !sp_err());
	SP_EXPECT(embedding_embed_query("hello", EMBEDDING_DEFAULT_ALIAS, &dim) == NULL && !sp_err());
	SP_EXPECT(embedding_model_find(EMBEDDING_DEFAULT_ALIAS) == embedding_model_find(EMBEDDING_DEFAULT));
	sp_env_set("SPEAR_EMBED_MODEL", EMBEDDING_DEFAULT_ALIAS);
	SP_EXPECT_STR(embedding_active_model(), EMBEDDING_DEFAULT);
	sp_env_unset("SPEAR_EMBED_MODEL");

	/* A model the endpoint does not serve. */

	semantics = embedding_document_semantics("BAAI/bge-m3", 2);
	spv_set_str(semantics, "model", "acme/unserved");
	SP_EXPECT(embedding_endpoint_embed(sp_strv_of("x", NULL), semantics, false) == NULL);
	SP_EXPECT(sp_err_is(&EmbeddingEndpointError));
	sp_err_clear();

	dir = sp_fs_mkdtemp("test_embedding.", NULL, NULL);
	store = vector_store_open(sp_path_join(dir, "store", NULL));
	coll = embedding_staged_collection(store, "corpus", "BAAI/bge-m3");
	v = embedding_embed_documents(sp_strv_of("aa", "aaaaaaaa", NULL), "BAAI/bge-m3", 16, false);
	SP_EXPECT(v && v->count == 2);
	SP_EXPECT_INT(vector_collection_add(coll, sp_strv_of("short", "long", NULL),
					    sp_strv_of("aa", "aaaaaaaa", NULL), NULL, v->data, v->dim),
		      0);
	coll = embedding_commit_staged(store, "corpus");
	SP_EXPECT_STR(vector_collection_name(coll), "corpus");
	SP_EXPECT_STR(embedding_collection_model(coll), "BAAI/bge-m3");
	q = embedding_embed_query("aaaaaaa", embedding_collection_model(coll), &dim);
	r = vector_collection_query(coll, SP_TEMP(struct vector_store_query_opts, {
		.query_embeddings = q, .n_queries = 1, .dim = dim, .n_results = 1 }));
	SP_EXPECT_STR(sp_json_dumps(spv_get(r, "ids")), "[[\"long\"]]");

	coll = vector_store_create_collection(store, "plain", NULL);
	SP_EXPECT_INT(vector_collection_add(coll, sp_strv_of("p", NULL), sp_strv_of("text", NULL),
					    NULL, NULL, 0), 0);
	SP_EXPECT_STR(spv_as_str(spv_at(last_inputs, 0)), "text");
	vector_store_close(store);
	sp_fs_rmtree(dir, true);
	sp_httpd_close(server);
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
	SP_RUN(test_config_and_protocol);
	SP_RUN(test_endpoint);

	return sp_test_report();
}
