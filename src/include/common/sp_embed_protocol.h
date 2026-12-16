/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The SPEAR embedding wire protocol: the whole contract, in one file.
 *
 * The client decides what an embedding means; the server decides how a
 * machine computes it. The client sends the model, the prefix, the maximum
 * sequence length, the normalisation, the batch size and trust_remote_code;
 * the server decides the device and how the model is served. A server that
 * decided any of the first group would decide retrieval semantics for a
 * collection it does not own.
 *
 * TRANSPORT. One request per process, standard input to standard output,
 * and the process exits. Not a daemon.
 *
 * REQUEST. A single JSON object, then end of input:
 *
 *     {
 *       "spear_embed_protocol": 1,
 *       "model":             "BAAI/bge-m3",   the identifier to load
 *       "texts":             ["...", "..."],  at least one
 *       "prefix":            "passage: ",     prepended to every text, verbatim
 *       "max_seq_length":    1024,            or null for the model's own
 *       "normalize":         true,
 *       "batch_size":        16,
 *       "trust_remote_code": false
 *     }
 *
 * Every field is required, the ones with obvious defaults included: a
 * default here would be the server holding an opinion about semantics.
 *
 * RESPONSE. One JSON header line, then the body:
 *
 *     {"spear_embed_protocol":1,"status":"ok","count":2,"dim":1024,
 *      "dtype":"float32","byte_count":8192}\n
 *     <count * dim little-endian float32>
 *
 * On failure the header line is the whole response and the process exits
 * non-zero:
 *
 *     {"spear_embed_protocol":1,"status":"error","kind":"protocol",
 *      "error":"..."}\n
 *
 * `kind` separates a contract failure from an operational one: "protocol"
 * means the pair disagree and no retry will help, "encoding" means this
 * machine could not do it this time.
 *
 * VERSIONING. `spear_embed_protocol` is present and checked in both
 * directions. A mismatch is refused, naming both numbers; it is never
 * negotiated down.
 *
 * This module depends on nothing but the support library: the contract can
 * be reasoned about and tested on a machine with no model server at all.
 */

#ifndef SP_EMBED_PROTOCOL_H
#define SP_EMBED_PROTOCOL_H

#include <common/sp_core.h>
#include <common/sp_coll.h>
#include <common/sp_str.h>
#include <common/sp_val.h>

class EmbedProtocol;

/**
 * @brief Version of the protocol.
 *
 * Bumped whenever the meaning of any field changes, the addition of an
 * optional field included.
 */

#define EMBED_PROTOCOL_VERSION 1

/** @brief Key carrying the version in a request and in a response header. */

#define EMBED_PROTOCOL_VERSION_KEY "spear_embed_protocol"

/** @brief Element type of the body, little-endian; stated in the header. */

#define EMBED_PROTOCOL_DTYPE "float32"

/** @brief Bytes per element of the body. */

#define EMBED_PROTOCOL_ITEM_SIZE 4

/** @brief Exit status of a request that was answered. */

#define EMBED_PROTOCOL_EXIT_OK 0

/** @brief Exit status of a contract failure. */

#define EMBED_PROTOCOL_EXIT_PROTOCOL 3

/** @brief Exit status of an operational failure. */

#define EMBED_PROTOCOL_EXIT_ENCODING 4

/** @brief `kind` of a contract failure. */

#define EMBED_PROTOCOL_KIND_PROTOCOL "protocol"

/** @brief `kind` of an operational failure. */

#define EMBED_PROTOCOL_KIND_ENCODING "encoding"

/** @brief The request and this worker do not agree. Retrying will not help. */

SP_EXC_DECLARE(ProtocolError);

/** @brief The request was understood and this machine could not satisfy it. */

SP_EXC_DECLARE(EncodingError);

/**
 * @brief The fields of a request, each of them named.
 *
 * Named rather than positional: a call that transposed the prefix and the
 * model would be a valid request and a wrong encoding.
 */

struct embed_request_fields {
	const char *model;            /**< The identifier to load. */
	const Strv *texts;  /**< Texts to encode. */
	const char *prefix;           /**< Prepended to every text, verbatim. */
	const sp_val *max_seq_length; /**< An int, or NULL for the model's own. */
	bool normalize;               /**< Whether the vectors are scaled to unit length. */
	int64_t batch_size;           /**< Texts encoded together. */
	bool trust_remote_code;       /**< Whether the model may run code of its own. */
};

/**
 * @brief The wire format the embedding worker and its clients share: one JSON
 *        request line in, one JSON header line and float32 vectors out.
 */

class EmbedProtocol {
public:
	/**
	 * @brief Gives the `kind` a failure of this type is reported under.
	 *
	 * @param type  ProtocolError or EncodingError.
	 * @return EMBED_PROTOCOL_KIND_PROTOCOL or EMBED_PROTOCOL_KIND_ENCODING; NULL for any
	 *         other type.
	 */

	static const char *error_kind(const struct sp_exc_type *type);

	/**
	 * @brief Gives the exit status of a failure of this type.
	 *
	 * @param type  ProtocolError or EncodingError.
	 * @return EMBED_PROTOCOL_EXIT_PROTOCOL or EMBED_PROTOCOL_EXIT_ENCODING; -1 for any
	 *         other type.
	 */

	static int error_exit_status(const struct sp_exc_type *type);

	/**
	 * @brief Builds a request.
	 *
	 * @param fields  The fields of the request.
	 * @return The JSON object as bytes, with EMBED_PROTOCOL_VERSION_KEY first.
	 */

	static struct sp_bytes encode_request(const struct embed_request_fields *fields);

	/**
	 * @brief Parses and validates a request.
	 *
	 * Every field is a semantic decision the client made, so a field that
	 * arrives malformed stops the encoding instead of being coerced. A bool is
	 * never accepted for a number, nor a number for a bool, and
	 * "max_seq_length" must be present even when null.
	 *
	 * @param raw      The request.
	 * @param raw_len  Its length in bytes.
	 * @return The request as a dict; NULL with a pending error on failure.
	 * @exception ProtocolError when the request is not a JSON object, carries
	 *            no version or another one, misses a field, holds a value of
	 *            the wrong type, or has no text.
	 */

	static sp_val *decode_request(const uint8_t *raw, size_t raw_len);

	/**
	 * @brief Builds the header line of a successful encoding; the body follows it.
	 *
	 * @param count  Number of vectors.
	 * @param dim    Components per vector.
	 * @return The JSON header and its newline, as bytes.
	 */

	static struct sp_bytes encode_response_header(int64_t count, int64_t dim);

	/**
	 * @brief Builds a failure, which is the whole response: there is no body.
	 *
	 * @param message  What went wrong.
	 * @param kind     EMBED_PROTOCOL_KIND_PROTOCOL or EMBED_PROTOCOL_KIND_ENCODING; NULL for
	 *                 the former.
	 * @return The JSON header and its newline, as bytes.
	 */

	static struct sp_bytes encode_error(const char *message, const char *kind);

	/**
	 * @brief Splits a worker's output into its header and its body.
	 *
	 * The client has its own reader, the two programs being deployed apart; this
	 * one serves the worker's tests and the test holding both readers to the
	 * same bytes.
	 *
	 * @param raw      The worker's output.
	 * @param raw_len  Its length in bytes.
	 * @param header   Receives the header dict.
	 * @param body     Receives the body; empty for an error response.
	 * @return 0; -1 with a pending error on failure.
	 * @exception ProtocolError when there is no header line, the header is not
	 *            a JSON object carrying this version, the status is unknown, or
	 *            the body has not the length the header states.
	 */

	static int decode_response(const uint8_t *raw, size_t raw_len, sp_val **header, struct sp_bytes *body);

	/**
	 * @brief Reads the vectors out of a body.
	 *
	 * @param header  Header dict of a successful response.
	 * @param body    Its body.
	 * @param count   Receives the number of vectors.
	 * @param dim     Receives the components per vector.
	 * @return *count * *dim values, one vector after the other; NULL with a
	 *         pending error on failure.
	 * @exception KeyError when the header has no "count" or no "dim".
	 * @exception ValueError when the body has not count * dim elements.
	 */

	static float *unpack_vectors(const sp_val *header, struct sp_bytes body, size_t *count, size_t *dim);

	/**
	 * @brief Reads n little-endian float32 values.
	 *
	 * @param data  At least 4 * n bytes.
	 * @param n     Number of values.
	 * @return The values, in collected memory.
	 */

	static float *unpack_floats(const uint8_t *data, size_t n);
};

#endif
