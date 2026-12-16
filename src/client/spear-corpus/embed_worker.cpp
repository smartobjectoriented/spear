/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Embedding worker: reads texts on the standard input, writes vectors on the
 * standard output. Runs on the GPU machine, started over ssh; one batch per
 * invocation.
 */

#include <client/spear-corpus/embed_worker.h>

#include <common/sp_fs.h>
#include <client/retrieval/embedding.h>

/**
 * @brief Entry point of EMBED_WORKER_PROGRAM.
 *
 * Embeds on this machine whatever the offload settings say: SPEAR_EMBED_REMOTE
 * is emptied first, so a stray configuration cannot ship the batch on again,
 * and SPEAR_EMBED_DEVICE defaults to "cuda".
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return 0 on success, 2 when the model resolves to the store's default
 *         embedder, 1 on any other failure.
 */

int EmbedWorker::main(int argc, char **argv)
{
	struct sp_bytes *raw;
	sp_val *req, *batch;
	VectorStoreVectors *vecs;
	size_t i;

	if (sp_app_help(argc, argv,
			"\n"
			"Embeds on this machine the texts of one JSON request read on the\n"
			"standard input ({\"texts\": [...], \"model\": ..., \"batch\": N}) and\n"
			"writes the vectors on the standard output."))
		return 0;

	if (!sp_env_setdefault("SPEAR_EMBED_DEVICE", "cuda"))
		sp_err_clear();

	/*
	 * Force local compute here: embedding consults the same offload setting,
	 * so a stray active-embed-remote.conf on this machine would ship the
	 * batch on again.
	 */

	sp_env_set("SPEAR_EMBED_REMOTE", "");
	raw = sp_file_read_all(stdin);
	if (!raw)
		goto fail;

	req = sp_json_loads(sp_strndup((const char *)raw->data, raw->len));
	if (sp_err())
		goto fail;

	if (!spv_has(req, "texts")) {
		sp_raise(&KeyError, "'texts'");
		goto fail;
	}

	batch = spv_has(req, "batch") ? spv_get(req, "batch") : spv_int(16);
	vecs = embedding_embed_documents(spv_to_strv(spv_get(req, "texts")),
					 spv_as_str(spv_get(req, "model")),
					 spv_as_int(batch, 16), false);
	if (!vecs) {
		if (sp_err())
			goto fail;

		fprintf(stderr, "remote worker: model resolves to " EMBEDDING_DEFAULT "\n");

		return 2;
	}

	/* An empty batch has no vector to take a dimension from: it is "0 0". */

	printf("%zu %zu\n", vecs->count, vecs->count ? vecs->dim : 0);
	fflush(stdout);
	for (i = 0; i < vecs->count * vecs->dim; i++)
		fwrite(&vecs->data[i], sizeof(float), 1, stdout);

	fflush(stdout);

	return 0;

fail:
	fprintf(stderr, "%s\n", sp_err_format());

	return 1;
}

