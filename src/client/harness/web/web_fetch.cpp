/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Fetches ONE url and returns it as text.
 *
 * One fixed, read-only operation of the chat process: http and https only,
 * a public destination re-checked at every redirect, a byte cap enforced
 * while the body arrives and a character cap on what comes back.
 */

#include <client/harness/web/web_fetch.h>

#include <errno.h>
#include <iconv.h>
#include <libxml/HTMLparser.h>
#include <libxml/tree.h>
#include <libxml/xpath.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_net.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_url.h>

SP_EXC_DEFINE(FetchRefused, Exception);

static const char *const textual[] = {
	"text/", "application/json", "application/xml", "application/xhtml",
	"application/javascript", "+json", "+xml",
};

/**
 * @brief Builds an empty result: no note, no following pages.
 *
 * @return The result; the caller fills the other fields.
 */

struct fetch_result *fetch_result_new(void)
{
	struct fetch_result *self = SP_NEW(struct fetch_result);

	self->url = "";
	self->final_url = "";
	self->content_type = "";
	self->text = "";
	self->note = "";

	return self;
}

/**
 * @brief The result as the model reads it: a header, then the text.
 *
 * A truncated result names the way forward: the next page range of a PDF,
 * or a more specific page of the site.
 *
 * @param self  The result.
 * @return The rendered text.
 */

char *fetch_result_render(const struct fetch_result *self)
{
	struct sp_strv *head = sp_strv_of(sp_fmt("# %s", self->final_url), NULL);

	if (!sp_streq(self->final_url, self->url))
		sp_strv_push(head, sp_fmt("  (redirected from %s)", self->url));

	sp_strv_push(head, sp_fmt("  %s%s", self->content_type,
				  sp_empty(self->note) ? "" : sp_fmt(" · %s", self->note)));

	/*
	 * Naming the way forward matters here: told only that the answer was
	 * cut, a model re-fetches the same url. Truncation is a property of this
	 * tool, not of the document.
	 */

	if (self->truncated)
		sp_strv_push(head, sp_fmt("  TRUNCATED at %d characters.%s", WEB_FETCH_MAX_CHARS,
					  self->next_pages
						  ? sp_fmt(" Read further with pages=\"%s\".",
							   self->next_pages)
						  : " Fetch a more specific page of the site."));

	return sp_cat(sp_join("\n", head), "\n\n", self->text, NULL);
}

/**
 * @brief Checks that a url is one this module fetches.
 *
 * @param url   The url.
 * @param host  Receives its host name, lower-cased.
 * @return 0; -1 with a pending error.
 * @exception FetchRefused when the url is not http(s) or names no host.
 * @exception ValueError when the url cannot be split.
 */

static int validate(const char *url, const char **host)
{
	struct sp_url *parsed = sp_url_parse(url);

	if (!parsed)
		return -1;

	if (!sp_streq(parsed->scheme, "http") && !sp_streq(parsed->scheme, "https"))
		return SP_RAISE_INT(&FetchRefused,
				    "only http and https are fetched, not '%s' — a local path is "
				    "read with the file tools, not with this one",
				    sp_empty(parsed->scheme) ? url : parsed->scheme);

	*host = sp_url_hostname(parsed);

	if (sp_empty(*host))
		return SP_RAISE_INT(&FetchRefused, "no host in %s", sp_repr(url));

	return 0;
}

/**
 * @brief Resolves a host with the system resolver.
 *
 * @param ctx   Unused.
 * @param host  Host name or address literal.
 * @return Its addresses; NULL with a pending error.
 */

static struct sp_strv *system_resolve(void *ctx, const char *host)
{
	return sp_net_resolve(host, 0);
}

/**
 * @brief Requires every address a host resolves to to be public.
 *
 * Checked per hop, because a redirect is a second destination chosen by the
 * first one.
 *
 * @param host         The host.
 * @param resolve      The resolver.
 * @param resolve_ctx  Its context.
 * @return 0; -1 with a pending error.
 * @exception FetchRefused when the host does not resolve or one of its
 *            addresses is not public.
 * @exception ValueError when the resolver answers something that is no address.
 */

static int require_public(const char *host, web_fetch_resolve_fn resolve, void *resolve_ctx)
{
	struct sp_strv *infos = resolve(resolve_ctx, host);
	size_t i;

	if (!infos) {
		const char *message;

		if (!sp_err_is(&OSError))
			return -1;

		message = sp_err_msg();
		sp_err_clear();

		return SP_RAISE_INT(&FetchRefused, "cannot resolve %s: %s", host, message);
	}

	for (i = 0; i < infos->len; i++) {
		struct sp_ip *address = sp_ip_parse(infos->items[i]);

		if (!address)
			return -1;

		if (!sp_ip_is_global(address) || sp_ip_is_multicast(address))
			return SP_RAISE_INT(&FetchRefused,
					    "%s resolves to %s, which is not a public address. "
					    "fetch_url reaches the internet — not this machine, not "
					    "the LAN it is on, and not the inference server it is "
					    "talking to.",
					    host, sp_ip_str(address));
	}

	return 0;
}

/**
 * @brief The body of a response, and whether the cap cut it short.
 *
 * @param response  The response.
 * @param cap       Most bytes kept.
 * @param capped    Receives whether the cap was reached.
 * @return The body; NULL with a pending error.
 * @exception Whatever the response's read raises.
 */

static struct sp_bytes *read_capped(struct web_fetch_response *response, int64_t cap,
				    bool *capped)
{
	struct sp_bytes *found = SP_NEW(struct sp_bytes);
	uint8_t *data = static_cast<uint8_t*>(sp_alloc_atomic((size_t)cap + 1));
	size_t size = 0;

	*capped = false;

	for (;;) {
		size_t want = (size_t)cap - size < 64 * 1024 ? (size_t)cap - size : 64 * 1024;
		ssize_t got;

		if (!want) {
			if (response->close)
				response->close(response->self);

			*capped = true;
			break;
		}

		got = response->read(response->self, data + size, want);

		if (got < 0)
			return NULL;

		if (!got)
			break;

		size += (size_t)got;

		if (size >= (size_t)cap) {
			if (response->close)
				response->close(response->self);

			*capped = true;
			break;
		}
	}

	data[size] = 0;
	found->data = data;
	found->len = size;

	return found;
}

/**
 * @brief Detaches an element together with the text that follows it.
 *
 * The text up to the next node belongs to the removed element and goes with
 * it.
 *
 * @param node     The element.
 * @param removed  Receives the detached nodes, freed later.
 */

static void remove_with_tail(xmlNodePtr node, struct sp_vec *removed)
{
	xmlNodePtr next = node->next;

	while (next && (next->type == XML_TEXT_NODE || next->type == XML_CDATA_SECTION_NODE)) {
		xmlNodePtr tail = next;

		next = next->next;
		xmlUnlinkNode(tail);
		sp_vec_push(removed, tail);
	}

	xmlUnlinkNode(node);
	sp_vec_push(removed, node);
}

/**
 * @brief The text of an HTML page, without its scripts, styles and drawings.
 *
 * @param data  The page.
 * @return The text; NULL with a pending error.
 * @exception FetchRefused when the page cannot be parsed.
 */

static char *html_to_text(const struct sp_bytes *data)
{
	static const int options = HTML_PARSE_RECOVER | HTML_PARSE_NONET | HTML_PARSE_COMPACT |
				   HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING;
	struct sp_vec *removed = sp_vec_new();
	xmlXPathContextPtr context;
	xmlXPathObjectPtr nodes;
	xmlDocPtr document;
	xmlChar *content;
	char *text;
	int i;

	xmlInitParser();
	document = htmlReadMemory((const char *)data->data, (int)data->len, NULL, NULL, options);

	if (!document || !xmlDocGetRootElement(document)) {
		if (document)
			xmlFreeDoc(document);

		return static_cast<char*>(sp_raise(&FetchRefused, "cannot parse the HTML: Document is empty"));
	}

	/*
	 * Script and style text is not page content; left in, one minified bundle
	 * fills the whole character budget.
	 */

	context = xmlXPathNewContext(document);
	nodes = context ? xmlXPathEvalExpression(
				  BAD_CAST "//script | //style | //noscript | //svg", context)
			: NULL;

	if (nodes && nodes->nodesetval) {
		for (i = 0; i < nodes->nodesetval->nodeNr; i++) {
			xmlNodePtr node = nodes->nodesetval->nodeTab[i];

			if (node->parent)
				remove_with_tail(node, removed);
		}
	}

	if (nodes)
		xmlXPathFreeObject(nodes);

	if (context)
		xmlXPathFreeContext(context);

	content = xmlNodeGetContent(xmlDocGetRootElement(document));
	text = sp_strdup(content ? (const char *)content : "");
	xmlFree(content);

	/* Freed last: a removed node may hold another one that was removed too. */

	for (i = (int)removed->len - 1; i >= 0; i--) {
		xmlNodePtr node = static_cast<xmlNodePtr>(removed->items[i]);

		if (!node->parent)
			xmlFreeNode(node);
	}

	xmlFreeDoc(document);

	return text;
}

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

int web_fetch_parse_pages(const char *pages, int64_t total, int64_t *first, int64_t *last)
{
	struct sp_match *found;
	const char *text, *end;
	int64_t start, stop;

	if (sp_empty(pages)) {
		*first = 1;
		*last = total < WEB_FETCH_MAX_PDF_PAGES ? total : WEB_FETCH_MAX_PDF_PAGES;

		return 0;
	}

	text = sp_strip(pages);
	found = sp_re_fullmatch_p("(\\d+)(?:\\s*-\\s*(\\d+)?)?", 0, text);

	if (!found)
		return SP_RAISE_INT(&FetchRefused,
				    "pages=%s is not a range — use \"61-121\", \"61-\" or \"61\".",
				    sp_repr(pages));

	start = sp_to_int(sp_match_group(found, 1));
	start = start > 1 ? start : 1;

	if (start > total)
		return SP_RAISE_INT(&FetchRefused, "the document has %lld pages; %lld is past the end.",
				    (long long)total, (long long)start);

	end = sp_match_group(found, 2);

	if (!end && sp_endswith(text, "-"))
		stop = total;
	else
		stop = !sp_empty(end) ? sp_to_int(end) : start;

	stop = stop > start ? stop : start;
	stop = stop < total ? stop : total;
	stop = stop < start + WEB_FETCH_MAX_PDF_PAGES - 1 ? stop : start + WEB_FETCH_MAX_PDF_PAGES - 1;
	*first = start;
	*last = stop;

	return 0;
}

/**
 * @brief The text of every page of a PDF, through pdftotext.
 *
 * @param data  The PDF.
 * @return One string per page; NULL with a pending error.
 * @exception FetchRefused when the PDF cannot be read.
 */

static struct sp_strv *pdf_pages(const struct sp_bytes *data)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *done;
	struct sp_strv *pages, *lines;
	char *path = NULL;
	const char *reason;
	int fd = sp_fs_mkstemp("spear-fetch-", ".pdf", NULL, &path);

	if (fd < 0)
		return NULL;

	if (sp_fd_write_all(fd, data->data, data->len) < 0) {
		sp_fd_close(fd);
		sp_fs_unlink(path, true);

		return NULL;
	}

	sp_fd_close(fd);
	opts.capture_output = true;
	opts.text = true;
	opts.errors = SP_PROC_ERRORS_REPLACE;
	done = sp_proc_run(sp_strv_of("pdftotext", "-q", "-enc", "UTF-8", path, "-", NULL), &opts);
	sp_fs_unlink(path, true);
	sp_err_clear();

	if (!done || done->returncode != 0) {
		reason = done ? sp_strip(done->err) : sp_err_msg();
		sp_err_clear();
		lines = sp_splitlines(reason, false);

		return static_cast<struct sp_strv*>(sp_raise(&FetchRefused, "cannot read the PDF: %s",
				lines->len ? lines->items[lines->len - 1] : "pdftotext failed"));
	}

	/* Every page ends with a form feed. */

	pages = sp_split(done->out, "\f");

	if (pages->len && sp_empty(pages->items[pages->len - 1]))
		sp_strv_pop(pages, -1);

	return pages;
}

/**
 * @brief The text of a window of pages of a PDF.
 *
 * @param data       The PDF.
 * @param truncated  The byte cap cut it.
 * @param pages      The page range asked for; NULL for the first window.
 * @param note       Receives which pages were read.
 * @param following  Receives the range that continues, or NULL.
 * @return The text; NULL with a pending error.
 * @exception FetchRefused when the PDF is partial, unreadable, the range is
 *            wrong, or the pages hold no text.
 */

static char *pdf_to_text(const struct sp_bytes *data, bool truncated, const char *pages,
			 const char **note, const char **following)
{
	struct sp_strv *all, *kept;
	int64_t first, last, total, i;
	char *text;

	if (truncated)
		return static_cast<char*>(sp_raise(&FetchRefused,
				"the PDF is larger than the %d MB read cap; a partial PDF cannot be "
				"parsed. Save it instead (save_as=...), which allows %d MB.",
				WEB_FETCH_MAX_BYTES / (1024 * 1024),
				WEB_FETCH_MAX_SAVE_BYTES / (1024 * 1024)));

	all = pdf_pages(data);

	if (!all)
		return NULL;

	total = (int64_t)all->len;

	if (web_fetch_parse_pages(pages, total, &first, &last) < 0)
		return NULL;

	kept = sp_strv_new();

	for (i = first - 1; i < last && i < total; i++)
		sp_strv_push(kept, sp_rstrip_chars(all->items[i], "\n"));

	text = sp_join("\n\n", kept);
	*note = sp_fmt("pages %lld-%lld of %lld", (long long)first, (long long)last,
		       (long long)total);
	*following = last < total ? sp_fmt("%lld-%lld", (long long)(last + 1), (long long)total)
				  : NULL;

	if (sp_empty(sp_strip(text)))
		return static_cast<char*>(sp_raise(&FetchRefused, "%s hold no extractable text — most likely scanned "
					       "images, which this tool does not OCR.",
				*note));

	return text;
}

/**
 * @brief Normalises the whitespace of extracted text.
 *
 * @param text  The text.
 * @return The text with runs of blanks and of blank lines collapsed, stripped.
 */

static char *tidy(const char *text)
{
	char *result = sp_replace(sp_replace(text, "\r\n", "\n"), "\xc2\xa0", " ");

	result = sp_re_sub_p("[ \\t]+", 0, " ", result, 0);
	result = sp_re_sub_p("\\n[ \\t]+", 0, "\n", result, 0);

	return sp_strip(sp_re_sub_p("\\n{3,}", 0, "\n\n", result, 0));
}

/**
 * @brief Decodes bytes in a named charset, replacing what is malformed.
 *
 * @param data      The bytes.
 * @param encoding  The charset.
 * @return The text; NULL with a pending error.
 * @exception LookupError when the charset is unknown.
 */

static char *decode(const struct sp_bytes *data, const char *encoding)
{
	const char *name = sp_replace(sp_lower(encoding), "_", "-");
	struct sp_buf *text;
	iconv_t converter;
	char *in, *out, block[4096];
	size_t in_left;

	if (sp_streq(name, "utf-8") || sp_streq(name, "utf8") || sp_streq(name, "u8"))
		return sp_utf8_replace((const char *)data->data, data->len);

	if (sp_streq(name, "iso-8859-1") || sp_streq(name, "latin-1") ||
	    sp_streq(name, "latin1") || sp_streq(name, "iso8859-1") || sp_streq(name, "l1")) {
		size_t i;

		text = sp_buf_new();

		for (i = 0; i < data->len; i++)
			sp_buf_addcp(text, data->data[i]);

		return sp_buf_str(text);
	}

	converter = iconv_open("UTF-8", encoding);

	if (converter == (iconv_t)-1)
		converter = iconv_open("UTF-8", name);

	if (converter == (iconv_t)-1)
		return static_cast<char*>(sp_raise(&LookupError, "unknown encoding: %s", encoding));

	text = sp_buf_new();
	in = (char *)data->data;
	in_left = data->len;

	while (in_left) {
		size_t out_left = sizeof(block);

		out = block;

		if (iconv(converter, &in, &in_left, &out, &out_left) == (size_t)-1 &&
		    errno != E2BIG) {
			sp_buf_addn(text, block, sizeof(block) - out_left);
			sp_buf_addcp(text, 0xfffd);
			in++;
			in_left--;
			iconv(converter, NULL, NULL, NULL, NULL);
			continue;
		}

		sp_buf_addn(text, block, sizeof(block) - out_left);
	}

	iconv_close(converter);

	return sp_buf_str(text);
}

/**
 * @brief A response header, whatever the case of its name.
 *
 * @param headers  The headers, a dict.
 * @param name     The name.
 * @return The value; NULL when absent.
 */

static const char *header(const sp_val *headers, const char *name)
{
	const char *key;
	sp_val *value;

	SPV_DICT_FOREACH(headers, key, value) {
		if (!strcasecmp(key, name))
			return spv_to_str(value);
	}

	return NULL;
}

/**
 * @brief The body of a real response, read from where the transfer left it.
 */

struct real_body {
	const char *data; /**< The body collected, at most the cap. */
	size_t len;       /**< Its size. */
	size_t pos;       /**< Bytes already read. */
};

/**
 * @brief Reads the next part of a real response's body.
 *
 * @param self  The struct real_body.
 * @param buf   Receives the bytes.
 * @param cap   Most bytes read.
 * @return The number of bytes read; 0 at the end.
 */

static ssize_t real_read(void *self, uint8_t *buf, size_t cap)
{
	struct real_body *body = static_cast<struct real_body*>(self);
	size_t n = body->len - body->pos < cap ? body->len - body->pos : cap;

	memcpy(buf, body->data + body->pos, n);
	body->pos += n;

	return (ssize_t)n;
}

/**
 * @brief The charset a response declares, as an HTTP client derives it.
 *
 * The charset parameter of Content-Type; else ISO-8859-1 for a text type
 * and UTF-8 for JSON.
 *
 * @param headers  The response headers.
 * @return The charset; NULL when none applies.
 */

static const char *declared_encoding(const sp_val *headers)
{
	const char *content_type = header(headers, "Content-Type");
	struct sp_strv *tokens;
	const char *charset = NULL;
	size_t i;

	if (!content_type)
		return NULL;

	tokens = sp_split(content_type, ";");

	for (i = 1; i < tokens->len; i++) {
		const char *param = sp_strip(tokens->items[i]);
		ssize_t equals = sp_find(param, "=");

		if (sp_empty(param) || equals < 0)
			continue;

		if (sp_streq(sp_lower(sp_strip_chars(sp_slice(param, 0, equals), "\"' ")), "charset"))
			charset = sp_strip_chars(sp_slice(param, equals + 1, SP_END), "\"' ");
	}

	content_type = sp_strip(tokens->items[0]);

	if (charset)
		return sp_strip_chars(charset, "'\"");

	if (sp_contains(content_type, "text"))
		return "ISO-8859-1";

	if (sp_contains(content_type, "application/json"))
		return "utf-8";

	return NULL;
}

/**
 * @brief Sends one real GET without following redirects.
 *
 * @param ctx     Points to the byte cap of the body.
 * @param target  The url of this hop.
 * @return The response; NULL with a pending error.
 */

static struct web_fetch_response *real_get(void *ctx, const char *target)
{
	struct sp_http_req *request = sp_http_req_new("GET", target);
	struct web_fetch_response *response;
	struct sp_http_resp *answer;
	struct real_body *body;
	sp_val *headers = spv_dict();
	size_t i;

	sp_http_req_header(request, "User-Agent", WEB_FETCH_USER_AGENT);
	sp_http_req_header(request, "Accept", "*/*");
	request->connect_timeout = WEB_FETCH_TIMEOUT;
	request->read_timeout = WEB_FETCH_TIMEOUT;
	request->max_bytes = (size_t)*(const int64_t *)ctx;
	request->truncate = true;
	request->decompress = true;
	answer = sp_http_request(request);

	if (!answer)
		return NULL;

	for (i = 0; i < answer->headers->len; i++) {
		char *name = NULL, *value = NULL;
		const char *key;
		sp_val *known;
		bool merged = false;

		if (!sp_partition(answer->headers->items[i], ":", &name, &value))
			continue;

		value = sp_strip(value);

		SPV_DICT_FOREACH(headers, key, known) {
			if (!strcasecmp(key, name)) {
				spv_set_str(headers, key, sp_fmt("%s, %s", spv_as_str(known), value));
				merged = true;
				break;
			}
		}

		if (!merged)
			spv_set_str(headers, name, value);
	}

	body = SP_NEW(struct real_body);
	body->data = answer->body;
	body->len = answer->body_len;
	response = SP_NEW(struct web_fetch_response);
	response->status_code = answer->status;
	response->headers = headers;
	response->encoding = declared_encoding(headers);
	response->read = real_read;
	response->self = body;

	return response;
}

/**
 * @brief What one validated, redirect-followed request produced.
 */

struct fetched {
	const char *url;          /**< The url that answered. */
	const char *content_type; /**< Media type without parameters; "" when none. */
	const char *encoding;     /**< Charset of the body. */
	struct sp_bytes *data;    /**< The body, capped. */
	bool capped;              /**< The cap cut the body. */
};

/**
 * @brief The validated, redirect-followed response and its capped body.
 *
 * @param url          The url asked for.
 * @param get          Sends one hop; NULL for a real request.
 * @param get_ctx      Its context.
 * @param resolve      The resolver; NULL for the system's.
 * @param resolve_ctx  Its context.
 * @param cap          Byte cap of the body.
 * @return What was fetched; NULL with a pending error.
 * @exception FetchRefused when a hop is refused, the request fails, there
 *            are too many redirects or the server answers an error.
 */

static struct fetched *request(const char *url, web_fetch_get_fn get, void *get_ctx,
			       web_fetch_resolve_fn resolve, void *resolve_ctx, int64_t cap)
{
	struct fetched *found = SP_NEW(struct fetched);
	struct web_fetch_response *response = NULL;
	const char *current = url, *host, *content_type;
	int64_t *cap_ctx = SP_NEW(int64_t);
	int hop;

	*cap_ctx = cap;

	if (!get) {
		get = real_get;
		get_ctx = cap_ctx;
	}

	if (!resolve)
		resolve = system_resolve;

	for (hop = 0; hop < WEB_FETCH_MAX_REDIRECTS + 1; hop++) {
		const char *location;

		if (validate(current, &host) < 0 || require_public(host, resolve, resolve_ctx) < 0)
			return NULL;

		response = get(get_ctx, current);

		/* Connection, TLS, timeout. */

		if (!response) {
			const char *message;

			if (!sp_err_is(&Exception) || sp_err_is(&KeyboardInterrupt))
				return NULL;

			message = sp_err_msg();
			sp_err_clear();

			return static_cast<struct fetched*>(sp_raise(&FetchRefused, "%s: %s", current, message));
		}

		if (response->status_code != 301 && response->status_code != 302 &&
		    response->status_code != 303 && response->status_code != 307 &&
		    response->status_code != 308)
			break;

		location = header(response->headers, "Location");

		if (sp_empty(location))
			return static_cast<struct fetched*>(sp_raise(&FetchRefused, "%s: %lld with no Location", current,
					(long long)response->status_code));

		current = sp_url_join(current, location);
		response = NULL;
	}

	if (!response)
		return static_cast<struct fetched*>(sp_raise(&FetchRefused, "more than %d redirects from %s",
				WEB_FETCH_MAX_REDIRECTS, url));

	if (response->status_code >= 400)
		return static_cast<struct fetched*>(sp_raise(&FetchRefused, "%s: HTTP %lld", current,
				(long long)response->status_code));

	content_type = header(response->headers, "Content-Type");
	found->content_type = sp_strip(sp_split(content_type ? content_type : "", ";")->items[0]);
	found->data = read_capped(response, cap, &found->capped);

	if (!found->data)
		return NULL;

	found->url = current;
	found->encoding = sp_empty(response->encoding) ? "utf-8" : response->encoding;

	return found;
}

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
						     const struct web_fetch_download_opts *opts)
{
	static const struct web_fetch_download_opts defaults = {};
	struct web_fetch_download_result *result;
	struct fetched *found;

	if (!opts)
		opts = &defaults;

	found = request(url, opts->get, opts->get_ctx, opts->resolve, opts->resolve_ctx,
			WEB_FETCH_MAX_SAVE_BYTES);

	if (!found)
		return NULL;

	if (found->capped)
		return static_cast<struct web_fetch_download_result*>(sp_raise(&FetchRefused, "%s is larger than the %d MB cap. A truncated "
					       "download is a corrupt file, so nothing was written.",
				found->url, WEB_FETCH_MAX_SAVE_BYTES / (1024 * 1024)));

	if (!found->data->len)
		return static_cast<struct web_fetch_download_result*>(sp_raise(&FetchRefused, "%s returned an empty body.", found->url));

	result = SP_NEW(struct web_fetch_download_result);
	result->data = *found->data;
	result->content_type = sp_empty(found->content_type) ? "application/octet-stream"
							     : found->content_type;
	result->final_url = found->url;

	return result;
}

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

struct fetch_result *web_fetch_fetch(const char *url, const struct web_fetch_fetch_opts *opts)
{
	static const struct web_fetch_fetch_opts defaults = {};
	struct fetch_result *result;
	struct fetched *found;
	const char *note = "", *following = NULL;
	char *text;
	int64_t max_chars;
	bool is_textual = false;
	size_t i;

	if (!opts)
		opts = &defaults;

	max_chars = opts->max_chars ? opts->max_chars : WEB_FETCH_MAX_CHARS;
	found = request(url, opts->get, opts->get_ctx, opts->resolve, opts->resolve_ctx,
			WEB_FETCH_MAX_BYTES);

	if (!found)
		return NULL;

	for (i = 0; i < SP_ARRAY_LEN(textual); i++)
		is_textual = is_textual || sp_startswith(found->content_type, textual[i]) ||
			     sp_contains(found->content_type, textual[i]);

	if (sp_streq(found->content_type, "application/pdf") ||
	    sp_endswith(sp_lower(found->url), ".pdf"))
		text = pdf_to_text(found->data, found->capped, opts->pages, &note, &following);
	else if (sp_contains(found->content_type, "html") ||
		 sp_contains(found->content_type, "xhtml"))
		text = html_to_text(found->data);
	else if (sp_empty(found->content_type) || is_textual)
		text = decode(found->data, found->encoding);
	else
		return static_cast<struct fetch_result*>(sp_raise(&FetchRefused,
				"%s is %s, which has no text to return. To put it on disk, pass "
				"save_as=<path>; this tool otherwise reads pages and documents "
				"rather than downloading them.",
				found->url, found->content_type));

	if (!text)
		return NULL;

	text = tidy(text);
	result = fetch_result_new();
	result->url = url;
	result->final_url = found->url;
	result->content_type = sp_empty(found->content_type) ? "unknown" : found->content_type;
	result->text = sp_cpslice(text, 0, max_chars);
	result->truncated = found->capped || (int64_t)sp_cplen(text) > max_chars;
	result->note = note;
	result->next_pages = following;

	return result;
}
