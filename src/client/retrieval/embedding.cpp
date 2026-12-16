/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The embedding function, defined once for indexing and for querying: the
 * model registry, the active embedder, the embedding endpoint, the offload
 * to a remote worker over ssh, and the staged rebuild of a collection.
 */

#include <client/retrieval/embedding.h>
#include <common/sp_embed_protocol.h>

#include <dirent.h>
#include <math.h>
#include <pthread.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_proc.h>
#include <common/sp_shlex.h>
#include <common/sp_time.h>

SP_EXC_DEFINE(RemoteEmbeddingError, RuntimeError);
SP_EXC_DEFINE(EmbeddingEndpointError, RuntimeError);

/* The prefixes are asymmetric for e5: applied on the wrong side, they cost recall. */

static const EmbeddingModel models[] = {
	{ EMBEDDING_DEFAULT, "", "", false },
	{ "BAAI/bge-m3", "", "", false },
	{ "intfloat/multilingual-e5-large", "passage: ", "query: ", false },
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static Set *loaded_keys;    /* "model\ndevice" of the models that answered */
static Set *served_models;  /* "url\nmodel" the endpoint was seen to list */
static bool gpu_pinned;

/* Endpoint requests wait this long, enough for a server loading its model. */

#define ENDPOINT_TIMEOUT 600.0

/* ssh's exit status for its own failures, and how often a batch survives one. */

#define SSH_FAILED		255
#define REMOTE_ATTEMPTS		3
#define REMOTE_RETRY_PAUSE	10.0

/**
 * @brief Gives the registry of embedders.
 *
 * @param count  Receives the number of entries.
 * @return The entries in registry order, EMBEDDING_DEFAULT first.
 */

const EmbeddingModel *embedding_models(size_t *count)
{
	*count = SP_ARRAY_LEN(models);

	return models;
}

/**
 * @brief Gives the registry name a model is known under.
 *
 * @param name  Name as configured or stored; may be NULL.
 * @return EMBEDDING_DEFAULT for its former name, else @p name.
 */

static const char *canonical(const char *name)
{
	return name && !strcmp(name, EMBEDDING_DEFAULT_ALIAS) ? EMBEDDING_DEFAULT : name;
}

/**
 * @brief Looks a model up in the registry.
 *
 * @param name  Model identifier.
 * @return Its entry; NULL when the registry does not have it.
 */

const EmbeddingModel *EmbeddingModel::find(const char *name)
{
	size_t i;

	name = canonical(name);

	for (i = 0; name && i < SP_ARRAY_LEN(models); i++)
		if (!strcmp(models[i].name, name))
			return &models[i];

	return NULL;
}

/**
 * @brief Looks a model up, raising like a missing key of the registry.
 *
 * @param name  Model identifier.
 * @return Its entry; NULL with a pending KeyError when it is unknown.
 */

static const EmbeddingModel *model_get(const char *name)
{
	const EmbeddingModel *m = EmbeddingModel::find(name);

	if (!m)
		return static_cast<const EmbeddingModel*>(sp_raise(&KeyError, "%s", sp_repr(name ? name : "None")));

	return m;
}

/**
 * @brief Gives the file naming the active embedder.
 *
 * @return active-embedder.conf in the application directory.
 */

const char *embedding_active_conf(void)
{
	return sp_path_join(sp_app_dir(), "active-embedder.conf", NULL);
}

/**
 * @brief Gives the file naming the card the embedding work is pinned on.
 *
 * @return active-gpu.conf in the application directory.
 */

const char *embedding_gpu_conf(void)
{
	return sp_path_join(sp_app_dir(), "active-gpu.conf", NULL);
}

/**
 * @brief Gives the file naming the remote embedding host and its ssh options.
 *
 * @return active-embed-remote.conf in the application directory.
 */

const char *embedding_remote_conf(void)
{
	return sp_path_join(sp_app_dir(), "active-embed-remote.conf", NULL);
}

/**
 * @brief Gives the file holding the worker command to run on the remote host.
 *
 * @return active-embed-remote-cmd.conf in the application directory.
 */

const char *embedding_remote_cmd_conf(void)
{
	return sp_path_join(sp_app_dir(), "active-embed-remote-cmd.conf", NULL);
}

/**
 * @brief Gives the file naming the embedding endpoint.
 *
 * @return active-embed-url.conf in the application directory.
 */

const char *embedding_url_conf(void)
{
	return sp_path_join(sp_app_dir(), "active-embed-url.conf", NULL);
}

/**
 * @brief Reads a whole configuration file.
 *
 * @param path  File.
 * @return Its text; NULL when it is not a regular file or cannot be read.
 */

static char *read_conf(const char *path)
{
	char *text;

	if (!sp_fs_is_file(path))
		return NULL;

	text = sp_fs_read_text(path);
	if (!text)
		sp_err_clear();

	return text;
}

/**
 * @brief Pins the GPU work of this process and of its children on one card.
 *
 * Leaves an explicit CUDA_VISIBLE_DEVICES alone. Otherwise exports the UUID
 * of SPEAR_GPU_UUID, else the one written in embedding_gpu_conf(): a UUID
 * rather than an index, which changes with the enumeration order. Applied
 * before the first vector of the process is computed; calling it again is
 * harmless.
 */

void embedding_pin_gpu(void)
{
	const char *uuid;

	gpu_pinned = true;
	if (!sp_empty(sp_env_get("CUDA_VISIBLE_DEVICES", NULL)))
		return;

	uuid = sp_env_get("SPEAR_GPU_UUID", NULL);
	if (sp_empty(uuid)) {
		char *text = read_conf(embedding_gpu_conf());

		uuid = text ? sp_strip(text) : NULL;
	}

	if (!sp_empty(uuid) && sp_env_set("CUDA_VISIBLE_DEVICES", uuid) < 0)
		sp_err_clear();
}

/**
 * @brief Pins the card once, before the first embedding of the process.
 */

static void pin_gpu_once(void)
{
	if (!gpu_pinned)
		embedding_pin_gpu();
}

/**
 * @brief Gives the embedder in use.
 *
 * @return SPEAR_EMBED_MODEL, else the content of embedding_active_conf(),
 *         when that names a model of the registry; else EMBEDDING_DEFAULT.
 */

const char *embedding_active_model(void)
{
	const char *m = sp_env_get("SPEAR_EMBED_MODEL", NULL);

	if (sp_empty(m)) {
		char *text = read_conf(embedding_active_conf());

		m = text ? sp_strip(text) : NULL;
	}

	if (sp_empty(m))
		m = EMBEDDING_DEFAULT;

	return EmbeddingModel::find(m) ? canonical(m) : EMBEDDING_DEFAULT;
}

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
 * @brief Tells whether a model is in the local model cache.
 *
 * @param model  Model identifier.
 * @param env    Environment to resolve the cache from (const char * values);
 *               NULL for the process's.
 * @return true when the cache holds a directory for the model.
 */

bool embedding_is_cached(const char *model, const Map *env)
{
	return sp_fs_is_dir(sp_path_join(embedding_hub_cache_dir(env),
					 sp_cat("models--", sp_replace(model, "/", "--"), NULL),
					 NULL));
}

/**
 * @brief Gives the local model cache, resolved in the documented order.
 *
 * @param env  Environment (const char * values); NULL for the process's.
 * @return HF_HUB_CACHE; else "hub" under HF_HOME; else "huggingface/hub"
 *         under XDG_CACHE_HOME, or under ~/.cache.
 */

const char *embedding_hub_cache_dir(const Map *env)
{
	const char *cache = env_lookup(env, "HF_HUB_CACHE");
	const char *home;

	if (sp_empty(cache)) {
		home = env_lookup(env, "HF_HOME");
		if (sp_empty(home)) {
			const char *xdg = env_lookup(env, "XDG_CACHE_HOME");

			home = sp_path_join(sp_empty(xdg) ? sp_path_expanduser("~/.cache") : xdg,
					    "huggingface", NULL);
		}

		cache = sp_path_join(home, "hub", NULL);
	}

	return cache;
}

/**
 * @brief Decides whether the model hub is kept out of a load.
 *
 * Going offline is conditional: it turns a first download into a failure.
 *
 * @param model  Model identifier.
 * @param env    Environment (const char * values); NULL for the process's.
 * @return false when HF_HUB_OFFLINE is set, whatever its value: an explicit
 *         choice is left alone. Otherwise whether the model is cached.
 */

bool embedding_should_go_offline(const char *model, const Map *env)
{
	if (env ? env->has("HF_HUB_OFFLINE") : sp_env_has("HF_HUB_OFFLINE"))
		return false;

	return embedding_is_cached(model, env);
}

/**
 * @brief Prepares the environment before a model is first used, without narration.
 *
 * The embedding runs in the middle of a chat turn, so nothing may read as a
 * download. The hub is kept out of the loop only when the weights are already
 * cached, since offline mode turns a first-time download into a failure; an
 * explicit HF_HUB_OFFLINE is always left alone.
 *
 * @param model  Model identifier.
 */

static void quiet_loader(const char *model)
{
	if (!sp_env_setdefault("HF_HUB_DISABLE_XET", "1"))
		sp_err_clear();

	if (embedding_should_go_offline(model, NULL) && sp_env_set("HF_HUB_OFFLINE", "1") < 0)
		sp_err_clear();
}

/**
 * @brief Tells whether this host has a GPU the embedding can use.
 *
 * @return true when the GPU driver lists at least one card.
 */

static bool cuda_available(void)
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
 * @brief Chooses the device a use runs on, the key the model is kept under.
 *
 * Indexing takes the GPU; querying stays on the CPU, one sentence per turn.
 * SPEAR_EMBED_DEVICE forces either one.
 *
 * @param for_indexing  Whether the use is indexing.
 * @return "cuda", "cpu" or the forced value.
 */

static const char *device(bool for_indexing)
{
	const char *forced = sp_env_get("SPEAR_EMBED_DEVICE", NULL);

	if (!sp_empty(forced))
		return forced;

	if (!for_indexing)
		return "cpu";

	return cuda_available() ? "cuda" : "cpu";
}

/**
 * @brief Readies a model for a device once, the way loading it was done once.
 *
 * @param model   Model identifier.
 * @param dev     Device.
 */

static void st(const char *model, const char *dev)
{
	char *key = sp_cat(model, "\n", dev, NULL);

	pthread_mutex_lock(&lock);
	if (!Set::has(loaded_keys, key))
		quiet_loader(model);

	pthread_mutex_unlock(&lock);
}

/**
 * @brief Records that a model produced a vector on a device.
 *
 * @param model  Model identifier.
 * @param dev    Device.
 */

static void mark_loaded(const char *model, const char *dev)
{
	pthread_mutex_lock(&lock);
	if (!loaded_keys)
		loaded_keys = Set::create();

	Set::add(loaded_keys, sp_cat(model, "\n", dev, NULL));
	pthread_mutex_unlock(&lock);
}

/**
 * @brief Tells whether a model already answered in this process, without asking it.
 *
 * The first vector of a session waits for the endpoint to load the model;
 * the caller wants to say so before the terminal goes quiet.
 *
 * @param model         Model identifier; NULL for the active one.
 * @param for_indexing  Whether the use is indexing rather than querying.
 * @return true for EMBEDDING_DEFAULT, and once the model has produced a
 *         vector for this use.
 */

bool embedding_loaded(const char *model, bool for_indexing)
{
	bool found;

	if (!model)
		model = embedding_active_model();

	if (!strcmp(canonical(model), EMBEDDING_DEFAULT))
		return true;

	pthread_mutex_lock(&lock);
	found = Set::has(loaded_keys, sp_cat(model, "\n", device(for_indexing), NULL));
	pthread_mutex_unlock(&lock);

	return found;
}

/**
 * @brief Gives the embedding endpoint.
 *
 * @return SPEAR_EMBED_URL, else the first line of embedding_url_conf(),
 *         stripped: the base URL of a server answering /v1/embeddings. NULL
 *         when neither names one.
 */

const char *embedding_endpoint_url(void)
{
	const char *url = sp_env_get(EMBEDDING_URL_ENV, NULL);

	if (url && !sp_empty(sp_strip(url)))
		return sp_strip(url);

	url = read_conf(embedding_url_conf());
	if (url) {
		Strv *lines = sp_splitlines(url, false);

		url = lines->len ? sp_strip(lines->items[0]) : "";
	}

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
 * @brief Checks once that the endpoint lists a model under its name.
 *
 * @param url    Base URL of the endpoint.
 * @param model  Model identifier.
 * @return 0; -1 with a pending EmbeddingEndpointError otherwise.
 */

static int endpoint_check_model(const char *url, const char *model)
{
	char *key = sp_cat(url, "\n", model, NULL);
	HttpResp *resp;
	sp_val *body, *entry;
	Strv *ids = Strv::create();
	bool seen;

	pthread_mutex_lock(&lock);
	seen = Set::has(served_models, key);
	pthread_mutex_unlock(&lock);
	if (seen)
		return 0;

	resp = sp_http_get(endpoint_route(url, "models", false), NULL, 30.0);
	if (!resp)
		return SP_RAISE_INT(&EmbeddingEndpointError,
				    "the embedding endpoint at %s cannot be reached: %s", url,
				    sp_err_msg());

	if (resp->status != 200)
		return SP_RAISE_INT(&EmbeddingEndpointError,
				    "the embedding endpoint at %s answered %d to the model list", url,
				    resp->status);

	body = resp->json();
	sp_err_clear();
	SPV_LIST_FOREACH(spv_get(body, "data"), entry) {
		const char *id = spv_as_str(spv_get(entry, "id"));

		if (id)
			ids->push(id);
	}

	if (!ids->contains(model))
		return SP_RAISE_INT(&EmbeddingEndpointError,
				    "the embedding endpoint at %s does not serve %s (it lists: %s); "
				    "serve the model under that name",
				    url, model, ids->len ? sp_join(", ", ids) : "nothing");

	pthread_mutex_lock(&lock);
	if (!served_models)
		served_models = Set::create();

	Set::add(served_models, key);
	pthread_mutex_unlock(&lock);

	return 0;
}

/**
 * @brief Cuts a text to a number of tokens with the server's tokenizer.
 *
 * A text of no more bytes than tokens allowed cannot be too long and is not
 * sent. When the server has no tokenizer route the text is left whole.
 *
 * @param url      Base URL of the endpoint.
 * @param text     Text.
 * @param max_seq  Tokens allowed; 0 or less for no cap.
 * @return The text, cut when it was too long.
 */

static const char *truncate_tokens(const char *url, const char *text, int64_t max_seq)
{
	HttpResp *resp;
	sp_val *tokens, *body;

	if (max_seq <= 0 || (int64_t)strlen(text) <= max_seq)
		return text;

	resp = sp_http_post_json(endpoint_route(url, "tokenize", true),
				 spv_dict_of("content", spv_str(text), NULL), NULL, ENDPOINT_TIMEOUT);
	if (!resp || resp->status != 200) {
		sp_err_clear();

		return text;
	}

	tokens = spv_get(resp->json(), "tokens");
	sp_err_clear();
	if (!spv_is_list(tokens) || (int64_t)spv_len(tokens) <= max_seq)
		return text;

	resp = sp_http_post_json(endpoint_route(url, "detokenize", true),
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
 * @brief Computes vectors on the embedding endpoint, as the semantics say.
 *
 * The one place a vector is computed on this machine. The prefix is
 * prepended to every text, a text longer than "max_seq_length" tokens is
 * cut, the texts are sent "batch_size" at a time under the name "model",
 * and the vectors are scaled to unit length when "normalize" is true. The
 * endpoint must list the model under that name.
 *
 * @param texts      Texts to embed.
 * @param semantics  Dict as embedding_document_semantics() gives it.
 * @param progress   Whether to report the progress on the terminal.
 * @return One vector per text, in order; NULL with a pending error on
 *         failure.
 * @exception EmbeddingEndpointError when no endpoint is configured, it
 *            cannot be reached, answers an error, does not serve the model,
 *            or returns vectors that do not line up with the texts.
 * @exception KeyboardInterrupt when interrupted between two batches.
 */

VectorStoreVectors *embedding_endpoint_embed(const Strv *texts,
						      const sp_val *semantics, bool progress)
{
	const char *url = embedding_endpoint_url();
	const char *model = spv_as_str(spv_get(semantics, "model"));
	const char *prefix = spv_str_or(spv_get(semantics, "prefix"), "");
	int64_t max_seq = spv_as_int(spv_get(semantics, "max_seq_length"), 0);
	int64_t batch = spv_as_int(spv_get(semantics, "batch_size"), EMBEDDING_BATCH_SIZE);
	bool normalize = spv_truthy(spv_get(semantics, "normalize"));
	VectorStoreVectors *out = SP_NEW(VectorStoreVectors);
	float *data = NULL;
	size_t i, n = texts ? texts->len : 0;

	pin_gpu_once();
	if (!url)
		return static_cast<VectorStoreVectors*>(sp_raise(&EmbeddingEndpointError,
				"no embedding endpoint is configured: set %s, or write its URL in %s",
				EMBEDDING_URL_ENV, embedding_url_conf()));

	if (!model)
		return static_cast<VectorStoreVectors*>(sp_raise(&EmbeddingEndpointError, "no model named for the embedding endpoint"));

	if (n == 0)
		return out;

	if (endpoint_check_model(url, model) < 0)
		return NULL;

	if (batch <= 0)
		batch = EMBEDDING_BATCH_SIZE;

	for (i = 0; i < n; i += (size_t)batch) {
		size_t end = i + (size_t)batch < n ? i + (size_t)batch : n, j;
		sp_val *input = spv_list(), *body, *items, *item;
		HttpResp *resp;

		if (sp_check_interrupt() < 0)
			return NULL;

		for (j = i; j < end; j++)
			spv_append(input, spv_str(truncate_tokens(
					url, sp_cat(prefix, texts->items[j] ? texts->items[j] : "", NULL),
					max_seq)));

		resp = sp_http_post_json(endpoint_route(url, "embeddings", false),
					 spv_dict_of("model", spv_str(model), "input", input,
						     "encoding_format", spv_str("float"), NULL),
					 NULL, ENDPOINT_TIMEOUT);
		if (!resp) {
			if (sp_err_is(&KeyboardInterrupt))
				return NULL;

			return static_cast<VectorStoreVectors*>(sp_raise(&EmbeddingEndpointError,
					"the embedding endpoint at %s cannot be reached: %s", url,
					sp_err_msg()));
		}

		if (resp->status != 200)
			return static_cast<VectorStoreVectors*>(sp_raise(&EmbeddingEndpointError,
					"the embedding endpoint at %s failed (HTTP %d): %s", url,
					resp->status, sp_cpslice(resp->body, 0, 200)));

		body = resp->json();
		sp_err_clear();
		items = spv_get(body, "data");
		if (spv_len(items) != end - i)
			return static_cast<VectorStoreVectors*>(sp_raise(&EmbeddingEndpointError,
					"the embedding endpoint at %s returned %zu vectors for %zu texts",
					url, spv_len(items), end - i));

		for (j = 0; j < end - i; j++) {
			sp_val *vec;
			size_t k, dim;
			double norm = 0;
			float *dst;

			item = spv_at(items, (int64_t)j);
			if (spv_has(item, "index"))
				item = NULL;

			/* The response may list its vectors in any order: "index" places them. */

			SPV_LIST_FOREACH(items, vec) {
				if (spv_get_int(vec, "index", -1) == (int64_t)j) {
					item = vec;
					break;
				}
			}

			if (!item)
				item = spv_at(items, (int64_t)j);

			vec = spv_get(item, "embedding");
			dim = spv_len(vec);
			if (!spv_is_list(vec) || dim == 0 || (out->dim && dim != out->dim))
				return static_cast<VectorStoreVectors*>(sp_raise(&EmbeddingEndpointError,
						"the embedding endpoint at %s returned a malformed vector",
						url));

			if (!data) {
				out->dim = dim;
				data = static_cast<float*>(sp_alloc_atomic(n * dim * sizeof(float)));
			}

			dst = data + (i + j) * dim;
			for (k = 0; k < dim; k++) {
				dst[k] = (float)spv_as_float(spv_at(vec, (int64_t)k), 0);
				norm += (double)dst[k] * dst[k];
			}

			if (normalize && norm > 0) {
				float scale = (float)(1.0 / sqrt(norm));

				for (k = 0; k < dim; k++)
					dst[k] *= scale;
			}
		}

		if (progress) {
			printf("  embedded %zu/%zu\r", end, n);
			fflush(stdout);
		}
	}

	if (progress)
		printf("\n");

	out->data = data;
	out->count = n;

	return out;
}

/**
 * @brief Gives the ssh destination indexing is offloaded to.
 *
 * SPEAR_EMBED_REMOTE wins when it is set, even empty, which disables the
 * offload here; else the first line of embedding_remote_conf(). Queries are
 * never sent there.
 *
 * @return The destination; NULL when none is configured.
 */

const char *embedding_remote_target(void)
{
	char *text;
	Strv *lines;

	if (sp_env_has("SPEAR_EMBED_REMOTE")) {
		char *v = sp_strip(sp_env_get("SPEAR_EMBED_REMOTE", ""));

		return sp_empty(v) ? NULL : v;
	}

	text = read_conf(embedding_remote_conf());
	if (text) {
		lines = sp_splitlines(text, false);
		text = const_cast<char*>(lines->len ? sp_strip(lines->items[0]) : "");

		return sp_empty(text) ? NULL : text;
	}

	return NULL;
}

/**
 * @brief Gives the extra ssh options of the offload.
 *
 * @return The words of SPEAR_EMBED_REMOTE_SSH_OPTS when it is set; else
 *         those of embedding_remote_conf() after its first line, with the
 *         environment variables expanded; else an empty vector.
 */

Strv *embedding_remote_ssh_opts(void)
{
	char *text, *nl;

	if (sp_env_has("SPEAR_EMBED_REMOTE_SSH_OPTS"))
		return sp_split(sp_env_get("SPEAR_EMBED_REMOTE_SSH_OPTS", ""), NULL);

	text = read_conf(embedding_remote_conf());
	if (text) {
		nl = strchr(text, '\n');

		return sp_split(sp_path_expandvars(nl ? nl + 1 : ""), NULL);
	}

	return Strv::create();
}

/**
 * @brief Gives the ssh command line that reaches the offload host.
 *
 * The keepalive matters when this machine sleeps mid-batch: the host drops
 * the session, and without it ssh would wait for a peer that is gone, past
 * the batch's timeout, whose clock stops during the sleep.
 *
 * @param target  user@host of the offload.
 * @return ssh, its options, then the target: the remote command is the
 *         caller's to push.
 */

Strv *embedding_remote_ssh(const char *target)
{
	Strv *ssh = Strv::of("ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=15",
			     "-o", "ServerAliveInterval=15", "-o", "ServerAliveCountMax=4", NULL);

	ssh->extend(embedding_remote_ssh_opts());
	ssh->push(target);

	return ssh;
}

/**
 * @brief Gives the worker command to run on the remote host.
 *
 * SPEAR_EMBED_REMOTE_CMD, else the lines of embedding_remote_cmd_conf()
 * that are neither blank nor comments, split as a shell would. There is no
 * built-in default: where the worker lives is a property of the host.
 *
 * @return The argument vector; NULL without a pending error when nothing is
 *         configured, NULL with a pending error on failure.
 * @exception ValueError when the command has an unbalanced quote.
 */

Strv *embedding_remote_command(void)
{
	const char *raw = sp_env_get("SPEAR_EMBED_REMOTE_CMD", NULL);
	Strv *argv;

	if (!raw) {
		char *text = read_conf(embedding_remote_cmd_conf());

		if (text) {
			Strv *lines = sp_splitlines(text, true);
			Buf *b = Buf::create();
			size_t i;

			for (i = 0; i < lines->len; i++) {
				const char *line = lines->items[i];

				if (!sp_empty(sp_strip(line)) && !sp_startswith(sp_lstrip(line), "#"))
					b->add(line);
			}

			raw = b->str();
		}
	}

	if (!raw || sp_empty(sp_strip(raw)))
		return NULL;

	argv = sp_shlex_split(raw);
	if (!argv || argv->len == 0)
		return NULL;

	return argv;
}

/**
 * @brief Quotes one argument so that the remote login shell reads it as one word.
 *
 * ssh joins its command arguments with spaces and hands the result to a
 * shell, so everything is quoted. A leading "~/" names a path in the remote
 * account: it becomes an expansion that survives the quoting.
 *
 * @param word  Argument.
 * @return The quoted word.
 */

static char *remote_word(const char *word)
{
	if (!strcmp(word, "~"))
		return sp_strdup("\"$HOME\"");

	if (sp_startswith(word, "~/"))
		return sp_cat("\"$HOME\"/", sp_shlex_quote(word + 2), NULL);

	return sp_shlex_quote(word);
}

/**
 * @brief Gathers everything the encoding of a corpus text needs.
 *
 * The answer to "what does this collection mean": the same values travel to
 * the remote worker and are applied on the endpoint here, so the two cannot
 * drift.
 *
 * @param model       Model identifier.
 * @param batch_size  Texts per batch.
 * @return A dict with, in this order, "model", "prefix" (the document
 *         prefix), "max_seq_length" (EMBEDDING_MAX_SEQ), "normalize" (true),
 *         "batch_size" and "trust_remote_code"; NULL with a pending error
 *         on failure.
 * @exception KeyError when the registry does not have the model.
 */

sp_val *embedding_document_semantics(const char *model, int64_t batch_size)
{
	const EmbeddingModel *m = model_get(model);

	if (!m)
		return NULL;

	return spv_dict_of("model", spv_str(model),
			   "prefix", spv_str(m->document_prefix),
			   "max_seq_length", spv_int(EMBEDDING_MAX_SEQ),
			   "normalize", spv_bool(true),
			   "batch_size", spv_int(batch_size),
			   "trust_remote_code", spv_bool(m->trust_remote_code), NULL);
}

/**
 * @brief Gives what a failed worker said about its failure, in its own words.
 *
 * @param res  Result of the ssh command.
 * @return "<kind>: <error>" from its header line, else the start of its
 *         error output.
 */

static char *worker_diagnosis(const struct sp_proc_result *res)
{
	const char *nl = static_cast<const char*>(res->out ? memchr(res->out, '\n', res->out_len) : NULL);
	char *head = const_cast<char*>(res->out ? sp_strndup(res->out, nl ? (size_t)(nl - res->out) : res->out_len)
			      : "");
	sp_val *header = NULL;
	char *err;

	if (sp_utf8_valid(head, strlen(head)))
		header = sp_json_loads(head);

	if (!sp_err() && spv_is_dict(header) && spv_has(header, "error"))
		return sp_fmt("%s: %s", spv_to_str(spv_has(header, "kind") ? spv_get(header, "kind")
									  : spv_str("error")),
			      spv_to_str(spv_get(header, "error")));

	sp_err_clear();
	err = sp_cpslice(sp_strip(sp_utf8_replace(res->err ? res->err : "", res->err_len)), 0, 200);

	return sp_empty(err) ? sp_strdup("no diagnosis on stdout or stderr") : err;
}

/**
 * @brief Builds one request for the remote worker.
 *
 * @param texts      Texts to embed.
 * @param semantics  Dict as embedding_document_semantics() gives it.
 * @return The JSON object as bytes: the semantics, then
 *         EMBED_PROTOCOL_VERSION_KEY and "texts".
 */

struct sp_bytes embedding_protocol_request(const Strv *texts, const sp_val *semantics)
{
	sp_val *request = spv_copy(semantics);
	struct sp_bytes out;
	char *text;

	if (!spv_is_dict(request))
		request = spv_dict();

	spv_set(request, EMBED_PROTOCOL_VERSION_KEY, spv_int(EMBED_PROTOCOL_VERSION));
	spv_set(request, "texts", spv_from_strv(texts));
	text = sp_json_dumps(request);
	out.data = (const uint8_t *)text;
	out.len = text ? strlen(text) : 0;

	return out;
}

/**
 * @brief Raises the refusal of a header that is not a worker's.
 *
 * @param target  The ssh destination.
 * @return NULL, with RemoteEmbeddingError pending.
 */

static void *not_a_worker(const char *target)
{
	return sp_raise(&RemoteEmbeddingError,
			"remote embedding on %s returned no protocol header — the command ran, but it "
			"is not a SPEAR embedding worker",
			target);
}

/**
 * @brief Reads the vectors out of a worker's standard output.
 *
 * Refuses a header that is not a worker's, a version that is not ours, a
 * failure status, a body that arrived short and a count that does not line
 * up with the texts sent.
 *
 * @param raw       The worker's output: a JSON header line, then the vectors
 *                  as little-endian float32.
 * @param raw_len   Its length in bytes.
 * @param expected  Number of texts that were sent.
 * @param target    The ssh destination, for the messages.
 * @return The vectors; NULL with a pending error on failure.
 * @exception RemoteEmbeddingError for each of the refusals above.
 */

VectorStoreVectors *embedding_protocol_response(const uint8_t *raw, size_t raw_len,
							 int64_t expected, const char *target)
{
	const uint8_t *nl = static_cast<const uint8_t*>(memchr(raw, '\n', raw_len));
	char *head;
	sp_val *header, *version, *count, *dim;
	const uint8_t *body;
	size_t body_len, n;
	VectorStoreVectors *out;
	float *data;

	if (!nl)
		return static_cast<VectorStoreVectors*>(not_a_worker(target));

	head = sp_strndup((const char *)raw, (size_t)(nl - raw));
	if (strlen(head) != (size_t)(nl - raw) || !sp_utf8_valid(head, strlen(head)))
		return static_cast<VectorStoreVectors*>(not_a_worker(target));

	header = sp_json_loads(head);
	if (sp_err()) {
		sp_err_clear();

		return static_cast<VectorStoreVectors*>(not_a_worker(target));
	}

	if (!spv_is_dict(header) || !spv_has(header, EMBED_PROTOCOL_VERSION_KEY))
		return static_cast<VectorStoreVectors*>(not_a_worker(target));

	version = spv_get(header, EMBED_PROTOCOL_VERSION_KEY);
	if (!spv_eq(version, spv_int(EMBED_PROTOCOL_VERSION)))
		return static_cast<VectorStoreVectors*>(sp_raise(&RemoteEmbeddingError,
				"protocol version mismatch with the worker on %s: it speaks version %s "
				"and this client speaks version %d. Deploy them together.",
				target, spv_repr(version), EMBED_PROTOCOL_VERSION));

	if (!spv_eq(spv_get(header, "status"), spv_str("ok")) || !spv_is_str(spv_get(header, "status")))
		return static_cast<VectorStoreVectors*>(sp_raise(&RemoteEmbeddingError, "remote embedding on %s failed (%s): %s", target,
				spv_to_str(spv_has(header, "kind") ? spv_get(header, "kind")
								   : spv_str("error")),
				spv_to_str(spv_has(header, "error") ? spv_get(header, "error") : header)));

	count = spv_get(header, "count");
	dim = spv_get(header, "dim");
	body = nl + 1;
	body_len = raw_len - (size_t)(body - raw);
	/*
	 * A dimension that does not account for the body is as out of protocol as
	 * a short body: refused the same way rather than left to fail while
	 * unpacking.
	 */

	if (!spv_has(header, "byte_count") ||
	    !spv_eq(spv_get(header, "byte_count"), spv_int((int64_t)body_len)) ||
	    spv_is_str(spv_get(header, "byte_count")) || !spv_is_number(count) ||
	    !spv_eq(count, spv_int(expected)) || !spv_is_int(dim) || dim->u.i < 0 ||
	    (size_t)(expected * dim->u.i) * 4 != body_len)
		return static_cast<VectorStoreVectors*>(sp_raise(&RemoteEmbeddingError,
				"remote embedding on %s returned %s vectors of %s dimensions in %zu bytes, "
				"for %lld texts — truncated or out of protocol",
				target, spv_to_str(count), spv_to_str(dim), body_len, (long long)expected));

	n = (size_t)(expected * dim->u.i);
	data = EmbedProtocol::unpack_floats(body, n);

	out = SP_NEW(VectorStoreVectors);
	out->data = data;
	out->count = (size_t)expected;
	out->dim = expected ? (size_t)dim->u.i : 0;

	return out;
}

/**
 * @brief Sends texts to the remote worker and reads their vectors back.
 *
 * One ssh invocation per SPEAR_EMBED_REMOTE_BATCH texts (20000 by default),
 * so memory stays bounded on both ends and a long index reports progress.
 *
 * @param texts       Texts to embed.
 * @param model       Model identifier.
 * @param target      The ssh destination.
 * @param batch_size  Texts per batch on the worker.
 * @param progress    Whether to print the count embedded so far.
 * @return One vector per text, in order; NULL with a pending error on
 *         failure.
 * @exception RemoteEmbeddingError when the worker command is not configured,
 *            ssh cannot be run, the worker exits non-zero or its answer is
 *            refused.
 * @exception KeyError when the registry does not have the model.
 * @exception ValueError when SPEAR_EMBED_REMOTE_BATCH is not a number.
 */

VectorStoreVectors *embedding_embed_remote(const Strv *texts,
						    const char *model, const char *target,
						    int64_t batch_size, bool progress)
{
	Strv *argv = embedding_remote_command(), *words, *ssh;
	const char *step_text;
	int64_t step;
	sp_val *semantics;
	VectorStoreVectors *out = SP_NEW(VectorStoreVectors);
	float *data = NULL;
	size_t i, j, n = texts->len;
	int attempt;

	if (!argv) {
		if (sp_err())
			return NULL;

		return static_cast<VectorStoreVectors*>(sp_raise(&RemoteEmbeddingError,
				"remote embedding is configured for %s, but the worker command is not. "
				"Set SPEAR_EMBED_REMOTE_CMD, or write the command in %s.",
				target, embedding_remote_cmd_conf()));
	}

	words = Strv::create();
	for (i = 0; i < argv->len; i++)
		words->push(remote_word(argv->items[i]));

	ssh = embedding_remote_ssh(target);
	ssh->push(sp_join(" ", words));

	/*
	 * Each invocation loads the model afresh, so a batch must be big enough
	 * to amortise the load.
	 */

	step_text = sp_env_get("SPEAR_EMBED_REMOTE_BATCH", "20000");
	if (!sp_parse_int(sp_strip(step_text), &step))
		return static_cast<VectorStoreVectors*>(sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
				sp_repr(step_text)));

	if (step <= 0)
		return static_cast<VectorStoreVectors*>(sp_raise(&ValueError, "range() arg 3 must not be zero"));

	semantics = embedding_document_semantics(model, batch_size);
	if (!semantics)
		return NULL;

	for (i = 0; i < n; i += (size_t)step) {
		Strv *part = Strv::slice(texts, (int64_t)i, (int64_t)(i + (size_t)step));
		struct sp_bytes payload = embedding_protocol_request(part, semantics);
		struct sp_proc_opts opts = { 0 };
		struct sp_proc_result *res;
		VectorStoreVectors *got;

		opts.input = (const char *)payload.data;
		opts.input_len = payload.len;
		opts.capture_output = true;
		opts.timeout = 1800;

		/*
		 * Exit 255 is ssh's own failure, such as a connection lost while this
		 * machine slept; the worker keeps no state, so the batch is sent again.
		 */

		for (attempt = 1;; attempt++) {
			res = sp_proc_run(ssh, &opts);
			if (!res || res->timed_out || res->returncode != SSH_FAILED ||
			    attempt == REMOTE_ATTEMPTS)
				break;

			fprintf(stderr, "  ssh to %s failed (%s); sending the batch again\n",
				target, worker_diagnosis(res));
			if (sp_sleep(REMOTE_RETRY_PAUSE) < 0)
				return NULL;
		}

		if (res && res->timed_out) {
			sp_proc_raise_timeout(res);
			res = NULL;
		}

		if (!res) {
			if (sp_err_is(&KeyboardInterrupt))
				return NULL;

			return static_cast<VectorStoreVectors*>(sp_raise(&RemoteEmbeddingError,
					"remote embedding on %s could not be run: %s", target,
					sp_err_msg()));
		}

		/*
		 * The worker reports structurally on stdout before it exits; stderr on a
		 * failed ssh is as likely to be the remote shell's complaint.
		 */

		if (res->returncode != 0)
			return static_cast<VectorStoreVectors*>(sp_raise(&RemoteEmbeddingError,
					"remote embedding on %s failed (exit %d): %s", target,
					res->returncode, worker_diagnosis(res)));

		got = embedding_protocol_response((const uint8_t *)res->out, res->out_len,
						  (int64_t)part->len, target);
		if (!got)
			return NULL;

		if (!data && got->count) {
			out->dim = got->dim;
			data = static_cast<float*>(sp_alloc_atomic(n * got->dim * sizeof(float) + 1));
		}

		for (j = 0; j < got->count; j++)
			memcpy(data + (i + j) * out->dim, got->data + j * got->dim,
			       out->dim * sizeof(float));

		if (progress) {
			printf("  embedded %zu/%zu on %s\r", i + (size_t)step < n ? i + (size_t)step : n,
			       n, target);
			fflush(stdout);
		}
	}

	if (progress)
		printf("\n");

	out->data = data;
	out->count = n;

	return out;
}

/**
 * @brief Computes corpus-side vectors.
 *
 * With a remote host configured the texts are embedded there, and a failure
 * is raised rather than recomputed here. Without one they are embedded on
 * the endpoint of this machine.
 *
 * @param texts       Texts to embed.
 * @param model       Model identifier; NULL for the active one.
 * @param batch_size  Texts per batch (EMBEDDING_BATCH_SIZE by default).
 * @param progress    Whether to report the progress on the terminal.
 * @return One vector per text, in order. NULL without a pending error for
 *         EMBEDDING_DEFAULT: the vector store embeds on its own. NULL with a
 *         pending error on failure.
 * @exception RemoteEmbeddingError as embedding_embed_remote().
 * @exception EmbeddingEndpointError as embedding_endpoint_embed().
 * @exception KeyError when the registry does not have the model.
 */

VectorStoreVectors *embedding_embed_documents(const Strv *texts,
						       const char *model, int64_t batch_size,
						       bool progress)
{
	const char *target, *dev;
	sp_val *semantics;
	VectorStoreVectors *v;

	if (!model)
		model = embedding_active_model();

	if (!strcmp(canonical(model), EMBEDDING_DEFAULT))
		return NULL;

	pin_gpu_once();
	target = embedding_remote_target();

	/*
	 * A configured remote embedder is the embedder: computing these vectors
	 * here instead would put two machines' output in one collection. Without
	 * one, embedding on this machine is a valid deployment.
	 */

	if (target) {
		if (texts->len == 0)
			return SP_NEW(VectorStoreVectors);

		return embedding_embed_remote(texts, model, target, batch_size, progress);
	}

	semantics = embedding_document_semantics(model, batch_size);
	if (!semantics)
		return NULL;

	dev = device(true);
	st(model, dev);
	v = embedding_endpoint_embed(texts, semantics, progress);
	if (v)
		mark_loaded(model, dev);

	return v;
}

/**
 * @brief Computes the query-side vector of one text.
 *
 * Never offloaded, whatever the configuration: one sentence per turn costs
 * less to embed here than to send.
 *
 * @param text   The query.
 * @param model  Model identifier; NULL for the active one.
 * @param dim    Receives the number of components.
 * @return The vector, of unit length. NULL without a pending error for
 *         EMBEDDING_DEFAULT. NULL with a pending error on failure.
 * @exception EmbeddingEndpointError as embedding_endpoint_embed().
 * @exception KeyError when the registry does not have the model.
 */

float *embedding_embed_query(const char *text, const char *model, size_t *dim)
{
	const EmbeddingModel *m;
	const char *dev;
	sp_val *semantics;
	VectorStoreVectors *v;

	if (!model)
		model = embedding_active_model();

	if (!strcmp(canonical(model), EMBEDDING_DEFAULT))
		return NULL;

	m = model_get(model);
	if (!m)
		return NULL;

	dev = device(false);
	st(model, dev);
	semantics = spv_dict_of("model", spv_str(model),
				"prefix", spv_str(m->query_prefix),
				"max_seq_length", spv_int(EMBEDDING_MAX_SEQ),
				"normalize", spv_bool(true),
				"batch_size", spv_int(32),
				"trust_remote_code", spv_bool(m->trust_remote_code), NULL);
	v = embedding_endpoint_embed(Strv::of(text ? text : "", NULL), semantics, false);
	if (!v)
		return NULL;

	mark_loaded(model, dev);
	*dim = v->dim;

	return (float *)v->data;
}

/**
 * @brief Creates a collection, stamping the model into its metadata.
 *
 * @param client  Vector store.
 * @param name    Collection name.
 * @param model   Model identifier; NULL for the active one.
 * @return The collection, with the cosine distance and EMBEDDING_MODEL_KEY
 *         in its metadata; NULL with a pending error on failure.
 * @exception InternalError when the collection exists.
 * @exception InvalidArgumentError when the name is refused.
 */

VectorCollection *embedding_create_collection(VectorStore *client,
						      const char *name, const char *model)
{
	if (!model)
		model = embedding_active_model();

	return client->create_collection(name, spv_dict_of(VECTOR_STORE_SPACE_KEY, spv_str("cosine"),
					  EMBEDDING_MODEL_KEY, spv_str(model), NULL));
}

/**
 * @brief Gives the model a collection was indexed with.
 *
 * @param collection  Collection.
 * @return The model stamped in its metadata; EMBEDDING_DEFAULT when the key
 *         is missing or the metadata cannot be read.
 */

const char *embedding_collection_model(const VectorCollection *collection)
{
	sp_val *md, *v;

	if (!collection)
		return EMBEDDING_DEFAULT;

	md = collection->get_metadata();
	if (!spv_has(md, EMBEDDING_MODEL_KEY))
		return EMBEDDING_DEFAULT;

	v = spv_get(md, EMBEDDING_MODEL_KEY);

	return canonical(spv_is_str(v) ? v->u.s : spv_to_str(v));
}

/**
 * @brief Creates a working collection beside `name`, which stays untouched.
 *
 * A crash while indexing therefore leaves the live index intact. A working
 * collection left by an aborted run is deleted first.
 *
 * @param client  Vector store.
 * @param name    Name of the live collection.
 * @param model   Model identifier; NULL for the active one.
 * @return The empty working collection, named `name` followed by
 *         EMBEDDING_STAGING_SUFFIX; NULL with a pending error on failure.
 * @exception InvalidArgumentError when the name is refused.
 */

VectorCollection *embedding_staged_collection(VectorStore *client,
						      const char *name, const char *model)
{
	char *staging = sp_cat(name, EMBEDDING_STAGING_SUFFIX, NULL);

	if (VectorStore::delete_collection(client, staging) < 0)
		sp_err_clear();

	return embedding_create_collection(client, staging, model);
}

/**
 * @brief Swaps the working collection onto its final name.
 *
 * To be called only once indexing has run to completion. The live
 * collection, when there is one, is deleted first.
 *
 * @param client  Vector store.
 * @param name    Name of the live collection.
 * @return The collection, now named `name`; NULL with a pending error on
 *         failure.
 * @exception NotFoundError when there is no working collection.
 */

VectorCollection *embedding_commit_staged(VectorStore *client, const char *name)
{
	VectorCollection *staging =
		VectorStore::get_collection(client, sp_cat(name, EMBEDDING_STAGING_SUFFIX, NULL));

	if (!staging)
		return NULL;

	if (VectorStore::delete_collection(client, name) < 0)
		sp_err_clear();

	if (staging->modify(name, NULL) < 0)
		return NULL;

	return staging;
}

/**
 * @brief Entry point of spear-chat setup embed-check.
 *
 *     spear-chat setup embed-check MODEL LAUNCHER
 *
 * Proves a worker end to end, as the runtime bootstrap does: LAUNCHER gets
 * one short text in MODEL's document semantics over the real protocol, and
 * the answer is printed as "dim <D> count <N>". A failure is one line too:
 * "worker exit <status>: <diagnosis>", or the error. The launcher is given
 * 900 seconds, which covers loading the model on a cold cache.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 when vectors came back, 1 otherwise, 2 on a usage error.
 */

int embedding_check_main(int argc, char **argv)
{
	struct sp_proc_opts opts = { .timeout = 900, .capture_output = true,
				     .raise_timeout = true };
	struct sp_proc_result *done;
	struct sp_bytes request;
	VectorStoreVectors *vectors;
	sp_val *semantics;

	if (sp_app_help(argc, argv,
			"MODEL LAUNCHER\n"
			"\n"
			"Embeds one short text through an embedding worker's launcher and\n"
			"prints the dimension and count of the vectors it answers."))
		return 0;

	if (argc != 3) {
		fprintf(stderr, "usage: %s MODEL LAUNCHER\n", sp_app_prog());

		return 2;
	}

	semantics = embedding_document_semantics(argv[1], 1);
	if (!semantics)
		goto fail;

	request = embedding_protocol_request(Strv::of("a short probe", NULL), semantics);
	opts.input = (const char *)request.data;
	opts.input_len = request.len;
	done = sp_proc_run(Strv::of(argv[2], NULL), &opts);
	if (!done)
		goto fail;

	if (done->returncode != 0) {
		printf("worker exit %d: %s\n", done->returncode, worker_diagnosis(done));

		return 1;
	}

	vectors = embedding_protocol_response((const uint8_t *)done->out, done->out_len, 1,
					      argv[2]);
	if (!vectors)
		goto fail;

	printf("dim %zu count %zu\n", vectors->dim, vectors->count);

	return 0;

fail:
	printf("%s\n", sp_err_format());

	return 1;
}
