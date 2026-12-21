/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Tests of the embedding wire protocol and of the worker that serves it,
 * the worker talking to a fake embedding endpoint.
 */

#include <stdlib.h>

#include <common/sp.h>
#include <common/sp_fs.h>
#include <common/sp_httpd.h>
#include <common/sp_test.h>
#include <common/sp_embed_protocol.h>
#include <server/embed/worker.h>

/**
 * @brief Answers like an embedding server: a text becomes [length, 0].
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

	sp_err_clear();
	if (sp_streq(req->path, "/v1/models")) {
		Httpd::reply(resp, 200, "application/json", "{\"data\": [{\"id\": \"m\"}]}");

		return;
	}

	if (!sp_streq(req->path, "/v1/embeddings")) {
		Httpd::reply(resp, 404, "text/plain", "no");

		return;
	}

	SPV_LIST_FOREACH(spv_get(body, "input"), t)
		spv_append(data, spv_dict_of("embedding",
					     spv_list_of(2, spv_float((double)strlen(spv_as_str(t))),
							 spv_float(0)),
					     NULL));

	Httpd::reply(resp, 200, "application/json", sp_json_dumps(spv_dict_of("data", data, NULL)));
}

/**
 * @brief Checks the message decoding a request gives.
 *
 * @param raw   Request.
 * @param want  Expected ProtocolError message.
 */

static void expect_refused(const char *raw, const char *want)
{
	SP_EXPECT(EmbedProtocol::decode_request((const uint8_t *)raw, strlen(raw)) == NULL);
	SP_EXPECT(sp_err_is(&ProtocolError));
	SP_EXPECT_STR(sp_err_msg(), want);
	sp_err_clear();
}

/**
 * @brief Request validation, with the messages of the reference worker.
 */

static void test_requests(void)
{
	const char *good = "{\"spearka_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"a\"],\"prefix\":"
			   "\"\",\"normalize\":true,\"trust_remote_code\":false,\"batch_size\":2,";

	expect_refused("[1]", "request must be a JSON object, got list");
	expect_refused("{", "request is not JSON: Expecting property name enclosed in double quotes: "
			    "line 1 column 2 (char 1)");
	expect_refused("{}", "request carries no spearka_embed_protocol; this worker speaks version 1");
	expect_refused("{\"spearka_embed_protocol\":1.0}", "request is missing 'model'");
	expect_refused("{\"spearka_embed_protocol\":\"1\"}",
		       "protocol version mismatch: the request is version '1' and this worker speaks "
		       "version 1. Deploy the worker and the client together.");
	expect_refused("{\"spearka_embed_protocol\":true,\"model\":\" \"}",
		       "'model' is a non-empty string");
	expect_refused("{\"spearka_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"a\",2]}",
		       "texts[1] must be a string, got int");
	expect_refused("{\"spearka_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"a\"],\"prefix\":\"\","
		       "\"normalize\":1}", "'normalize' must be a boolean, got int");
	expect_refused(sp_cat(good, "\"max_seq_length\":1.5}", NULL),
		       "'max_seq_length' must be a positive integer or null, got float");
	expect_refused("{\"spearka_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"a\"],\"prefix\":\"\","
		       "\"normalize\":true,\"trust_remote_code\":false,\"batch_size\":true}",
		       "'batch_size' must be a positive integer, got bool");
	expect_refused("{\"spearka_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"a\"],\"prefix\":\"\","
		       "\"normalize\":true,\"trust_remote_code\":false,\"batch_size\":2}",
		       "request is missing 'max_seq_length'");
	expect_refused("\xff", "request is not JSON: 'utf-8' codec can't decode byte 0xff in "
			       "position 0: invalid start byte");
	SP_EXPECT(EmbedProtocol::decode_request((const uint8_t *)sp_cat(good, "\"max_seq_length\":null}",
								  NULL),
					  strlen(good) + 22) != NULL);

	/* A client of 0.6 states its version under the former key. */

	good = "{\"spear_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"a\"],\"prefix\":"
	       "\"\",\"normalize\":true,\"trust_remote_code\":false,\"batch_size\":2,";
	SP_EXPECT(EmbedProtocol::decode_request((const uint8_t *)sp_cat(good, "\"max_seq_length\":null}",
								  NULL),
					  strlen(good) + 22) != NULL);
}

/**
 * @brief Encoded headers and responses, byte for byte.
 */

static void test_responses(void)
{
	sp_val *header;
	struct sp_bytes body;
	const char *raw;

	SP_EXPECT_STR((const char *)EmbedProtocol::encode_response_header(2, 3).data,
		      "{\"spearka_embed_protocol\": 1, \"spear_embed_protocol\": 1, \"status\": \"ok\", \"count\": 2, \"dim\": 3, "
		      "\"dtype\": \"float32\", \"byte_count\": 24}\n");
	SP_EXPECT_STR((const char *)EmbedProtocol::encode_error("x\xc3\xa9", "encoding").data,
		      "{\"spearka_embed_protocol\": 1, \"spear_embed_protocol\": 1, \"status\": \"error\", \"kind\": \"encoding\", "
		      "\"error\": \"x\\u00e9\"}\n");
	SP_EXPECT(EmbedProtocol::decode_response((const uint8_t *)"x", 1, &header, &body) < 0);
	SP_EXPECT_STR(sp_err_msg(), "response has no header line");
	sp_err_clear();
	raw = "{\"spearka_embed_protocol\":1,\"status\":\"weird\"}\n";
	SP_EXPECT(EmbedProtocol::decode_response((const uint8_t *)raw, strlen(raw), &header, &body) < 0);
	SP_EXPECT_STR(sp_err_msg(), "unknown response status 'weird'");
	sp_err_clear();
	raw = "{\"spearka_embed_protocol\":1,\"status\":\"ok\",\"byte_count\":3}\nab";
	SP_EXPECT(EmbedProtocol::decode_response((const uint8_t *)raw, strlen(raw), &header, &body) < 0);
	SP_EXPECT_STR(sp_err_msg(), "response body is 2 bytes, header says 3");
	sp_err_clear();
	raw = "{\"spearka_embed_protocol\":1}\n";
	SP_EXPECT(EmbedProtocol::decode_response((const uint8_t *)raw, strlen(raw), &header, &body) < 0);
	SP_EXPECT_STR(sp_err_msg(), "unknown response status None");
	sp_err_clear();
}

/**
 * @brief The worker end to end: request in, header and float32 body out.
 */

static void test_worker(void)
{
	Httpd *server = Httpd::create(NULL, fake_server, NULL);
	Map *env = Map::create();
	char *dir = sp_fs_mkdtemp("test_embed_worker.", NULL, NULL), *outp, *errp;
	const char *req = "{\"spearka_embed_protocol\":1,\"model\":\"m\",\"texts\":[\"ab\",\"c\"],"
			  "\"prefix\":\"p:\",\"normalize\":false,\"trust_remote_code\":false,"
			  "\"batch_size\":1,\"max_seq_length\":null}";
	FILE *in, *out, *err;
	struct sp_bytes *raw, body;
	sp_val *header;
	size_t count, dim;
	float *v;

	env->set("SPEARKA_GPU_UUID", (void *)(" GPU-1 "));
	SP_EXPECT_STR(EmbedServer::pin_gpu(env), "GPU-1");
	SP_EXPECT_STR(env->get("CUDA_VISIBLE_DEVICES"), "GPU-1");
	SP_EXPECT(EmbedServer::pin_gpu(env) == NULL);
	SP_EXPECT_STR(EmbedServer::select_device(env, spv_bool(false)), "cpu");
	env->set("SPEARKA_EMBED_DEVICE", (void *)(" cuda "));
	SP_EXPECT_STR(EmbedServer::select_device(env, NULL), "cuda");

	SP_EXPECT(Httpd::start(server) == 0);
	sp_env_set(WORKER_URL_ENV, sp_fmt("http://127.0.0.1:%d", server->get_port()));
	outp = sp_path_join(dir, "out", NULL);
	errp = sp_path_join(dir, "err", NULL);
	sp_fs_write_text(sp_path_join(dir, "in", NULL), req);
	in = fopen(sp_path_join(dir, "in", NULL), "rb");
	out = fopen(outp, "wb");
	err = fopen(errp, "wb");
	SP_EXPECT_INT(EmbedServer::run(in, out, err, "cpu"), EMBED_PROTOCOL_EXIT_OK);
	fclose(in);
	fclose(out);
	fclose(err);
	raw = sp_fs_read_bytes(outp);
	SP_EXPECT(EmbedProtocol::decode_response(raw->data, raw->len, &header, &body) == 0);
	v = EmbedProtocol::unpack_vectors(header, body, &count, &dim);
	SP_EXPECT(v && count == 2 && dim == 2 && v[0] == 4.0f && v[2] == 3.0f);

	sp_fs_write_text(sp_path_join(dir, "in", NULL), sp_replace(req, "\"m\"", "\"other\""));
	in = fopen(sp_path_join(dir, "in", NULL), "rb");
	out = fopen(outp, "wb");
	SP_EXPECT_INT(EmbedServer::run(in, out, stderr, "cpu"), EMBED_PROTOCOL_EXIT_ENCODING);
	fclose(in);
	fclose(out);
	raw = sp_fs_read_bytes(outp);
	SP_EXPECT(sp_contains((const char *)raw->data, "\"kind\": \"encoding\""));

	sp_fs_write_text(sp_path_join(dir, "in", NULL), "{}");
	in = fopen(sp_path_join(dir, "in", NULL), "rb");
	out = fopen(outp, "wb");
	SP_EXPECT_INT(EmbedServer::run(in, out, stderr, "cpu"), EMBED_PROTOCOL_EXIT_PROTOCOL);
	fclose(in);
	fclose(out);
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
	SP_RUN(test_requests);
	SP_RUN(test_responses);
	SP_RUN(test_worker);

	return sp_test_report();
}
