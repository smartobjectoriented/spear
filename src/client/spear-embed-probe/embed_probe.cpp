/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Encodes one short text through an embedding worker launcher, end to end:
 * the spear-embed-probe program, whose main() ends the file.
 */

#include <client/spear-embed-probe/embed_probe.h>

#include <common/sp_proc.h>
#include <client/retrieval/embedding.h>

/**
 * @brief The last code points of a text, stripped.
 *
 * @param text  The text.
 * @param keep  How many code points to keep at most.
 * @return The tail.
 */

static char *tail(const char *text, int64_t keep)
{
	char *stripped = sp_strip(text);
	int64_t len = (int64_t)sp_cplen(stripped);

	return len > keep ? sp_cpslice(stripped, len - keep, len) : stripped;
}

/**
 * @brief Entry point of spear-embed-probe.
 *
 *     spear-embed-probe MODEL LAUNCHER
 *
 * Sends LAUNCHER one request for MODEL (no prefix, 1024 tokens at most,
 * normalised, a batch of one) and prints "dim <D> count <N>" for the vectors
 * it answers. A failure is one line too: "worker exit <status>: <stderr>" or
 * "worker error: <message>". The launcher is given 900 seconds, which covers
 * loading the model on a cold cache.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return 0 when vectors came back, 1 otherwise, 2 on a usage error.
 */

int EmbedProbe::main(int argc, char **argv)
{
	struct sp_proc_opts opts = { .timeout = 900, .capture_output = true,
				     .raise_timeout = true };
	VectorStoreVectors *vectors;
	struct sp_proc_result *done;
	Strv *texts, *command;
	struct sp_bytes request;
	sp_val *semantics;

	if (argc != 3) {
		fprintf(stderr, "usage: spear-embed-probe MODEL LAUNCHER\n");

		return 2;
	}

	/* The semantics a client of this profile asks for, stated in full. */

	semantics = spv_dict_of("model", spv_str(argv[1]), "prefix", spv_str(""),
				"max_seq_length", spv_int(EMBEDDING_MAX_SEQ),
				"normalize", spv_bool(true), "batch_size", spv_int(1),
				"trust_remote_code", spv_bool(false), NULL);
	texts = Strv::create();
	texts->push("a short probe");
	request = embedding_protocol_request(texts, semantics);

	command = Strv::create();
	command->push(argv[2]);
	opts.input = (const char *)request.data;
	opts.input_len = request.len;
	done = sp_proc_run(command, &opts);
	if (!done)
		goto fail;

	if (done->returncode != 0) {
		printf("worker exit %d: %s\n", done->returncode,
		       tail(sp_utf8_replace(done->err, done->err_len), 200));

		return 1;
	}

	vectors = embedding_protocol_response((const uint8_t *)done->out, done->out_len, 1,
					      argv[2]);
	if (!vectors) {
		if (!sp_err_is(&RemoteEmbeddingError))
			goto fail;

		printf("worker error: %s\n", sp_cpslice(sp_err_msg(), 0, 200));

		return 1;
	}

	printf("dim %zu count %zu\n", vectors->dim, vectors->count);

	return 0;

fail:
	printf("%s\n", sp_err_format());

	return 1;
}

/**
 * @brief Starts spear-embed-probe.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector.
 * @return The exit status.
 */

SP_PROGRAM int main(int argc, char **argv)
{
	sp_init();
	sp_app_init(argc, argv);

	return EmbedProbe::main(argc, argv);
}
