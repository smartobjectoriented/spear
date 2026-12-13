/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Encodes texts on this machine through its embedding endpoint: one protocol
 * request in, one response out. Nothing here knows what retrieval means; see
 * embed/worker.h.
 */

#include <server/embed/worker.h>

#include <dirent.h>
#include <math.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <server/embed/protocol.h>

/* Endpoint requests wait this long, enough for a server loading its model. */

#define ENDPOINT_TIMEOUT 600.0

static struct sp_map *loaded; /* struct worker_encoder * by "model\ndevice" */

/**
 * @brief Reads a variable from an injected environment or from the process's.
 *
 * @param env   Environment (const char * values), or NULL.
 * @param name  Variable.
 * @return The value; NULL when unset.
 */

static const char *env_lookup(const struct sp_map *env, const char *name)
{
	return static_cast<const char*>(env ? sp_map_get(env, name) : sp_env_get(name, NULL));
}

/**
 * @brief Honours SPEAR_GPU_UUID unless the caller already chose a card.
 *
 * Must run before anything that starts GPU work, the children of this
 * process included.
 *
 * @param env  Environment to read and update (const char * values); NULL for
 *             the process's.
 * @return The UUID written to CUDA_VISIBLE_DEVICES; NULL when it was left
 *         alone or SPEAR_GPU_UUID is empty.
 */

const char *worker_pin_gpu(struct sp_map *env)
{
	const char *uuid;

	if (!sp_empty(env_lookup(env, "CUDA_VISIBLE_DEVICES")))
		return NULL;

	uuid = sp_strip(sp_or(env_lookup(env, "SPEAR_GPU_UUID"), ""));
	if (sp_empty(uuid))
		return NULL;

	if (env)
		sp_map_set(env, "CUDA_VISIBLE_DEVICES", (void *)uuid);
	else if (sp_env_set("CUDA_VISIBLE_DEVICES", uuid) < 0)
		sp_err_clear();

	return uuid;
}

/**
 * @brief Tells whether this host has a GPU.
 *
 * @return true when the GPU driver lists at least one card.
 */

static bool host_has_card(void)
{
	DIR *d = opendir("/proc/driver/nvidia/gpus");
	struct dirent *e;
	bool found = false;

	while (d && (e = readdir(d)))
		if (e->d_name[0] != '.')
			found = true;

	if (d)
		closedir(d);

	return found;
}

/**
 * @brief Chooses the device this machine encodes on.
 *
 * An explicit SPEAR_EMBED_DEVICE is never second-guessed.
 *
 * @param env             Environment (const char * values); NULL for the
 *                        process's.
 * @param cuda_available  A bool; NULL to find out whether the host has a
 *                        card.
 * @return SPEAR_EMBED_DEVICE stripped when not empty, else "cuda" or "cpu".
 */

const char *worker_select_device(const struct sp_map *env, const sp_val *cuda_available)
{
	const char *forced = sp_strip(sp_or(env_lookup(env, "SPEAR_EMBED_DEVICE"), ""));
	bool cuda;

	if (!sp_empty(forced))
		return forced;

	cuda = cuda_available ? spv_truthy(cuda_available) : host_has_card();

	return cuda ? "cuda" : "cpu";
}

/**
 * @brief Gives the embedding endpoint of this host.
 *
 * @param env  Environment (const char * values); NULL for the process's.
 * @return SPEAR_EMBED_URL stripped; NULL when it is unset or empty.
 */

const char *worker_endpoint_url(const struct sp_map *env)
{
	const char *url = sp_strip(sp_or(env_lookup(env, WORKER_URL_ENV), ""));

	return sp_empty(url) ? NULL : url;
}

/**
 * @brief Gives the URL of one route of the endpoint.
 *
 * @param base   Base URL, with or without a trailing /v1.
 * @param route  Route below /v1, or below the server root when root is true.
 * @param root   Whether the route belongs to the server root.
 * @return The full URL.
 */

static char *endpoint_route(const char *base, const char *route, bool root)
{
	char *b = sp_rstrip_chars(base, "/");

	if (sp_endswith(b, "/v1"))
		b = sp_slice(b, 0, (int64_t)strlen(b) - 3);

	return sp_cat(b, root ? "/" : "/v1/", route, NULL);
}

/**
 * @brief Reads the token window the endpoint serves its model with.
 *
 * @param url  Base URL of the endpoint.
 * @return The window; 0 when the endpoint does not state it.
 */

static int64_t endpoint_window(const char *url)
{
	struct sp_http_resp *resp = sp_http_get(endpoint_route(url, "props", true), NULL, 30.0);
	sp_val *props;
	int64_t n;

	if (!resp || resp->status != 200) {
		sp_err_clear();

		return 0;
	}

	props = sp_http_resp_json(resp);
	sp_err_clear();
	n = spv_as_int(spv_get(spv_get(props, "default_generation_settings"), "n_ctx"), 0);

	return n > 0 ? n : 0;
}

/**
 * @brief Gives the encoder of a model, kept per (model, device).
 *
 * The first call checks that the endpoint answers and lists the model under
 * this name, and reads the token window it serves it with.
 *
 * @param model_name         The identifier to load.
 * @param device             Device selected for the encoding.
 * @param trust_remote_code  As the request stated it.
 * @return The encoder; NULL with a pending error on failure.
 * @exception EncodingError when no endpoint is configured on this host, it
 *            cannot be reached, or it does not serve the model.
 */

struct worker_encoder *worker_load(const char *model_name, const char *device,
				   bool trust_remote_code)
{
	char *key = sp_cat(model_name, "\n", device, NULL);
	struct worker_encoder *enc = static_cast<struct worker_encoder*>(loaded ? sp_map_get(loaded, key) : NULL);
	const char *url;
	struct sp_http_resp *resp;
	sp_val *list, *entry;
	bool served = false;

	if (enc)
		return enc;

	if (!sp_env_setdefault("HF_HUB_DISABLE_XET", "1"))
		sp_err_clear();

	url = worker_endpoint_url(NULL);
	if (!url)
		return static_cast<struct worker_encoder*>(sp_raise(&EncodingError,
				"the embedding stack is not installed on this host: %s is not set",
				WORKER_URL_ENV));

	resp = sp_http_get(endpoint_route(url, "models", false), NULL, 30.0);
	if (!resp) {
		char *msg = sp_strdup(sp_err_msg());

		sp_err_clear();

		return static_cast<struct worker_encoder*>(sp_raise(&EncodingError, "could not load %s on %s: %s", sp_repr(model_name),
				device, msg));
	}

	if (resp->status != 200)
		return static_cast<struct worker_encoder*>(sp_raise(&EncodingError, "could not load %s on %s: the endpoint answered %d",
				sp_repr(model_name), device, resp->status));

	list = sp_http_resp_json(resp);
	sp_err_clear();
	SPV_LIST_FOREACH(spv_get(list, "data"), entry)
		if (sp_streq(spv_as_str(spv_get(entry, "id")), model_name))
			served = true;

	if (!served)
		return static_cast<struct worker_encoder*>(sp_raise(&EncodingError, "could not load %s on %s: the endpoint at %s does not "
				"serve it", sp_repr(model_name), device, url));

	enc = SP_NEW(struct worker_encoder);
	enc->model_name = sp_strdup(model_name);
	enc->device = sp_strdup(device);
	enc->url = url;
	enc->trust_remote_code = trust_remote_code;
	enc->max_seq_length = endpoint_window(url);
	if (!loaded)
		loaded = sp_map_new();

	sp_map_set(loaded, key, enc);

	return enc;
}

/**
 * @brief Bounds the token window of an encoder, never widens it.
 *
 * The request carries the client's cap; a model whose own limit is lower
 * keeps it.
 *
 * @param encoder         Encoder to bound.
 * @param max_seq_length  An int, or NULL to leave the window as it is.
 * @return The window now in force, as an int; NULL when the encoder states
 *         none and no cap was given.
 */

sp_val *worker_apply_sequence_cap(struct worker_encoder *encoder, const sp_val *max_seq_length)
{
	int64_t cap, own;

	if (!max_seq_length)
		return encoder->max_seq_length ? spv_int(encoder->max_seq_length) : NULL;

	cap = spv_as_int(max_seq_length, 0);
	own = encoder->max_seq_length ? encoder->max_seq_length : cap;
	encoder->max_seq_length = own < cap ? own : cap;

	return spv_int(encoder->max_seq_length);
}

/**
 * @brief Cuts a text to the encoder's window with the server's tokenizer.
 *
 * @param enc   Encoder.
 * @param text  Text.
 * @return The text, cut when it was too long; whole when the server has no
 *         tokenizer route.
 */

static const char *truncate_tokens(const struct worker_encoder *enc, const char *text)
{
	struct sp_http_resp *resp;
	sp_val *tokens, *body;
	int64_t max_seq = enc->max_seq_length;

	if (max_seq <= 0 || (int64_t)strlen(text) <= max_seq)
		return text;

	resp = sp_http_post_json(endpoint_route(enc->url, "tokenize", true),
				 spv_dict_of("content", spv_str(text), NULL), NULL, ENDPOINT_TIMEOUT);
	if (!resp || resp->status != 200) {
		sp_err_clear();

		return text;
	}

	tokens = spv_get(sp_http_resp_json(resp), "tokens");
	sp_err_clear();
	if (!spv_is_list(tokens) || (int64_t)spv_len(tokens) <= max_seq)
		return text;

	resp = sp_http_post_json(endpoint_route(enc->url, "detokenize", true),
				 spv_dict_of("tokens", spv_slice(tokens, 0, max_seq), NULL), NULL,
				 ENDPOINT_TIMEOUT);
	if (!resp || resp->status != 200) {
		sp_err_clear();

		return text;
	}

	body = sp_http_resp_json(resp);
	sp_err_clear();

	return spv_is_str(spv_get(body, "content")) ? spv_get(body, "content")->u.s : text;
}

/**
 * @brief Asks the endpoint for the vectors of a batch of texts.
 *
 * @param enc    Encoder.
 * @param input  Texts, prefixed and cut.
 * @param out    Receives the vectors, in the order of the texts.
 * @param dim    In: components expected, 0 when not known yet; out: components.
 * @return 0; -1 with a pending error (a plain message) on failure.
 */

static int embed_batch(const struct worker_encoder *enc, sp_val *input, float **out, size_t *dim)
{
	struct sp_http_resp *resp;
	sp_val *items, *item, *vec;
	size_t n = spv_len(input), j, k;

	resp = sp_http_post_json(endpoint_route(enc->url, "embeddings", false),
				 spv_dict_of("model", spv_str(enc->model_name), "input", input,
					     "encoding_format", spv_str("float"), NULL),
				 NULL, ENDPOINT_TIMEOUT);
	if (!resp)
		return -1;

	if (resp->status != 200)
		return SP_RAISE_INT(&RuntimeError, "the endpoint answered %d: %s", resp->status,
				    sp_cpslice(resp->body, 0, 200));

	items = spv_get(sp_http_resp_json(resp), "data");
	sp_err_clear();
	if (spv_len(items) != n)
		return SP_RAISE_INT(&RuntimeError, "the endpoint returned %zu vectors for %zu texts",
				    spv_len(items), n);

	for (j = 0; j < n; j++) {
		sp_val *found = NULL;

		SPV_LIST_FOREACH(items, item)
			if (spv_get_int(item, "index", -1) == (int64_t)j)
				found = item;

		vec = spv_get(found ? found : spv_at(items, (int64_t)j), "embedding");
		if (!spv_is_list(vec) || spv_len(vec) == 0 || (*dim && spv_len(vec) != *dim))
			return SP_RAISE_INT(&RuntimeError, "the endpoint returned a malformed vector");

		*dim = spv_len(vec);
		out[j] = static_cast<float*>(sp_alloc_atomic(*dim * sizeof(float)));
		for (k = 0; k < *dim; k++)
			out[j][k] = (float)spv_as_float(spv_at(vec, (int64_t)k), 0);
	}

	return 0;
}

/**
 * @brief Computes the vectors of a request.
 *
 * The prefix is prepended to every text, a text longer than the window is
 * cut, the texts are sent "batch_size" at a time and the vectors are scaled
 * to unit length when "normalize" is true.
 *
 * @param request  A request as protocol_decode_request() validated it.
 * @param device   Device to encode on; NULL to select it.
 * @param count    Receives the number of vectors.
 * @param dim      Receives the components per vector.
 * @return *count * *dim float32 values, one vector after the other; NULL
 *         with a pending error on failure.
 * @exception EncodingError when the model cannot be loaded, the endpoint
 *            fails, or it returns vectors that do not line up with the
 *            texts.
 */

float *worker_encode(const sp_val *request, const char *device, size_t *count, size_t *dim)
{
	struct worker_encoder *enc;
	const char *prefix = spv_str_or(spv_get(request, "prefix"), "");
	sp_val *texts = spv_get(request, "texts");
	int64_t batch = spv_as_int(spv_get(request, "batch_size"), 1);
	bool normalize = spv_truthy(spv_get(request, "normalize"));
	size_t n = spv_len(texts), i, j, k;
	float **rows, *data;

	if (!device)
		device = worker_select_device(NULL, NULL);

	enc = worker_load(spv_str_or(spv_get(request, "model"), ""), device,
			  spv_truthy(spv_get(request, "trust_remote_code")));
	if (!enc)
		return NULL;

	worker_apply_sequence_cap(enc, spv_get(request, "max_seq_length"));
	rows = static_cast<float**>(sp_alloc(n * sizeof(*rows) + 1));
	*dim = 0;
	for (i = 0; i < n; i += (size_t)batch) {
		size_t end = i + (size_t)batch < n ? i + (size_t)batch : n;
		sp_val *input = spv_list();

		for (j = i; j < end; j++)
			spv_append(input, spv_str(truncate_tokens(
					enc, sp_cat(prefix, spv_str_or(spv_at(texts, (int64_t)j), ""),
						    NULL))));

		if (embed_batch(enc, input, rows + i, dim) < 0) {
			char *msg = sp_strdup(sp_err_msg());

			sp_err_clear();

			return static_cast<float*>(sp_raise(&EncodingError, "encoding %zu texts on %s failed: %s", n, device,
					msg));
		}
	}

	data = static_cast<float*>(sp_alloc_atomic(n * *dim * sizeof(float) + 1));
	for (i = 0; i < n; i++) {
		double norm = 0;

		memcpy(data + i * *dim, rows[i], *dim * sizeof(float));
		for (k = 0; k < *dim; k++)
			norm += (double)data[i * *dim + k] * data[i * *dim + k];

		if (normalize && norm > 0)
			for (k = 0; k < *dim; k++)
				data[i * *dim + k] = (float)(data[i * *dim + k] / sqrt(norm));
	}

	*count = n;

	return data;
}

/**
 * @brief Writes bytes to a stream.
 *
 * @param out   Stream.
 * @param data  Bytes.
 */

static void put(FILE *out, struct sp_bytes data)
{
	fwrite(data.data, 1, data.len, out);
}

/**
 * @brief Serves one request: one request in, one response out.
 *
 * Every failure becomes a structured response before it becomes an exit
 * status: a diagnostic on the error stream alone cannot be told from the
 * command not being a worker at all.
 *
 * @param in      Stream the request is read from, to its end.
 * @param out     Stream the response is written to.
 * @param err     Stream for diagnostics; nothing of the protocol goes there.
 * @param device  Device to encode on; NULL to select it.
 * @return PROTOCOL_EXIT_OK, PROTOCOL_EXIT_PROTOCOL or PROTOCOL_EXIT_ENCODING.
 */

int worker_run(FILE *in, FILE *out, FILE *err, const char *device)
{
	struct sp_buf *raw = sp_buf_new();
	char chunk[65536];
	size_t got, count, dim, i;
	sp_val *request;
	float *vectors;

	while ((got = fread(chunk, 1, sizeof(chunk), in)) > 0)
		sp_buf_addn(raw, chunk, got);

	request = protocol_decode_request((const uint8_t *)raw->data, raw->len);
	if (!request) {
		put(out, protocol_encode_error(sp_err_msg(), PROTOCOL_KIND_PROTOCOL));
		fflush(out);
		sp_err_clear();

		return PROTOCOL_EXIT_PROTOCOL;
	}

	vectors = worker_encode(request, device, &count, &dim);
	if (!vectors) {
		const char *msg = sp_err_is(&EncodingError)
					  ? sp_err_msg()
					  : sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());

		put(out, protocol_encode_error(msg, PROTOCOL_KIND_ENCODING));
		fflush(out);
		sp_err_clear();

		return PROTOCOL_EXIT_ENCODING;
	}

	put(out, protocol_encode_response_header((int64_t)count, (int64_t)dim));
	for (i = 0; i < count * dim; i++) {
		uint32_t bits;
		uint8_t le[4];

		memcpy(&bits, &vectors[i], sizeof(bits));
		le[0] = (uint8_t)bits;
		le[1] = (uint8_t)(bits >> 8);
		le[2] = (uint8_t)(bits >> 16);
		le[3] = (uint8_t)(bits >> 24);
		fwrite(le, 1, 4, out);
	}

	fflush(out);

	return PROTOCOL_EXIT_OK;
}

/**
 * @brief Entry point of WORKER_PROGRAM.
 *
 * Pins the card, then serves the request on the standard streams.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return The exit status worker_run() gives.
 */

int worker_main(int argc, char **argv)
{
	worker_pin_gpu(NULL);

	return worker_run(stdin, stdout, stderr, NULL);
}

