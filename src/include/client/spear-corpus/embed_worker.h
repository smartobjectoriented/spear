/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Embedding worker: reads texts on the standard input, writes vectors on the
 * standard output.
 *
 * Runs on the GPU machine, started over ssh. Deliberately not a daemon: no
 * port to expose on a shared host, no service to supervise, and it dies with
 * the ssh channel.
 *
 * One batch per invocation:
 *     input   JSON: {"model": "...", "texts": [...]}, optionally "batch"
 *     output  the line "<count> <dim>\n", then count * dim raw float32
 * Raw floats rather than JSON numbers, which would cost more to transfer
 * than the GPU saves in compute.
 */

#ifndef SPEAR_CORPUS_EMBED_WORKER_H
#define SPEAR_CORPUS_EMBED_WORKER_H

#include <common/sp.h>

class EmbedWorker;

/** @brief Name of the executable whose entry point is EmbedWorker::main(). */

#define EMBED_WORKER_PROGRAM "spear-corpus embed-worker"

/**
 * @brief The local embedding worker: texts on standard input, vectors on standard output.
 */

class EmbedWorker {
public:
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

	static int main(int argc, char **argv);
};

#endif
