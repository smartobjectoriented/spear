/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Encodes texts on this machine through its embedding endpoint: one protocol
 * request in, one response out. Nothing here knows what retrieval means; see
 * embed/worker.h.
 */

#include <server/embed/worker.h>

#include <dirent.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_embed_protocol.h>

/* Endpoint requests wait this long, enough for a server loading its model. */

#define ENDPOINT_TIMEOUT 600.0

/*
 * Batches in flight at once. One alone leaves the GPU idle while the server
 * tokenizes the next; SPEARKA_EMBED_CONCURRENCY overrides it.
 */

#define ENCODE_CONCURRENCY 4

static Map *loaded; /* struct worker_encoder * by "model\ndevice" */

/**
 * @brief Reads a variable from an injected environment or from the process's.
 *
 * @param env   Environment (const char * values), or NULL.
 * @param name  Variable.
 * @return The value; NULL when unset.
 */

static const char *env_lookup(const Map *env, const char *name)
{
	return static_cast<const char*>(env ? env->get(name) : sp_env_get(name, NULL));
}

/**
 * @brief Honours SPEARKA_GPU_UUID unless the caller already chose a card.
 *
 * Must run before anything that starts GPU work, the children of this
 * process included.
 *
 * @param env  Environment to read and update (const char * values); NULL for
 *             the process's.
 * @return The UUID written to CUDA_VISIBLE_DEVICES; NULL when it was left
 *         alone or SPEARKA_GPU_UUID is empty.
 */

const char *EmbedServer::pin_gpu(Map *env)
{
	const char *uuid;

	if (!sp_empty(env_lookup(env, "CUDA_VISIBLE_DEVICES")))
		return NULL;

	uuid = sp_strip(sp_or(env_lookup(env, "SPEARKA_GPU_UUID"), ""));
	if (sp_empty(uuid))
		return NULL;

	if (env)
		env->set("CUDA_VISIBLE_DEVICES", (void *)uuid);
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
 * An explicit SPEARKA_EMBED_DEVICE is never second-guessed.
 *
 * @param env             Environment (const char * values); NULL for the
 *                        process's.
 * @param cuda_available  A bool; NULL to find out whether the host has a
 *                        card.
 * @return SPEARKA_EMBED_DEVICE stripped when not empty, else "cuda" or "cpu".
 */

const char *EmbedServer::select_device(const Map *env, const sp_val *cuda_available)
{
	const char *forced = sp_strip(sp_or(env_lookup(env, "SPEARKA_EMBED_DEVICE"), ""));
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
 * @return SPEARKA_EMBED_URL stripped; NULL when it is unset or empty.
 */

const char *EmbedServer::endpoint_url(const Map *env)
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
	HttpResp *resp = sp_http_get(endpoint_route(url, "props", true), NULL, 30.0);
	sp_val *props;
	int64_t n;

	if (!resp || resp->status != 200) {
		sp_err_clear();

		return 0;
	}

	props = resp->json();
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

struct worker_encoder *EmbedServer::load(const char *model_name, const char *device,
				   bool trust_remote_code)
{
	char *key = sp_cat(model_name, "\n", device, NULL);
	struct worker_encoder *enc = static_cast<struct worker_encoder*>(loaded ? loaded->get(key) : NULL);
	const char *url;
	HttpResp *resp;
	sp_val *list, *entry;
	bool served = false;

	if (enc)
		return enc;

	if (!sp_env_setdefault("HF_HUB_DISABLE_XET", "1"))
		sp_err_clear();

	url = EmbedServer::endpoint_url(NULL);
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

	list = resp->json();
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
		loaded = Map::create();

	loaded->set(key, enc);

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

sp_val *EmbedServer::apply_sequence_cap(struct worker_encoder *encoder, const sp_val *max_seq_length)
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
	HttpResp *resp;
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

	tokens = spv_get(resp->json(), "tokens");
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

	body = resp->json();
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
	HttpResp *resp;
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

	items = spv_get(resp->json(), "data");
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

/** The batches of one request, shared by the threads that encode them. */
struct encode_job {
	const struct worker_encoder *enc;
	const char *prefix;
	sp_val *texts;
	size_t n, batch;
	float **rows;
	size_t dim;          /**< components, once a batch has told */
	size_t next;         /**< first text of the next batch to take */
	char *error;         /**< the first failure; stops the others */
	pthread_mutex_t lock;
};

/**
 * @brief Encodes batches of a job until none is left or one failed.
 *
 * @param arg  The job.
 * @return NULL.
 */

static void *encode_batches(void *arg)
{
	struct encode_job *job = static_cast<struct encode_job *>(arg);

	for (;;) {
		size_t i, end, j, dim;
		sp_val *input = spv_list();

		pthread_mutex_lock(&job->lock);
		i = job->next;
		job->next += job->batch;
		dim = job->dim;
		pthread_mutex_unlock(&job->lock);

		if (i >= job->n || job->error)
			return NULL;

		end = i + job->batch < job->n ? i + job->batch : job->n;

		for (j = i; j < end; j++)
			spv_append(input, spv_str(truncate_tokens(
					job->enc, sp_cat(job->prefix,
							 spv_str_or(spv_at(job->texts, (int64_t)j), ""),
							 NULL))));

		if (embed_batch(job->enc, input, job->rows + i, &dim) < 0) {
			pthread_mutex_lock(&job->lock);
			if (!job->error)
				job->error = sp_strdup(sp_err_msg());
			pthread_mutex_unlock(&job->lock);
			sp_err_clear();

			return NULL;
		}

		pthread_mutex_lock(&job->lock);
		if (job->dim && dim != job->dim && !job->error)
			job->error = sp_strdup("the endpoint returned vectors of different sizes");
		job->dim = dim;
		pthread_mutex_unlock(&job->lock);
	}
}

/**
 * @brief Computes the vectors of a request.
 *
 * The prefix is prepended to every text, a text longer than the window is
 * cut, the texts are sent "batch_size" at a time, several batches at once,
 * and the vectors are scaled to unit length when "normalize" is true.
 *
 * @param request  A request as EmbedProtocol::decode_request() validated it.
 * @param device   Device to encode on; NULL to select it.
 * @param count    Receives the number of vectors.
 * @param dim      Receives the components per vector.
 * @return *count * *dim float32 values, one vector after the other; NULL
 *         with a pending error on failure.
 * @exception EncodingError when the model cannot be loaded, the endpoint
 *            fails, or it returns vectors that do not line up with the
 *            texts.
 */

float *EmbedServer::encode(const sp_val *request, const char *device, size_t *count, size_t *dim)
{
	struct worker_encoder *enc;
	const char *prefix = spv_str_or(spv_get(request, "prefix"), "");
	sp_val *texts = spv_get(request, "texts");
	int64_t batch = spv_as_int(spv_get(request, "batch_size"), 1);
	bool normalize = spv_truthy(spv_get(request, "normalize"));
	size_t n = spv_len(texts), i, k, threads;
	unsigned long tid[16];
	struct encode_job job = {};
	float *data;
	long wanted = strtol(sp_env_get("SPEARKA_EMBED_CONCURRENCY", ""), NULL, 10);

	if (!device)
		device = EmbedServer::select_device(NULL, NULL);

	enc = EmbedServer::load(spv_str_or(spv_get(request, "model"), ""), device,
			  spv_truthy(spv_get(request, "trust_remote_code")));
	if (!enc)
		return NULL;

	EmbedServer::apply_sequence_cap(enc, spv_get(request, "max_seq_length"));

	job.enc = enc;
	job.prefix = prefix;
	job.texts = texts;
	job.n = n;
	job.batch = batch > 0 ? (size_t)batch : 1;
	job.rows = static_cast<float**>(sp_alloc(n * sizeof(*job.rows) + 1));
	pthread_mutex_init(&job.lock, NULL);

	threads = wanted > 0 ? (size_t)wanted : ENCODE_CONCURRENCY;
	if (threads > SP_ARRAY_LEN(tid))
		threads = SP_ARRAY_LEN(tid);
	if (threads > (n + job.batch - 1) / job.batch)
		threads = (n + job.batch - 1) / job.batch;

	/* The calling thread takes a share too; a thread that cannot start leaves it more. */

	for (i = 1; i < threads; i++)
		if (sp_thread_create(&tid[i], encode_batches, &job))
			threads = i;

	encode_batches(&job);

	for (i = 1; i < threads; i++)
		sp_thread_join(tid[i], NULL);

	pthread_mutex_destroy(&job.lock);

	if (job.error)
		return static_cast<float*>(sp_raise(&EncodingError,
						    "encoding %zu texts on %s failed: %s", n, device,
						    job.error));

	*dim = job.dim;

	data = static_cast<float*>(sp_alloc_atomic(n * *dim * sizeof(float) + 1));
	for (i = 0; i < n; i++) {
		double norm = 0;

		memcpy(data + i * *dim, job.rows[i], *dim * sizeof(float));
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
 * @return EMBED_PROTOCOL_EXIT_OK, EMBED_PROTOCOL_EXIT_PROTOCOL or EMBED_PROTOCOL_EXIT_ENCODING.
 */

int EmbedServer::run(FILE *in, FILE *out, FILE *err, const char *device)
{
	Buf *raw = Buf::create();
	char chunk[65536];
	size_t got, count, dim, i;
	sp_val *request;
	float *vectors;

	while ((got = fread(chunk, 1, sizeof(chunk), in)) > 0)
		raw->addn(chunk, got);

	request = EmbedProtocol::decode_request((const uint8_t *)raw->data, raw->len);
	if (!request) {
		put(out, EmbedProtocol::encode_error(sp_err_msg(), EMBED_PROTOCOL_KIND_PROTOCOL));
		fflush(out);
		sp_err_clear();

		return EMBED_PROTOCOL_EXIT_PROTOCOL;
	}

	vectors = EmbedServer::encode(request, device, &count, &dim);
	if (!vectors) {
		const char *msg = sp_err_is(&EncodingError)
					  ? sp_err_msg()
					  : sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());

		put(out, EmbedProtocol::encode_error(msg, EMBED_PROTOCOL_KIND_ENCODING));
		fflush(out);
		sp_err_clear();

		return EMBED_PROTOCOL_EXIT_ENCODING;
	}

	put(out, EmbedProtocol::encode_response_header((int64_t)count, (int64_t)dim));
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

	return EMBED_PROTOCOL_EXIT_OK;
}

/**
 * @brief Entry point of WORKER_PROGRAM.
 *
 * Pins the card, then serves the request on the standard streams.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return The exit status EmbedServer::run() gives.
 */

int EmbedServer::main(int argc, char **argv)
{
	if (sp_app_help(argc, argv,
			"\n"
			"Reads one embedding request on the standard input and writes the\n"
			"response on the standard output; see embed/protocol.h."))
		return 0;

	EmbedServer::pin_gpu(NULL);

	return EmbedServer::run(stdin, stdout, stderr, NULL);
}

