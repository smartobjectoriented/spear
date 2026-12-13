/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * Native web search for SPEAR's tool layer.
 *
 * A configured SPEAR_BRAVE_API_KEY selects the official Brave Search API;
 * otherwise the keyless engines are queried on their plain HTML results
 * pages, one engine per attempt. Only absolute http(s) links are kept, and
 * "no results", "provider failure" and "malformed only" stay distinct.
 */

#include <client/harness/web/web_search.h>

#include <libxml/HTMLparser.h>
#include <libxml/tree.h>
#include <libxml/xpath.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_http.h>
#include <common/sp_log.h>
#include <common/sp_re.h>
#include <common/sp_text.h>
#include <common/sp_url.h>

SP_EXC_DEFINE(SearchProviderError, Exception);
SP_EXC_DEFINE(NoUsableSourcesError, SearchProviderError);

/*
 * How a keyless engine fails, by the names its errors are reported under:
 * any failure, and a timeout.
 */

static const struct sp_exc_type DDGSException = { "DDGSException", &Exception };
static const struct sp_exc_type TimeoutException = { "TimeoutException", &DDGSException };

/* Browsers' request headers: the engines answer a bare client with a challenge page. */

#define BROWSER_AGENT "Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0"

/**
 * @brief One keyless engine: where its results page is and how to read it.
 */

struct engine {
	const char *name;        /**< Backend name. */
	const char *search_url;  /**< Results page. */
	const char *cookie;      /**< Cookie header the engine expects; NULL for none. */
	const char *items_xpath; /**< One node per result. */
	const char *title_xpath; /**< Text of the title, from a result. */
	const char *href_xpath;  /**< Link of the result, from a result. */
	const char *body_xpath;  /**< Text of the snippet, from a result. */
};

static const struct engine engines[] = {
	{
		"yandex", "https://yandex.com/search/site/", NULL,
		"//li[contains(@class, 'serp-item')]", ".//h3//text()", ".//h3//a/@href",
		".//div[contains(@class, 'text')]//text()",
	},
	{
		"mojeek", "https://www.mojeek.com/search", "arc=us; lb=en",
		"//ul[contains(@class, 'results')]/li", ".//h2//text()", ".//h2/a/@href",
		".//p[@class='s']//text()",
	},
};

/**
 * @brief The keyless backends, in the order they are tried.
 *
 * @return "yandex", then "mojeek"; not to be modified.
 */

const struct sp_strv *web_search_search_backends(void)
{
	static struct sp_strv *backends;

	if (!backends)
		backends = sp_strv_of("yandex", "mojeek", NULL);

	return backends;
}

/**
 * @brief This module's logger.
 *
 * @return The logger.
 */

static struct sp_logger *logger(void)
{
	return sp_log_get("harness.web.web_search");
}

/**
 * @brief Whether a value is an absolute http(s) URL with a valid hostname.
 *
 * Rejects relative redirect tokens, protocol-relative URLs, credentials,
 * whitespace and control characters, and anything whose target would have
 * to be guessed.
 *
 * @param value  The value.
 * @return true for a usable source URL.
 */

static bool is_absolute_http_url(const sp_val *value)
{
	struct sp_url *parsed;
	const char *url, *scheme, *hostname;
	int port;

	if (!spv_is_str(value))
		return false;

	url = sp_strip(spv_as_str(value));

	if (sp_empty(url))
		return false;

	/* Protocol-relative URLs have no scheme. */

	if (sp_startswith(url, "//"))
		return false;

	parsed = sp_url_split(url);

	if (!parsed) {
		sp_err_clear();

		return false;
	}

	port = sp_url_port(parsed);

	if (sp_err()) {
		sp_err_clear();

		return false;
	}

	if (sp_re_search_p("[\\s\\x00-\\x1f\\x7f]", 0, url))
		return false;

	scheme = sp_lower(parsed->scheme);

	if (!sp_streq(scheme, "http") && !sp_streq(scheme, "https"))
		return false;

	hostname = sp_url_hostname(parsed);

	if (sp_empty(hostname))
		return false;

	if (sp_url_username(parsed) || sp_url_password(parsed))
		return false;

	if (port != -1 && port <= 0)
		return false;

	return true;
}

/**
 * @brief Normalises one provider result.
 *
 * Title and snippet are optional strings, never invented; published is kept
 * only when the provider gives it as a string.
 *
 * @param raw  The provider's result.
 * @return {title, url, snippet[, published]}; NULL when the result is unusable.
 */

static sp_val *clean_result(const sp_val *raw)
{
	const sp_val *href, *title, *snippet, *published;
	sp_val *result;

	if (!spv_is_dict(raw))
		return NULL;

	href = spv_get(raw, "href");

	if (!spv_truthy(href))
		href = spv_get(raw, "url");

	if (!spv_truthy(href))
		href = spv_str("");

	if (!is_absolute_http_url(href))
		return NULL;

	title = spv_get(raw, "title");
	snippet = spv_get(raw, "body");
	published = spv_get(raw, "published");

	if (!spv_truthy(published))
		published = spv_get(raw, "age");

	result = spv_dict_of("title", spv_str(spv_truthy(title) ? sp_strip(spv_to_str(title)) : ""),
			     "url", spv_str(sp_strip(spv_to_str(href))),
			     "snippet",
			     spv_str(spv_truthy(snippet) ? sp_strip(spv_to_str(snippet)) : ""),
			     NULL);

	if (spv_is_str(published) && !sp_empty(sp_strip(spv_as_str(published))))
		spv_set_str(result, "published", sp_strip(spv_as_str(published)));

	return result;
}

/**
 * @brief Collapses results that point at the same URL, exactly.
 *
 * @param results  Cleaned results.
 * @return The first result of each URL, in order.
 */

static sp_val *dedupe(const sp_val *results)
{
	struct sp_set *seen = sp_set_new();
	sp_val *unique = spv_list();
	sp_val *result;

	SPV_LIST_FOREACH(results, result) {
		const char *key = spv_get_str(result, "url");

		if (sp_set_has(seen, key))
			continue;

		sp_set_add(seen, key);
		spv_append(unique, result);
	}

	return unique;
}

/**
 * @brief Summarises the pending error for model-visible text: its type only.
 *
 * Provider messages can carry request URLs, tokens or credential fragments.
 *
 * @return The name of the pending error's type.
 */

static const char *bound_error_text(void)
{
	return sp_err_type() ? sp_err_type()->name : "Exception";
}

/**
 * @brief The name an HTTP client gives a failed exchange.
 *
 * @return The name for the pending transport error.
 */

static const char *transport_error_name(void)
{
	if (sp_err_is(&HTTPTimeoutError))
		return sp_contains(sp_lower(sp_err_msg()), "connect") ? "ConnectTimeout"
								     : "ReadTimeout";

	if (sp_err_is(&HTTPTLSError))
		return "SSLError";

	if (sp_err_is(&HTTPConnectError))
		return "ConnectionError";

	if (sp_err_is(&HTTPError))
		return "RequestException";

	return bound_error_text();
}

/**
 * @brief Queries the official search API.
 *
 * A configured key explicitly selects this provider: the query is never
 * sent elsewhere on failure, and a rate-limited request is not retried.
 *
 * @param query        The query.
 * @param max_results  Most results wanted.
 * @param token        The API key.
 * @return The usable results; NULL with a pending error.
 * @exception SearchProviderError when the API fails or answers something invalid.
 * @exception NoUsableSourcesError when no result has a usable URL.
 */

static sp_val *brave_api(const char *query, int64_t max_results, const char *token)
{
	struct sp_http_req *request;
	struct sp_http_resp *response;
	sp_val *payload, *web, *rows, *row, *cleaned, *usable;
	const char *name;

	request = sp_http_req_new(
		"GET", sp_fmt("%s?%s", WEB_SEARCH_BRAVE_ENDPOINT,
			      sp_url_encode_of("q", query, "count",
					       sp_int_str(max_results < 20 ? max_results : 20),
					       "text_decorations", "false", NULL)));
	sp_http_req_header(request, "Accept", "application/json");
	sp_http_req_header(request, "X-Subscription-Token", token);
	request->connect_timeout = 5;
	request->read_timeout = 10;
	request->max_bytes = WEB_SEARCH_MAX_RESPONSE_BYTES + 1;
	request->truncate = true;
	response = sp_http_request(request);

	if (!response) {
		if (sp_err_is(&KeyboardInterrupt))
			return NULL;

		name = transport_error_name();
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: %s", name));
	}

	if (response->status != 200)
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: HTTP %d", response->status));

	if (response->body_len > WEB_SEARCH_MAX_RESPONSE_BYTES)
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: response too large"));

	if (!sp_utf8_valid(response->body, response->body_len))
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: UnicodeDecodeError"));

	payload = sp_json_loads(response->body);

	if (sp_err()) {
		name = bound_error_text();
		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: %s", name));
	}

	if (!spv_is_dict(payload))
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: invalid response"));

	web = spv_has(payload, "web") ? spv_get(payload, "web") : spv_dict();
	rows = spv_is_dict(web) && spv_has(web, "results") ? spv_get(web, "results") : spv_list();

	if (!spv_is_dict(web) || !spv_is_list(rows))
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "Brave Search API: invalid results"));

	cleaned = spv_list();

	SPV_LIST_FOREACH(rows, row) {
		sp_val *result;

		if (!spv_is_dict(row))
			continue;

		result = clean_result(spv_dict_of("href", spv_get(row, "url"),
						  "title", spv_get(row, "title"),
						  "body", spv_get(row, "description"),
						  "age", spv_get(row, "age"), NULL));

		if (result)
			spv_append(cleaned, result);
	}

	usable = dedupe(cleaned);

	if (spv_len(rows) && !spv_len(usable))
		return static_cast<sp_val*>(sp_raise(&NoUsableSourcesError, "Brave Search API: no usable source URLs"));

	return spv_slice(usable, 0, max_results);
}

/**
 * @brief Whether a code point is a control, format, private-use or surrogate character.
 *
 * @param cp  The code point.
 * @return true for the characters a result's text drops.
 */

static bool is_other(uint32_t cp)
{
	return cp < 0x20 || (cp >= 0x7f && cp < 0xa0) || cp == 0xad ||
	       (cp >= 0x600 && cp <= 0x605) || cp == 0x61c || cp == 0x6dd || cp == 0x70f ||
	       cp == 0x180e || (cp >= 0x200b && cp <= 0x200f) || (cp >= 0x202a && cp <= 0x202e) ||
	       (cp >= 0x2060 && cp <= 0x2064) || (cp >= 0x2066 && cp <= 0x206f) ||
	       (cp >= 0xd800 && cp <= 0xf8ff) || cp == 0xfeff || (cp >= 0xfff9 && cp <= 0xfffb) ||
	       (cp >= 0xf0000);
}

/**
 * @brief Normalises a result's title or snippet.
 *
 * Tags are stripped, entities unescaped, invisible characters removed and
 * whitespace collapsed.
 *
 * @param raw  The extracted text.
 * @return The normalised text.
 */

static char *normalize_text(const char *raw)
{
	struct sp_buf *kept = sp_buf_new();
	const char *p;

	if (sp_empty(raw))
		return sp_strdup("");

	p = sp_html_unescape(sp_re_sub_p("<.*?>", 0, "", raw, 0));

	while (*p) {
		uint32_t cp = sp_utf8_next(&p);

		if (!is_other(cp))
			sp_buf_addcp(kept, cp);
	}

	return sp_join(" ", sp_split(sp_buf_str(kept), NULL));
}

/**
 * @brief Normalises a result's link: unquoted, spaces as "+".
 *
 * @param url  The extracted link.
 * @return The normalised link.
 */

static char *normalize_url(const char *url)
{
	return sp_empty(url) ? sp_strdup("") : sp_replace(sp_url_unquote(url), " ", "+");
}

/**
 * @brief The text an XPath expression selects under a result, words joined by one space.
 *
 * @param context  XPath context of the results page.
 * @param item     The result's node.
 * @param path     The relative expression.
 * @return The text; "" when nothing matches.
 */

static char *select_text(xmlXPathContextPtr context, xmlNodePtr item, const char *path)
{
	struct sp_buf *text = sp_buf_new();
	xmlXPathObjectPtr found;
	int i;

	context->node = item;
	found = xmlXPathEvalExpression(BAD_CAST path, context);

	if (found && found->nodesetval) {
		for (i = 0; i < found->nodesetval->nodeNr; i++) {
			xmlChar *part = xmlXPathCastNodeToString(found->nodesetval->nodeTab[i]);

			sp_buf_add(text, part ? (const char *)part : "");
			xmlFree(part);
		}
	}

	if (found)
		xmlXPathFreeObject(found);

	return sp_join(" ", sp_split(sp_buf_str(text), NULL));
}

/**
 * @brief The results listed on an engine's results page.
 *
 * @param engine    The engine.
 * @param page      The page.
 * @param len       Its size in bytes.
 * @param encoding  Its charset; NULL for UTF-8.
 * @return A list of {title, href, body}, in page order.
 */

static sp_val *extract_results(const struct engine *engine, const char *page, size_t len,
			       const char *encoding)
{
	static const int options = HTML_PARSE_RECOVER | HTML_PARSE_NONET | HTML_PARSE_NOBLANKS |
				   HTML_PARSE_COMPACT | HTML_PARSE_NOERROR | HTML_PARSE_NOWARNING;
	sp_val *results = spv_list();
	xmlXPathContextPtr context;
	xmlXPathObjectPtr items;
	xmlDocPtr document;
	int i;

	xmlInitParser();
	document = htmlReadMemory(page, (int)len, NULL, encoding ? encoding : "UTF-8", options);

	if (!document)
		return results;

	context = xmlXPathNewContext(document);
	items = context ? xmlXPathEvalExpression(BAD_CAST engine->items_xpath, context) : NULL;

	if (items && items->nodesetval) {
		for (i = 0; i < items->nodesetval->nodeNr; i++) {
			xmlNodePtr item = items->nodesetval->nodeTab[i];

			spv_append(results, spv_dict_of(
				"title", spv_str(normalize_text(select_text(context, item,
									     engine->title_xpath))),
				"href", spv_str(normalize_url(select_text(context, item,
									   engine->href_xpath))),
				"body", spv_str(normalize_text(select_text(context, item,
									    engine->body_xpath))),
				NULL));
		}
	}

	if (items)
		xmlXPathFreeObject(items);

	if (context)
		xmlXPathFreeContext(context);

	xmlFreeDoc(document);

	return results;
}

/**
 * @brief Keeps one result per link, the one with the longest snippet, most frequent first.
 *
 * @param results  The results in page order.
 * @return The distinct results.
 */

static sp_val *aggregate(const sp_val *results)
{
	struct sp_map *cache = sp_map_new();
	struct sp_map *counts = sp_map_new();
	struct sp_strv *keys;
	sp_val *result, *ordered = spv_list();
	int64_t best;
	size_t i, j;

	SPV_LIST_FOREACH(results, result) {
		const char *key = spv_get_str(result, "href");
		sp_val *known = static_cast<sp_val*>(sp_map_get(cache, key));
		int64_t *count = static_cast<int64_t*>(sp_map_get(counts, key));

		if (!known || sp_cplen(spv_get_str(result, "body")) >
				      sp_cplen(spv_get_str(known, "body")))
			sp_map_set(cache, key, result);

		if (!count) {
			count = SP_NEW(int64_t);
			sp_map_set(counts, key, count);
		}

		(*count)++;
	}

	/* By descending count; equal counts keep the order they were first seen in. */

	keys = sp_map_keys(counts);
	best = 0;

	for (i = 0; i < keys->len; i++) {
		int64_t count = *(int64_t *)sp_map_get(counts, keys->items[i]);

		best = count > best ? count : best;
	}

	for (; best > 0; best--) {
		for (j = 0; j < keys->len; j++) {
			if (*(int64_t *)sp_map_get(counts, keys->items[j]) == best)
				spv_append(ordered, static_cast<sp_val*>(sp_map_get(cache, keys->items[j])));
		}
	}

	return ordered;
}

/**
 * @brief Whether a text holds one of the query's words.
 *
 * @param text    The text.
 * @param tokens  The query's words, lower-cased.
 * @return true when one of them is a substring of the lower-cased text.
 */

static bool has_any_token(const char *text, const struct sp_strv *tokens)
{
	const char *lower = sp_lower(text);
	size_t i;

	for (i = 0; i < tokens->len; i++) {
		if (sp_contains(lower, tokens->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Orders results by where the query's words appear.
 *
 * Wikipedia first, then results matching in title and snippet, in the title
 * only, in the snippet only, and the rest; Wikimedia category pages go.
 *
 * @param results  The results.
 * @param query    The query.
 * @return The ranked results.
 */

static sp_val *rank(const sp_val *results, const char *query)
{
	struct sp_strv *words = sp_re_split_p("\\W+", 0, sp_lower(query), 0);
	struct sp_strv *tokens = sp_strv_new();
	sp_val *buckets[5], *result, *ranked = spv_list();
	size_t i;

	for (i = 0; i < words->len; i++) {
		if (sp_cplen(words->items[i]) >= 3)
			sp_strv_push(tokens, words->items[i]);
	}

	tokens = sp_strv_unique(tokens);

	for (i = 0; i < SP_ARRAY_LEN(buckets); i++)
		buckets[i] = spv_list();

	SPV_LIST_FOREACH(results, result) {
		const char *title = spv_get_str(result, "title");
		const char *body = spv_get_str(result, "body");
		bool hit_title, hit_body;

		if (sp_contains(title, "Category:") && sp_contains(title, "Wikimedia"))
			continue;

		if (sp_contains(spv_get_str(result, "href"), "wikipedia.org")) {
			spv_append(buckets[0], result);
			continue;
		}

		hit_title = has_any_token(title, tokens);
		hit_body = has_any_token(body, tokens);
		spv_append(buckets[hit_title && hit_body ? 1 : hit_title ? 2 : hit_body ? 3 : 4],
			   result);
	}

	for (i = 0; i < SP_ARRAY_LEN(buckets); i++)
		spv_extend(ranked, buckets[i]);

	return ranked;
}

/**
 * @brief The charset an engine's page declares.
 *
 * @param response  The response.
 * @return The charset parameter of its Content-Type; NULL when none.
 */

static const char *page_charset(const struct sp_http_resp *response)
{
	struct sp_match *found = sp_re_search_p("charset\\s*=\\s*[\"']?([^\"';\\s]+)", SP_RE_I,
						sp_http_resp_header(response, "Content-Type"));

	return sp_match_group(found, 1);
}

/**
 * @brief One attempt on one keyless engine.
 *
 * The engine's results page is fetched and read; an answer that is not a
 * page of results is "No results found.".
 *
 * @param engine       The engine.
 * @param query        The query.
 * @param max_results  Most results wanted.
 * @return The results, never empty; NULL with a pending error.
 * @exception TimeoutException when the engine does not answer in time.
 * @exception DDGSException when the request fails or nothing was found.
 */

static sp_val *engine_search(const struct engine *engine, const char *query, int64_t max_results)
{
	struct sp_http_req *request;
	struct sp_http_resp *response;
	const char *params;
	sp_val *results;

	if (sp_streq(engine->name, "yandex"))
		params = sp_url_encode_of("text", query, "web", "1", "searchid",
					  sp_int_str(1000000 + sp_secrets_randbelow(9000000)), NULL);
	else
		params = sp_url_encode_of("q", query, NULL);

	request = sp_http_req_new("GET", sp_fmt("%s?%s", engine->search_url, params));
	sp_http_req_header(request, "User-Agent", BROWSER_AGENT);
	sp_http_req_header(request, "Accept",
			   "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
	sp_http_req_header(request, "Accept-Language", "en-US,en;q=0.5");

	if (engine->cookie)
		sp_http_req_header(request, "Cookie", engine->cookie);

	request->timeout = WEB_SEARCH_ATTEMPT_TIMEOUT;
	request->follow_redirects = true;
	request->decompress = true;
	response = sp_http_request(request);

	if (!response) {
		const char *message;

		if (sp_err_is(&KeyboardInterrupt))
			return NULL;

		message = sp_err_msg();

		if (sp_err_is(&HTTPTimeoutError)) {
			sp_err_clear();

			return static_cast<sp_val*>(sp_raise(&TimeoutException, "%s", message));
		}

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&DDGSException, "%s", message));
	}

	results = response->status == 200 && response->body_len
			  ? extract_results(engine, response->body, response->body_len,
					    page_charset(response))
			  : spv_list();
	results = rank(aggregate(results), query);

	if (!spv_len(results))
		return static_cast<sp_val*>(sp_raise(&DDGSException, "No results found."));

	return spv_slice(results, 0, max_results);
}

/**
 * @brief Searches the web and returns validated, deduplicated results.
 *
 * "No results" is an answer and returns an empty list; a provider failure
 * or malformed-only results are not, and raise.
 *
 * @param query        The query; NULL or blank returns an empty list.
 * @param max_results  Most results wanted, clamped to 1..20; callers wanting
 *                     the default pass 6.
 * @return A list of dicts with the keys title, url and snippet, and
 *         published when the provider gave a date or age; NULL with a pending
 *         error on failure.
 * @exception SearchProviderError when every bounded attempt failed, or the
 *            search was incomplete and found nothing usable.
 * @exception NoUsableSourcesError when results came back but every URL was
 *            malformed or unusable.
 */

sp_val *web_search_search_web(const char *query, int64_t max_results)
{
	const struct sp_strv *backends = web_search_search_backends();
	struct sp_strv *errors = sp_strv_new();
	bool answered = false, saw_any_raw_results = false;
	const char *token;
	size_t i, j;

	if (!query || sp_empty(sp_strip(query)))
		return spv_list();

	query = sp_strip(query);
	max_results = max_results > 1 ? max_results : 1;
	max_results = max_results < 20 ? max_results : 20;
	token = sp_strip(sp_env_get("SPEAR_BRAVE_API_KEY", ""));

	if (!sp_empty(token))
		return brave_api(query, max_results, token);

	for (i = 0; i < backends->len && i < WEB_SEARCH_MAX_ATTEMPTS; i++) {
		const char *backend = backends->items[i];
		const struct engine *engine = NULL;
		sp_val *results, *raw, *cleaned;

		for (j = 0; j < SP_ARRAY_LEN(engines); j++) {
			if (sp_streq(engines[j].name, backend))
				engine = &engines[j];
		}

		results = engine_search(engine, query, max_results);

		/* Provider errors are opaque. */

		if (!results) {
			const char *kind;

			if (sp_err_is(&KeyboardInterrupt))
				return NULL;

			kind = bound_error_text();
			sp_err_clear();
			sp_logger_warning(logger(), "web search backend %s failed: %s", backend, kind);
			sp_strv_push(errors, sp_fmt("%s: %s", backend, kind));
			continue;
		}

		answered = true;

		if (spv_len(results))
			saw_any_raw_results = true;

		cleaned = spv_list();

		SPV_LIST_FOREACH(results, raw) {
			sp_val *result = clean_result(raw);

			if (result)
				spv_append(cleaned, result);
		}

		if (spv_len(cleaned))
			return spv_slice(dedupe(cleaned), 0, max_results);

		/*
		 * The backend answered but produced no usable results: try the
		 * fallback before declaring emptiness.
		 */

		sp_logger_info(logger(), "web search backend %s returned no usable results", backend);
	}

	/* Every bounded attempt errored: provider failure, not an absence of information. */

	if (!answered)
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "%s", sp_join("; ", errors)));

	if (saw_any_raw_results) {
		if (errors->len)
			return static_cast<sp_val*>(sp_raise(&NoUsableSourcesError,
					"returned only malformed URLs; other attempts also failed: %s",
					sp_join("; ", errors)));

		return static_cast<sp_val*>(sp_raise(&NoUsableSourcesError, "returned only malformed or unusable URLs"));
	}

	if (errors->len)
		return static_cast<sp_val*>(sp_raise(&SearchProviderError, "incomplete search; no usable results; %s",
				sp_join("; ", errors)));

	return spv_list();
}

/**
 * @brief Formats results the way the tool handler and the source display expect.
 *
 * The layout is a contract: a numbered title line, the URL on its own
 * line, the provider's date or age on a separate line when present, then
 * the snippet; results are separated by one empty line.
 *
 * @param results  A list from web_search_search_web().
 * @return The formatted text; "" for an empty list.
 */

char *web_search_format_results(const sp_val *results)
{
	struct sp_strv *out = sp_strv_new();
	sp_val *result;
	int64_t i = 0;

	SPV_LIST_FOREACH(results, result) {
		const sp_val *published = spv_get(result, "published");

		i++;
		sp_strv_push(out, sp_fmt("[%lld] %s\n    %s%s\n    %s", (long long)i,
					 spv_to_str(spv_get(result, "title")),
					 spv_to_str(spv_get(result, "url")),
					 spv_truthy(published)
						 ? sp_fmt("\n    Provider date/age: %s",
							  spv_to_str(published))
						 : "",
					 spv_to_str(spv_get(result, "snippet"))));
	}

	return sp_join("\n\n", out);
}
