/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Encodes texts on this machine. Nothing here knows what retrieval means.
 *
 * Reads one protocol request on the standard input, writes one response on
 * the standard output, exits. See embed/protocol.h for the wire format and
 * for why the semantic fields travel in the request instead of living here.
 *
 * What this worker decides: where the vectors are computed, and nothing
 * else. They come from the OpenAI-compatible /v1/embeddings endpoint
 * (llama-server --embedding) of this host, named by SPEAR_EMBED_URL.
 *
 *     SPEAR_EMBED_URL      base URL of the embedding endpoint.
 *     SPEAR_EMBED_DEVICE   force "cuda" or "cpu". Otherwise cuda when the
 *                          host has a card, else cpu.
 *     SPEAR_GPU_UUID       pin one card by UUID on a shared host: an index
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

/** @brief Name of the executable whose entry point is worker_main(). */

#define WORKER_PROGRAM "spear-embed-server"

/** @brief Environment variable naming the embedding endpoint of this host. */

#define WORKER_URL_ENV "SPEAR_EMBED_URL"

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

const char *worker_pin_gpu(struct sp_map *env);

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

const char *worker_select_device(const struct sp_map *env, const sp_val *cuda_available);

/**
 * @brief Gives the embedding endpoint of this host.
 *
 * @param env  Environment (const char * values); NULL for the process's.
 * @return SPEAR_EMBED_URL stripped; NULL when it is unset or empty.
 */

const char *worker_endpoint_url(const struct sp_map *env);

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

sp_val *worker_apply_sequence_cap(struct worker_encoder *encoder, const sp_val *max_seq_length);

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

float *worker_encode(const sp_val *request, const char *device, size_t *count, size_t *dim);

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

int worker_run(FILE *in, FILE *out, FILE *err, const char *device);

/**
 * @brief Entry point of WORKER_PROGRAM.
 *
 * Pins the card, then serves the request on the standard streams.
 *
 * @param argc  Argument count.
 * @param argv  Argument vector; no argument is read.
 * @return The exit status worker_run() gives.
 */

int worker_main(int argc, char **argv);

#endif
