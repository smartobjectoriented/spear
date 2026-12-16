/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The SPEAR embedding wire protocol: building and validating requests and
 * responses. The format and the reasons behind it are in embed/protocol.h.
 */

#include <common/sp_embed_protocol.h>

SP_EXC_DEFINE(ProtocolError, Exception);
SP_EXC_DEFINE(EncodingError, Exception);

/**
 * @brief Gives the `kind` a failure of this type is reported under.
 *
 * @param type  ProtocolError or EncodingError.
 * @return EMBED_PROTOCOL_KIND_PROTOCOL or EMBED_PROTOCOL_KIND_ENCODING; NULL for any
 *         other type.
 */

const char *EmbedProtocol::error_kind(const struct sp_exc_type *type)
{
	if (type == &ProtocolError)
		return EMBED_PROTOCOL_KIND_PROTOCOL;

	if (type == &EncodingError)
		return EMBED_PROTOCOL_KIND_ENCODING;

	return NULL;
}

/**
 * @brief Gives the exit status of a failure of this type.
 *
 * @param type  ProtocolError or EncodingError.
 * @return EMBED_PROTOCOL_EXIT_PROTOCOL or EMBED_PROTOCOL_EXIT_ENCODING; -1 for any
 *         other type.
 */

int EmbedProtocol::error_exit_status(const struct sp_exc_type *type)
{
	if (type == &ProtocolError)
		return EMBED_PROTOCOL_EXIT_PROTOCOL;

	if (type == &EncodingError)
		return EMBED_PROTOCOL_EXIT_ENCODING;

	return -1;
}

/**
 * @brief Names the type of a decoded JSON value.
 *
 * @param v  Value.
 * @return "NoneType", "bool", "int", "float", "str", "list" or "dict".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "NoneType";
	}
}

/**
 * @brief Tests one field of a request against its expected kind.
 *
 * @param request      Request dict.
 * @param field        Field name.
 * @param kind         Expected kind: SPV_STR, SPV_LIST, SPV_BOOL or SPV_INT.
 * @param positive     For SPV_INT: the value must be above 0. For SPV_STR:
 *                     it must not be blank.
 * @param description  What the field must be, for the messages.
 * @return The value; NULL with a pending ProtocolError when it is refused.
 */

static sp_val *require(const sp_val *request, const char *field, enum spv_kind kind,
		       bool positive, const char *description)
{
	sp_val *value;

	if (!spv_has(request, field))
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "request is missing %s", sp_repr(field)));

	value = spv_get(request, field);

	/* A bool is never taken for a number, nor a number for a bool. */

	if (spv_is_bool(value) != (kind == SPV_BOOL) || spv_kind(value) != kind)
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "%s must be %s, got %s", sp_repr(field), description,
				type_name(value)));

	if (positive && ((kind == SPV_INT && value->u.i <= 0) ||
			 (kind == SPV_STR && sp_empty(sp_strip(value->u.s)))))
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "%s is %s", sp_repr(field), description));

	return value;
}

/**
 * @brief Builds a request.
 *
 * @param fields  The fields of the request.
 * @return The JSON object as bytes, with EMBED_PROTOCOL_VERSION_KEY first.
 */

struct sp_bytes EmbedProtocol::encode_request(const struct embed_request_fields *fields)
{
	sp_val *request = spv_dict();
	struct sp_bytes out;
	char *text;

	spv_set(request, EMBED_PROTOCOL_VERSION_KEY, spv_int(EMBED_PROTOCOL_VERSION));
	spv_set(request, "model", spv_str(fields->model));
	spv_set(request, "texts", spv_from_strv(fields->texts));
	spv_set(request, "prefix", spv_str(fields->prefix));
	spv_set(request, "max_seq_length", spv_copy(fields->max_seq_length));
	spv_set(request, "normalize", spv_bool(fields->normalize));
	spv_set(request, "batch_size", spv_int(fields->batch_size));
	spv_set(request, "trust_remote_code", spv_bool(fields->trust_remote_code));
	text = sp_json_dumps(request);
	out.data = (const uint8_t *)text;
	out.len = text ? strlen(text) : 0;

	return out;
}

/**
 * @brief Describes the first malformed UTF-8 sequence of a byte string.
 *
 * @param s  Bytes.
 * @param n  Their number.
 * @return The decoder's message; NULL when the bytes are valid UTF-8.
 */

static char *utf8_error(const uint8_t *s, size_t n)
{
	size_t i = 0;

	while (i < n) {
		uint8_t c = s[i];
		size_t need, k;
		uint8_t lo = 0x80, hi = 0xBF;

		if (c < 0x80) {
			i++;
			continue;
		}

		if (c >= 0xC2 && c <= 0xDF) {
			need = 2;
		} else if (c >= 0xE0 && c <= 0xEF) {
			need = 3;
			lo = c == 0xE0 ? 0xA0 : 0x80;
			hi = c == 0xED ? 0x9F : 0xBF;
		} else if (c >= 0xF0 && c <= 0xF4) {
			need = 4;
			lo = c == 0xF0 ? 0x90 : 0x80;
			hi = c == 0xF4 ? 0x8F : 0xBF;
		} else {
			return sp_fmt("'utf-8' codec can't decode byte 0x%02x in position %zu: invalid "
				      "start byte", c, i);
		}

		for (k = 1; k < need; k++) {
			if (i + k >= n) {
				if (k == 1)
					return sp_fmt("'utf-8' codec can't decode byte 0x%02x in position "
						      "%zu: unexpected end of data", c, i);

				return sp_fmt("'utf-8' codec can't decode bytes in position %zu-%zu: "
					      "unexpected end of data", i, i + k - 1);
			}

			if (s[i + k] < lo || s[i + k] > hi) {
				if (k == 1)
					return sp_fmt("'utf-8' codec can't decode byte 0x%02x in position "
						      "%zu: invalid continuation byte", c, i);

				return sp_fmt("'utf-8' codec can't decode bytes in position %zu-%zu: "
					      "invalid continuation byte", i, i + k - 1);
			}

			lo = 0x80;
			hi = 0xBF;
		}

		i += need;
	}

	return NULL;
}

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

sp_val *EmbedProtocol::decode_request(const uint8_t *raw, size_t raw_len)
{
	char *text, *bad = utf8_error(raw, raw_len);
	sp_val *request, *version, *texts;
	size_t i;

	if (bad)
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "request is not JSON: %s", bad));

	text = sp_strndup((const char *)raw, raw_len);
	request = sp_json_loads(text);
	if (sp_err()) {
		char *msg = sp_strdup(sp_err_msg());

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&ProtocolError, "request is not JSON: %s", msg));
	}

	if (!spv_is_dict(request))
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "request must be a JSON object, got %s",
				type_name(request)));

	if (!spv_has(request, EMBED_PROTOCOL_VERSION_KEY))
		return static_cast<sp_val*>(sp_raise(&ProtocolError,
				"request carries no %s; this worker speaks version %d",
				EMBED_PROTOCOL_VERSION_KEY, EMBED_PROTOCOL_VERSION));

	version = spv_get(request, EMBED_PROTOCOL_VERSION_KEY);
	if (spv_is_str(version) || !spv_eq(version, spv_int(EMBED_PROTOCOL_VERSION)))
		return static_cast<sp_val*>(sp_raise(&ProtocolError,
				"protocol version mismatch: the request is version %s and this worker "
				"speaks version %d. Deploy the worker and the client together.",
				spv_repr(version), EMBED_PROTOCOL_VERSION));

	if (!require(request, "model", SPV_STR, true, "a non-empty string"))
		return NULL;

	texts = require(request, "texts", SPV_LIST, false, "a list of strings");
	if (!texts)
		return NULL;

	if (spv_len(texts) == 0)
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "'texts' is empty; there is nothing to encode"));

	for (i = 0; i < spv_len(texts); i++)
		if (!spv_is_str(spv_at(texts, (int64_t)i)))
			return static_cast<sp_val*>(sp_raise(&ProtocolError, "texts[%zu] must be a string, got %s", i,
					type_name(spv_at(texts, (int64_t)i))));

	if (!require(request, "prefix", SPV_STR, false, "a string") ||
	    !require(request, "normalize", SPV_BOOL, false, "a boolean") ||
	    !require(request, "trust_remote_code", SPV_BOOL, false, "a boolean") ||
	    !require(request, "batch_size", SPV_INT, true, "a positive integer"))
		return NULL;

	/*
	 * Present, but allowed to be null: a request that omits the cap must stop
	 * rather than run on the model's own, much wider window.
	 */

	if (!spv_has(request, "max_seq_length"))
		return static_cast<sp_val*>(sp_raise(&ProtocolError, "request is missing 'max_seq_length'"));

	if (spv_get(request, "max_seq_length") &&
	    !require(request, "max_seq_length", SPV_INT, true, "a positive integer or null"))
		return NULL;

	return request;
}

/**
 * @brief Writes a header dict as one line of bytes.
 *
 * @param header  Header.
 * @return Its JSON text followed by a newline.
 */

static struct sp_bytes header_line(const sp_val *header)
{
	char *text = sp_cat(sp_json_dumps(header), "\n", NULL);
	struct sp_bytes out = { (const uint8_t *)text, strlen(text) };

	return out;
}

/**
 * @brief Builds the header line of a successful encoding; the body follows it.
 *
 * @param count  Number of vectors.
 * @param dim    Components per vector.
 * @return The JSON header and its newline, as bytes.
 */

struct sp_bytes EmbedProtocol::encode_response_header(int64_t count, int64_t dim)
{
	return header_line(spv_dict_of(EMBED_PROTOCOL_VERSION_KEY, spv_int(EMBED_PROTOCOL_VERSION),
				       "status", spv_str("ok"),
				       "count", spv_int(count),
				       "dim", spv_int(dim),
				       "dtype", spv_str(EMBED_PROTOCOL_DTYPE),
				       "byte_count", spv_int(count * dim * EMBED_PROTOCOL_ITEM_SIZE), NULL));
}

/**
 * @brief Builds a failure, which is the whole response: there is no body.
 *
 * @param message  What went wrong.
 * @param kind     EMBED_PROTOCOL_KIND_PROTOCOL or EMBED_PROTOCOL_KIND_ENCODING; NULL for
 *                 the former.
 * @return The JSON header and its newline, as bytes.
 */

struct sp_bytes EmbedProtocol::encode_error(const char *message, const char *kind)
{
	return header_line(spv_dict_of(EMBED_PROTOCOL_VERSION_KEY, spv_int(EMBED_PROTOCOL_VERSION),
				       "status", spv_str("error"),
				       "kind", spv_str(kind ? kind : EMBED_PROTOCOL_KIND_PROTOCOL),
				       "error", spv_str(message ? message : "None"), NULL));
}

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

int EmbedProtocol::decode_response(const uint8_t *raw, size_t raw_len, sp_val **header,
			     struct sp_bytes *body)
{
	const uint8_t *nl = static_cast<const uint8_t*>(memchr(raw, '\n', raw_len));
	char *head;
	sp_val *h, *version, *status, *expected;

	*header = NULL;
	body->data = (const uint8_t *)"";
	body->len = 0;
	if (!nl)
		return SP_RAISE_INT(&ProtocolError, "response has no header line");

	head = sp_strndup((const char *)raw, (size_t)(nl - raw));
	h = utf8_error(raw, (size_t)(nl - raw)) ? NULL : sp_json_loads(head);
	if (sp_err() || utf8_error(raw, (size_t)(nl - raw))) {
		sp_err_clear();

		return SP_RAISE_INT(&ProtocolError, "response header is not JSON");
	}

	if (!spv_is_dict(h) || !spv_has(h, EMBED_PROTOCOL_VERSION_KEY))
		return SP_RAISE_INT(&ProtocolError, "response header carries no %s",
				    EMBED_PROTOCOL_VERSION_KEY);

	version = spv_get(h, EMBED_PROTOCOL_VERSION_KEY);
	if (spv_is_str(version) || !spv_eq(version, spv_int(EMBED_PROTOCOL_VERSION)))
		return SP_RAISE_INT(&ProtocolError,
				    "protocol version mismatch: the response is version %s and this "
				    "reader speaks version %d",
				    spv_repr(version), EMBED_PROTOCOL_VERSION);

	status = spv_get(h, "status");
	if (spv_is_str(status) && !strcmp(status->u.s, "error")) {
		*header = h;

		return 0;
	}

	if (!spv_is_str(status) || strcmp(status->u.s, "ok"))
		return SP_RAISE_INT(&ProtocolError, "unknown response status %s", spv_repr(status));

	expected = spv_get(h, "byte_count");
	if (spv_is_str(expected) ||
	    !spv_eq(expected, spv_int((int64_t)(raw_len - (size_t)(nl + 1 - raw)))))
		return SP_RAISE_INT(&ProtocolError, "response body is %zu bytes, header says %s",
				    raw_len - (size_t)(nl + 1 - raw), spv_to_str(expected));

	*header = h;
	body->data = nl + 1;
	body->len = raw_len - (size_t)(nl + 1 - raw);

	return 0;
}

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

float *EmbedProtocol::unpack_vectors(const sp_val *header, struct sp_bytes body, size_t *count,
			       size_t *dim)
{
	int64_t c, d;
	size_t n;
	float *out;

	if (!spv_has(header, "count"))
		return static_cast<float*>(sp_raise(&KeyError, "'count'"));

	if (!spv_has(header, "dim"))
		return static_cast<float*>(sp_raise(&KeyError, "'dim'"));

	c = spv_as_int(spv_get(header, "count"), -1);
	d = spv_as_int(spv_get(header, "dim"), -1);
	if (c < 0 || d < 0 || (size_t)(c * d) * EMBED_PROTOCOL_ITEM_SIZE != body.len)
		return static_cast<float*>(sp_raise(&ValueError, "unpack requires a buffer of %lld bytes",
				(long long)(c * d * EMBED_PROTOCOL_ITEM_SIZE)));

	n = (size_t)(c * d);
	out = EmbedProtocol::unpack_floats(body.data, n);

	*count = (size_t)c;
	*dim = (size_t)d;

	return out;
}

/**
 * @brief Reads n little-endian float32 values.
 *
 * @param data  At least 4 * n bytes.
 * @param n     Number of values.
 * @return The values, in collected memory.
 */

float *EmbedProtocol::unpack_floats(const uint8_t *data, size_t n)
{
	float *out = static_cast<float*>(sp_alloc_atomic(n * sizeof(float) + 1));
	size_t i;

	for (i = 0; i < n; i++) {
		const uint8_t *p = data + 4 * i;
		uint32_t bits = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
				(uint32_t)p[3] << 24;

		memcpy(&out[i], &bits, sizeof(float));
	}

	return out;
}
