/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Encodes texts on this machine. Nothing here knows what retrieval means.
 *
 * Reads one protocol request on the standard input, writes one response on
 * the standard output, exits. See embed/protocol.h for the wire format and
 * for why the semantic fields travel in the request instead of living here.
 *
 * What this worker decides: where the vectors are computed, and nothing
 * else. They come from the OpenAI-compatible /v1/embeddings endpoint
 * (llama-server --embedding) of this host, named by SPEARKA_EMBED_URL.
 *
 *     SPEARKA_EMBED_URL      base URL of the embedding endpoint.
 *     SPEARKA_EMBED_DEVICE   force "cuda" or "cpu". Otherwise cuda when the
 *                          host has a card, else cpu.
 *     SPEARKA_GPU_UUID       pin one card by UUID on a shared host: an index
 *                          changes with the enumeration order, a UUID does
 *                          not.
 *
 * What it does not decide: the model, the prefix, the sequence cap, the
 * normalisation, the batch size. Each arrives in the request and is applied
 * verbatim. There is no registry here, no default prefix and no per-model
 * branch: with one, the two sides could disagree about an encoding while
 * both believing they are right.
 */

#ifndef EMBED_WORKER_H
#define EMBED_WORKER_H

#include <common/sp.h>

class EmbedServer;

/** @brief Name of the executable whose entry point is EmbedServer::main(). */

#define WORKER_PROGRAM "spearka-embed-server"

/** @brief Environment variable naming the embedding endpoint of this host. */

#define WORKER_URL_ENV "SPEARKA_EMBED_URL"

/**
 * @brief A model ready to encode on this machine.
 */

struct worker_encoder {
	const char *model_name;  /**< The identifier the request named. */
	const char *device;      /**< "cuda" or "cpu", as selected. */
	const char *url;         /**< Base URL of the endpoint that serves it. */
	bool trust_remote_code;  /**< As the request stated it. */
	int64_t max_seq_length;  /**< Token window in force; 0 when the endpoint
				  *   states none. */
};

/**
 * @brief The embedding worker of the server: encodes texts on this machine.
 */

class EmbedServer {
public:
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

	static const char *pin_gpu(Map *env);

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

	static const char *select_device(const Map *env, const sp_val *cuda_available);

	/**
	 * @brief Gives the embedding endpoint of this host.
	 *
	 * @param env  Environment (const char * values); NULL for the process's.
	 * @return SPEARKA_EMBED_URL stripped; NULL when it is unset or empty.
	 */

	static const char *endpoint_url(const Map *env);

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

	static struct worker_encoder *load(const char *model_name, const char *device,
					   bool trust_remote_code);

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

	static sp_val *apply_sequence_cap(struct worker_encoder *encoder,
					  const sp_val *max_seq_length);

	/**
	 * @brief Computes the vectors of a request.
	 *
	 * The prefix is prepended to every text, a text longer than the window is
	 * cut, the texts are sent "batch_size" at a time and the vectors are scaled
	 * to unit length when "normalize" is true.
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

	static float *encode(const sp_val *request, const char *device, size_t *count,
			     size_t *dim);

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

	static int run(FILE *in, FILE *out, FILE *err, const char *device);

	/**
	 * @brief Entry point of WORKER_PROGRAM.
	 *
	 * Pins the card, then serves the request on the standard streams.
	 *
	 * @param argc  Argument count.
	 * @param argv  Argument vector; no argument is read.
	 * @return The exit status EmbedServer::run() gives.
	 */

	static int main(int argc, char **argv);
};

#endif
