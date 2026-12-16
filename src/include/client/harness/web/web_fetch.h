/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Fetches ONE url and returns it as text.
 *
 * This runs in the chat process, like the search it completes, and not in
 * the sandboxed shell: it is one fixed, read-only operation whose boundary
 * is written here.
 *
 *   - http and https only: a file:// "url" is a local read in disguise.
 *   - the destination must be a PUBLIC address, re-checked at EVERY
 *     redirect: a loopback or private host is not a web request, it is the
 *     model reaching into the network it happens to be running on.
 *   - a byte cap enforced WHILE streaming, because Content-Length is a claim.
 *   - a character cap on what comes back, because the answer is spent from
 *     a bounded context window.
 */

#ifndef HARNESS_WEB_WEB_FETCH_H
#define HARNESS_WEB_WEB_FETCH_H

#include <common/sp.h>

class BufferedWebFetchResponse;
class FetchResult;
class WebFetchResponse;

typedef WebFetchResponse *(*web_fetch_get_fn)(void *ctx, const char *target);

/**
 * @brief Resolves a host name.
 *
 * @param ctx   The caller's context.
 * @param host  Host name or address literal.
 * @return Every address the host resolves to, as text; NULL with a pending
 *         OSError when it does not resolve.
 */

typedef Strv *(*web_fetch_resolve_fn)(void *ctx, const char *host);

/**
 * @brief Sends one GET without following redirects.
 *
 * @param ctx     The caller's context.
 * @param target  Absolute url of this hop.
 * @return The response; NULL with a pending error on a connection, TLS or
 *         timeout failure.
 */

/** Byte cap of a body read into text. */

#define WEB_FETCH_MAX_BYTES (8 * 1024 * 1024)

/** Byte cap of a body saved to disk: a truncated download is a corrupt file. */

#define WEB_FETCH_MAX_SAVE_BYTES (64 * 1024 * 1024)

/** Character cap of the text returned. */

#define WEB_FETCH_MAX_CHARS 40000

/** Most PDF pages read by one call. */

#define WEB_FETCH_MAX_PDF_PAGES 60

/** Most redirects followed from one url. */

#define WEB_FETCH_MAX_REDIRECTS 5

/** Timeout of one request, in seconds. */

#define WEB_FETCH_TIMEOUT 20

/** Named honestly: a fetch that pretends to be a browser cannot explain its refusals. */

#define WEB_FETCH_USER_AGENT "spear/1.0 (RAG assistant; +https://reds.heig-vd.ch)"

/** Refused by this module's own boundary, before or during the request. */

SP_EXC_DECLARE(FetchRefused);

/**
 * @brief One fetched document, as text.
 */

class FetchResult {
public:
	const char *url;          /**< The url asked for. */
	const char *final_url;    /**< The url that answered, after redirects. */
	const char *content_type; /**< Media type without parameters; "unknown" when not given. */
	const char *text;         /**< The text, cut to the character cap. */
	bool truncated;           /**< A byte or character cap cut the text. */
	const char *note;         /**< What part was read, e.g. the PDF pages; "" by default. */
	const char *next_pages;   /**< Range continuing a PDF, e.g. "61-121"; NULL when none. */

	/**
	 * @brief Builds an empty result: no note, no following pages.
	 *
	 * @return The result; the caller fills the other fields.
	 */

	static FetchResult *create();

	/**
	 * @brief The result as the model reads it: a header, then the text.
	 *
	 * A truncated result names the way forward: the next page range of a PDF,
	 * or a more specific page of the site.
	 *
	 * @return The rendered text.
	 */

	char *render() const;
};

/**
 * @brief One HTTP response, before its body is read.
 *
 * What a request function hands back: tests supply their own.
 */

class WebFetchResponse : public Object {
public:
	int64_t status_code;   /**< HTTP status code. */
	const sp_val *headers; /**< Response headers, a dict of strings; names match in any case. */
	const char *encoding;  /**< Charset the response declares; NULL when it declares none. */

	/**
	 * @brief Reads the next part of the body.
	 *
	 * @param buf  Receives the bytes.
	 * @param cap  Most bytes read.
	 * @return The number of bytes read, 0 at the end; -1 with a pending error.
	 */

	virtual ssize_t read(uint8_t *buf, size_t cap) = 0;

	/**
	 * @brief Abandons the rest of the body; nothing to do by default.
	 */

	virtual void close();
};

/**
 * @brief A response whose body is already in memory, read from where the
 *        last read stopped.
 */

class BufferedWebFetchResponse : public WebFetchResponse {
public:
	const char *data; /**< The body. */
	size_t len;       /**< Its size. */
	size_t pos;       /**< Bytes already read. */

	/**
	 * @brief Reads the next part of the body.
	 *
	 * @param buf  Receives the bytes.
	 * @param cap  Most bytes read.
	 * @return The number of bytes read; 0 at the end.
	 */

	ssize_t read(uint8_t *buf, size_t cap) override;
};

/**
 * @brief A 1-based inclusive window of PDF pages from a range.
 *
 * Accepts "61-121", "61-" and "61". Bounded to WEB_FETCH_MAX_PDF_PAGES so
 * one call can never be the whole book, and clamped to what the document
 * has rather than refused.
 *
 * @param pages  The range; NULL or "" selects the first window.
 * @param total  Number of pages in the document.
 * @param first  Receives the first page.
 * @param last   Receives the last page.
 * @return 0 on success; -1 with a pending error on failure.
 * @exception FetchRefused when the text is not a range or starts past the end.
 */

int web_fetch_parse_pages(const char *pages, int64_t total, int64_t *first, int64_t *last);

/**
 * @brief Injection points of web_fetch_download().
 */

struct web_fetch_download_opts {
	web_fetch_get_fn get;         /**< NULL sends a real request. */
	void *get_ctx;                /**< Context passed to get. */
	web_fetch_resolve_fn resolve; /**< NULL uses the system resolver. */
	void *resolve_ctx;            /**< Context passed to resolve. */
};

/**
 * @brief What web_fetch_download() returns.
 */

struct web_fetch_download_result {
	struct sp_bytes data;     /**< The whole body, never empty. */
	const char *content_type; /**< Media type; "application/octet-stream" when not given. */
	const char *final_url;    /**< The url that answered, after redirects. */
};

/**
 * @brief The raw bytes of a url, for saving. Never a partial file.
 *
 * @param url   The url, http or https.
 * @param opts  Injection points; NULL for a real request.
 * @return The download; NULL with a pending error on failure.
 * @exception FetchRefused when the url is not http(s), a hop is not a public
 *            address, the request fails, the server answers an error, the
 *            body is empty or exceeds WEB_FETCH_MAX_SAVE_BYTES.
 */

struct web_fetch_download_result *web_fetch_download(const char *url,
						     const struct web_fetch_download_opts *opts);

/**
 * @brief Options and injection points of web_fetch_fetch().
 */

struct web_fetch_fetch_opts {
	int64_t max_chars;            /**< Character cap; 0 selects WEB_FETCH_MAX_CHARS. */
	const char *pages;            /**< PDF page range; NULL for the first window. */
	web_fetch_get_fn get;         /**< NULL sends a real request. */
	void *get_ctx;                /**< Context passed to get. */
	web_fetch_resolve_fn resolve; /**< NULL uses the system resolver. */
	void *resolve_ctx;            /**< Context passed to resolve. */
};

/**
 * @brief A url as text.
 *
 * HTML is reduced to its text, a PDF to the text of a window of pages, and
 * textual media types are decoded as they are; anything else has no text
 * to return.
 *
 * @param url   The url, http or https.
 * @param opts  Options; NULL for the defaults and a real request.
 * @return The result; NULL with a pending error on failure.
 * @exception FetchRefused when the url is not http(s), a hop is not a public
 *            address, the request fails, the server answers an error, or the
 *            document cannot be parsed or holds no text.
 */

FetchResult *web_fetch_fetch(const char *url, const struct web_fetch_fetch_opts *opts);

#endif
