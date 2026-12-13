/* SPDX-License-Identifier: Apache-2.0 */
/* Checks of the url fetcher against scripted responses and a scripted resolver. */

#include <common/sp_test.h>

#include <client/harness/web/web_fetch.h>

/**
 * @brief A scripted body, read from where the last read stopped.
 */

struct body {
	const char *data;
	size_t len;
	size_t pos;
};

/**
 * @brief Reads the next part of a scripted body.
 *
 * @param self  The struct body.
 * @param buf   Receives the bytes.
 * @param cap   Most bytes read.
 * @return The number of bytes read.
 */

static ssize_t body_read(void *self, uint8_t *buf, size_t cap)
{
	struct body *b = static_cast<struct body*>(self);
	size_t n = b->len - b->pos < cap ? b->len - b->pos : cap;

	memcpy(buf, b->data + b->pos, n);
	b->pos += n;

	return (ssize_t)n;
}

/**
 * @brief Builds a scripted response.
 *
 * @param status        HTTP status.
 * @param name          A header name, or NULL.
 * @param value         Its value.
 * @param data          The body.
 * @param encoding      The declared charset, or NULL.
 * @return The response.
 */

static struct web_fetch_response *reply(int status, const char *name, const char *value,
					const char *data, const char *encoding)
{
	struct web_fetch_response *response = SP_NEW(struct web_fetch_response);
	struct body *b = SP_NEW(struct body);

	b->data = data;
	b->len = strlen(data);
	response->status_code = status;
	response->headers = name ? spv_dict_of(name, spv_str(value), NULL) : spv_dict();
	response->encoding = encoding;
	response->read = body_read;
	response->self = b;

	return response;
}

/**
 * @brief Answers each scripted url.
 *
 * @param ctx     Unused.
 * @param target  The url of the hop.
 * @return The response.
 */

static struct web_fetch_response *get(void *ctx, const char *target)
{
	if (sp_streq(target, "http://a.example/"))
		return reply(302, "Location", "/doc", "", NULL);

	if (sp_streq(target, "http://a.example/doc"))
		return reply(200, "Content-Type", "text/html; charset=utf-8",
			     "<html><head><title>T</title><style>x{}</style></head><body><p>Hello "
			     "<script>evil()</script>tail kept?</p>\n\n\n\n<div>caf\xc3\xa9&nbsp;ok"
			     "</div></body></html>",
			     "utf-8");

	if (sp_streq(target, "http://a.example/t"))
		return reply(200, "content-type", "text/plain", "caf\xe9  x", "ISO-8859-1");

	if (sp_streq(target, "http://a.example/bin"))
		return reply(200, "Content-Type", "image/png", "x", NULL);

	return reply(302, "Location", "http://inner.example/", "", NULL);
}

/**
 * @brief Resolves inner.example to a private address, anything else to a public one.
 *
 * @param ctx   Unused.
 * @param host  The host.
 * @return Its address.
 */

static struct sp_strv *resolve(void *ctx, const char *host)
{
	return sp_strv_of(sp_streq(host, "inner.example") ? "10.0.0.5" : "93.184.216.34", NULL);
}

/**
 * @brief Fetches, refusals and rendering, as the reference produced them.
 */

static void test_fetch(void)
{
	struct web_fetch_fetch_opts opts = { 0 };
	struct fetch_result *result;

	opts.get = get;
	opts.resolve = resolve;
	opts.max_chars = 12;
	result = web_fetch_fetch("http://a.example/", &opts);
	SP_EXPECT(result != NULL);
	SP_EXPECT_STR(fetch_result_render(result),
		      "# http://a.example/doc\n  (redirected from http://a.example/)\n  text/html\n"
		      "  TRUNCATED at 40000 characters. Fetch a more specific page of the site.\n\n"
		      "THello \n\ncaf");
	opts.max_chars = 0;
	result = web_fetch_fetch("http://a.example/", &opts);
	SP_EXPECT_STR(result->text, "THello \n\ncaf\xc3\xa9 ok");

	result = web_fetch_fetch("http://a.example/t", &opts);
	SP_EXPECT_STR(fetch_result_render(result), "# http://a.example/t\n  text/plain\n\ncaf\xc3\xa9 x");

	SP_EXPECT(!web_fetch_fetch("http://a.example/bin", &opts));
	SP_EXPECT_STR(sp_err_msg(), "http://a.example/bin is image/png, which has no text to "
				    "return. To put it on disk, pass save_as=<path>; this tool "
				    "otherwise reads pages and documents rather than downloading them.");
	sp_err_clear();
	SP_EXPECT(!web_fetch_fetch("http://a.example/priv", &opts));
	SP_EXPECT_STR(sp_err_msg(), "inner.example resolves to 10.0.0.5, which is not a public "
				    "address. fetch_url reaches the internet — not this machine, not "
				    "the LAN it is on, and not the inference server it is talking to.");
	sp_err_clear();
	SP_EXPECT(!web_fetch_fetch("file:///etc/passwd", &opts));
	SP_EXPECT_STR(sp_err_msg(), "only http and https are fetched, not 'file' — a local path "
				    "is read with the file tools, not with this one");
	sp_err_clear();
}

/**
 * @brief Page windows of a 121-page document.
 */

static void test_parse_pages(void)
{
	static const struct {
		const char *pages;
		int64_t first, last;
	} cases[] = {
		{ NULL, 1, 60 }, { "5", 5, 5 }, { "61-", 61, 120 }, { "3-2", 3, 3 },
		{ "10 - 20", 10, 20 },
	};
	int64_t first, last;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(cases); i++) {
		SP_EXPECT_INT(web_fetch_parse_pages(cases[i].pages, 121, &first, &last), 0);
		SP_EXPECT_INT(first, cases[i].first);
		SP_EXPECT_INT(last, cases[i].last);
	}

	SP_EXPECT_INT(web_fetch_parse_pages("x", 121, &first, &last), -1);
	SP_EXPECT_STR(sp_err_msg(), "pages='x' is not a range — use \"61-121\", \"61-\" or \"61\".");
	sp_err_clear();
	SP_EXPECT_INT(web_fetch_parse_pages("200", 121, &first, &last), -1);
	SP_EXPECT_STR(sp_err_msg(), "the document has 121 pages; 200 is past the end.");
	sp_err_clear();
}

/**
 * @brief Runs every test of this file.
 *
 * @return 0 when every check passed, 1 otherwise.
 */

int main(void)
{
	sp_init();
	SP_RUN(test_fetch);
	SP_RUN(test_parse_pages);

	return sp_test_report();
}
