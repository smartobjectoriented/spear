/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Controller-side GitHub pull request status and merge adapter.
 *
 * One operator-configured repository only; the token is only ever sent as the
 * Authorization header, and every error message is fixed, sanitized text. A
 * merge is refused unless every precondition holds and is reported from what
 * the pull request is afterwards, never from the API's acceptance alone.
 */

#include <client/harness/github_mr.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <common/sp_url.h>

#define SHA_RE "[0-9a-fA-F]{40}"
#define OWNER_RE "[A-Za-z0-9][A-Za-z0-9-]*"
#define TARGET_BRANCH "main"

SP_EXC_DEFINE(GitHubMRError, Exception);
SP_EXC_DEFINE(GitHubMRConfigError, GitHubMRError);
SP_EXC_DEFINE(GitHubMRAuthError, GitHubMRError);
SP_EXC_DEFINE(GitHubMRDenied, GitHubMRError);
SP_EXC_DEFINE(GitHubMRBlocked, GitHubMRError);

static const char *const mode_values[] = { "safe", "ask", "auto" };

/**
 * @brief Reads a mode from its value, ignoring case and surrounding whitespace.
 *
 * @param value  The mode as text; NULL is not a mode.
 * @param out    Receives the mode on success.
 * @return true on success; false with a pending error otherwise.
 * @exception GitHubMRDenied when the value names no mode.
 */

bool github_mode_parse(const char *value, enum github_mode *out)
{
	const char *text = sp_lower(sp_strip(value ? value : "None"));
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(mode_values); i++) {
		if (sp_streq(text, mode_values[i])) {
			*out = (enum github_mode)i;

			return true;
		}
	}

	sp_raise(&GitHubMRDenied, "unknown execution mode; merge is denied");

	return false;
}

/**
 * @brief Builds a reply.
 *
 * @param status  HTTP status code.
 * @param body    Body bytes; NULL for an empty body.
 * @param len     Number of body bytes.
 * @return The reply.
 */

GithubTransportReply *GithubTransportReply::create(int64_t status, const uint8_t *body, size_t len)
{
	GithubTransportReply *self = SP_NEW(GithubTransportReply);
	uint8_t *copy = static_cast<uint8_t*>(sp_alloc_atomic(len + 1));

	if (!body)
		len = 0;

	if (len)
		memcpy(copy, body, len);

	copy[len] = 0;
	self->status = status;
	self->body.data = copy;
	self->body.len = len;

	return self;
}

/**
 * @brief The reply's body decoded as JSON.
 *
 * An empty body reads as an empty object. A JSON null is NULL without a
 * pending error: test sp_err() to tell it from a failure.
 *
 * @return The decoded value; NULL with a pending error on failure.
 * @exception GitHubMRError when the body is not valid UTF-8 JSON.
 */

sp_val *GithubTransportReply::json() const
{
	const char *text = (const char *)this->body.data;
	sp_val *value;

	if (!this->body.len)
		return spv_dict();

	if (!sp_utf8_valid(text, this->body.len) || memchr(text, 0, this->body.len))
		return static_cast<sp_val*>(sp_raise(&GitHubMRError,
					"the GitHub API returned a response that is not valid JSON"));

	value = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&GitHubMRError,
					"the GitHub API returned a response that is not valid JSON"));
	}

	return value;
}

/**
 * @brief Builds the bare interface, whose request is not implemented.
 *
 * @return A transport with no request function.
 */

GithubMrTransport *GithubMrTransport::create()
{
	return new GithubMrTransport();
}

/**
 * @brief Sends one request through a transport.
 *
 * @param method   HTTP method.
 * @param url      Absolute URL of the request.
 * @param headers  Request headers, a dict of strings.
 * @param body     Request body; NULL when the request has none.
 * @param timeout  Timeout in seconds; callers wanting the default pass
 *                 GITHUB_MR_REQUEST_TIMEOUT_SECONDS.
 * @return The reply; NULL with a pending error on failure.
 * @exception NotImplementedError always: the bare interface sends nothing.
 */

GithubTransportReply *GithubMrTransport::request(const char *method, const char *url,
						 const sp_val *headers,
						 const struct sp_bytes *body, double timeout)
{
	return static_cast<GithubTransportReply*>(sp_raise(&NotImplementedError, "%s", ""));
}

/**
 * @brief Builds the HTTPS transport.
 *
 * @return The transport.
 */

GithubUrllibTransport *GithubUrllibTransport::create()
{
	return new GithubUrllibTransport();
}

/**
 * @brief Sends one request over HTTPS, with a bounded response.
 *
 * An HTTP error status is returned as a reply with an empty body, so the
 * client maps it to its sanitized text; the body is discarded, never
 * returned or logged.
 *
 * @param method   HTTP method.
 * @param url      Absolute URL; must start with "https://".
 * @param headers  Request headers, a dict of strings.
 * @param body     Request body; NULL when the request has none.
 * @param timeout  Timeout in seconds.
 * @return The reply; NULL with a pending error on failure.
 * @exception GitHubMRError when the URL is not HTTPS, the API redirects, the
 *            network fails or the response exceeds GITHUB_MR_MAX_RESPONSE_BYTES.
 */

GithubTransportReply *GithubUrllibTransport::request(const char *method, const char *url,
						     const sp_val *headers, const struct sp_bytes *body,
						     double timeout)
{
	HttpReq *request;
	HttpResp *response;
	const char *name;
	sp_val *value;

	if (!sp_startswith(url, "https://"))
		return static_cast<GithubTransportReply*>(sp_raise(&GitHubMRError, "only HTTPS requests to the GitHub API are allowed"));

	request = HttpReq::create(method, url);

	SPV_DICT_FOREACH(headers, name, value)
		request->header(name, spv_to_str(value));

	if (body) {
		request->body = body->data;
		request->body_len = body->len;
	}

	/* A timeout bounds each wait for the peer, not the whole exchange. */

	request->connect_timeout = timeout;
	request->read_timeout = timeout;
	request->max_bytes = GITHUB_MR_MAX_RESPONSE_BYTES + 1;
	response = sp_http_request(request);

	if (!response) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<GithubTransportReply*>(sp_raise(&GitHubMRError, "network failure while contacting the GitHub API"));
	}

	/* GitHub API calls must never be redirected; refuse instead. */

	if ((response->status == 301 || response->status == 302 || response->status == 303 ||
	     response->status == 307 || response->status == 308) &&
	    (response->header("Location") || response->header("URI")))
		return static_cast<GithubTransportReply*>(sp_raise(&GitHubMRError, "the GitHub API attempted an HTTP redirect; "
								    "redirects are not followed"));

	/*
	 * Surface an error status to the client, which maps it to a sanitized
	 * error; the bounded body is discarded, never returned or logged.
	 */

	if (response->status < 200 || response->status >= 300)
		return GithubTransportReply::create(response->status, NULL, 0);

	if (response->body_len > GITHUB_MR_MAX_RESPONSE_BYTES)
		return static_cast<GithubTransportReply*>(sp_raise(&GitHubMRError, "the GitHub API response exceeds the size limit"));

	return GithubTransportReply::create(response->status, (const uint8_t *)response->body,
					    response->body_len);
}

/**
 * @brief Raises the sanitized error that maps an HTTP status (its code only).
 *
 * @param status  The HTTP status.
 * @return Always NULL, with the error pending.
 * @exception GitHubMRAuthError for 401 and 403.
 * @exception GitHubMRBlocked for 404, 405, 406, 409, 412 and 422.
 * @exception GitHubMRError for any other status.
 */

static void *http_error(int64_t status)
{
	if (status == 401 || status == 403)
		return sp_raise(&GitHubMRAuthError,
				"the GitHub API rejected the configured credentials (HTTP %lld)",
				(long long)status);

	if (status == 404)
		return sp_raise(&GitHubMRBlocked,
				"the configured repository or pull request was not found (HTTP 404)");

	if (status == 405 || status == 406 || status == 409 || status == 412 || status == 422)
		return sp_raise(&GitHubMRBlocked,
				"the GitHub API refused the pull request operation (HTTP %lld)",
				(long long)status);

	return sp_raise(&GitHubMRError, "the GitHub API returned an error (HTTP %lld)",
			(long long)status);
}

/**
 * @brief Whether a value is an integer and not a boolean.
 *
 * @param value  The value.
 * @return true for an int.
 */

static bool is_int(const sp_val *value)
{
	return spv_is_int(value) && !spv_is_bool(value);
}

/**
 * @brief Whether a value is exactly the boolean given.
 *
 * @param value  The value.
 * @param what   The boolean.
 * @return true for that boolean, false for anything else.
 */

static bool is_bool(const sp_val *value, bool what)
{
	return spv_is_bool(value) && spv_truthy(value) == what;
}

/**
 * @brief Checks a pull request number.
 *
 * @param number  The number.
 * @return The number; -1 with a pending error.
 * @exception ValueError when it is not an integer of at least 1.
 */

static int64_t validate_number(const sp_val *number)
{
	if (!is_int(number) || spv_as_int(number, 0) < 1) {
		sp_raise(&ValueError, "the pull request number must be a positive integer");

		return -1;
	}

	return spv_as_int(number, 0);
}

/**
 * @brief Checks an expected head SHA.
 *
 * @param sha  The SHA; NULL is not a string.
 * @return The SHA in lower case; NULL with a pending error.
 * @exception ValueError when it is not 40 hexadecimal digits.
 */

static const char *validate_sha(const char *sha)
{
	if (!sha || !Re::fullmatch_p(SHA_RE, 0, sha))
		return static_cast<const char*>(sp_raise(&ValueError, "the expected pull request SHA must be a full "
							     "40-character hex string"));

	return sp_lower(sha);
}

/**
 * @brief One API string on its way to the model or the audit trail.
 *
 * Control characters become spaces so a field cannot carry escape sequences
 * into the terminal, and the result is length-bounded.
 *
 * @param value  The value; NULL is None.
 * @param limit  Most characters kept.
 * @return The text, stripped; NULL for None or blank text.
 */

static const char *safe_str_limit(const sp_val *value, int64_t limit)
{
	char *text;

	if (!spv_is_str(value))
		return NULL;

	text = Re::sub_p("[\\x00-\\x1f\\x7f]", 0, " ", spv_to_str(value), 0);
	text = sp_strip(sp_cpslice(text, 0, limit));

	return sp_empty(text) ? NULL : text;
}

/**
 * @brief safe_str_limit() with the usual bound of 200 characters.
 *
 * @param value  The value.
 * @return The text; NULL for None or blank text.
 */

static const char *safe_str(const sp_val *value)
{
	return safe_str_limit(value, 200);
}

/**
 * @brief A value that is a full SHA, in lower case.
 *
 * @param value  The value.
 * @return The SHA; NULL for anything else.
 */

static const char *safe_sha(const sp_val *value)
{
	if (spv_is_str(value) && Re::fullmatch_p(SHA_RE, 0, spv_as_str(value)))
		return sp_lower(spv_as_str(value));

	return NULL;
}

/**
 * @brief A field when it is a boolean, else None.
 *
 * @param value  The field.
 * @return The field, or NULL.
 */

static sp_val *bool_or_none(const sp_val *value)
{
	return spv_is_bool(value) ? spv_copy(value) : NULL;
}

/**
 * @brief An optional string as a value: None for NULL.
 *
 * @param text  The string, or NULL.
 * @return The value.
 */

static sp_val *optional(const char *text)
{
	return text ? spv_str(text) : NULL;
}

/**
 * @brief Applies the session gates of a merge.
 *
 * @param mode                The session mode as text; NULL is "safe".
 * @param operator_confirmed  The operator confirmed the merge.
 * @param capability          The dedicated merge capability is granted.
 * @param no_network          The session has no network access.
 * @return 0; -1 with a pending error.
 * @exception GitHubMRDenied when a gate refuses.
 */

static int authorize_merge(const char *mode, bool operator_confirmed, bool capability,
			   bool no_network)
{
	enum github_mode parsed;

	if (!github_mode_parse(mode ? mode : "safe", &parsed))
		return -1;

	if (no_network)
		return SP_RAISE_INT(&GitHubMRDenied, "merge is denied because network access is "
				     "disabled (no-network mode)");

	if (parsed == GITHUB_MODE_SAFE)
		return SP_RAISE_INT(&GitHubMRDenied, "merge is denied in safe mode");

	if (parsed == GITHUB_MODE_ASK && !operator_confirmed)
		return SP_RAISE_INT(&GitHubMRDenied,
				    "merge requires explicit operator confirmation in ask mode; "
				    "the adapter never confirms on its own");

	if (parsed == GITHUB_MODE_AUTO && !capability)
		return SP_RAISE_INT(&GitHubMRDenied,
				    "merge in auto mode requires the dedicated GitHub merge "
				    "capability; generic remote write authorization is not "
				    "sufficient");

	return 0;
}

/**
 * @brief Builds a client for one repository.
 *
 * @param owner     Repository owner; alphanumerics, dashes and underscore.
 * @param repo      Repository name.
 * @param token     Access token; surrounding whitespace is ignored.
 * @param base_url  HTTPS API base; NULL or blank selects
 *                  GITHUB_MR_DEFAULT_BASE_URL.
 * @param transport Transport to use; NULL selects the HTTPS transport.
 * @return The client; NULL with a pending error on failure.
 * @exception GitHubMRConfigError when the owner or repo is malformed, the token
 *            is empty, or the base URL is not a bare HTTPS host.
 */

GithubMrClient *GithubMrClient::create(const char *owner, const char *repo, const char *token,
				       const char *base_url, GithubMrTransport *transport)
{
	GithubMrClient *self = SP_NEW(GithubMrClient);
	Url *parts;

	if (!owner || !Re::fullmatch_p(OWNER_RE, 0, sp_strip(owner)))
		return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError, "SPEAR_GITHUB_OWNER must be a "
							     "GitHub owner name (letters, digits, dashes)"));

	if (!repo || !Re::fullmatch_p(OWNER_RE, 0, sp_strip(repo)))
		return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError, "SPEAR_GITHUB_REPO must be a "
							     "GitHub repository name (letters, digits, dashes)"));

	self->owner = sp_strip(owner);
	self->repo = sp_strip(repo);

	token = token ? sp_strip(token) : "";

	if (sp_empty(token))
		return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError, "no GitHub token configured; set "
							      "SPEAR_GITHUB_TOKEN or SPEAR_GITHUB_TOKEN_FILE"));

	self->token = token;

	if (!base_url || sp_empty(sp_strip(base_url))) {
		self->base = GITHUB_MR_DEFAULT_BASE_URL;
	} else {
		base_url = sp_strip(base_url);
		parts = Url::split(base_url);

		if (!parts)
			return NULL;

		if (!sp_streq(parts->scheme, "https"))
			return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError,
								"SPEAR_GITHUB_BASE_URL must use the https scheme"));

		if (sp_empty(parts->netloc) || !sp_empty(parts->username()) ||
		    !sp_empty(parts->password()))
			return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError,
								"SPEAR_GITHUB_BASE_URL must be a bare HTTPS host"));

		if (!sp_empty(parts->query) || !sp_empty(parts->fragment))
			return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError,
								"SPEAR_GITHUB_BASE_URL must not carry a query or fragment"));

		self->base = sp_rstrip_chars(base_url, "/");
	}

	self->transport = transport ? transport : GithubUrllibTransport::create();

	return self;
}

/**
 * @brief One configuration value, as text.
 *
 * @param env   The dict standing for the environment; NULL for the process's.
 * @param name  The variable.
 * @return Its value; "" when it is missing or empty.
 */

static const char *env_value(const sp_val *env, const char *name)
{
	const sp_val *value;

	if (!env)
		return sp_env_get(name, "");

	value = spv_get(env, name);

	return spv_truthy(value) ? spv_to_str(value) : "";
}

/**
 * @brief Builds a client from operator configuration.
 *
 * Reads SPEAR_GITHUB_OWNER, SPEAR_GITHUB_REPO, SPEAR_GITHUB_TOKEN,
 * SPEAR_GITHUB_TOKEN_FILE (only when no token is set; a bounded read) and
 * SPEAR_GITHUB_BASE_URL.
 *
 * @param env  A dict standing for the environment; NULL reads the process environment.
 * @return The client; NULL with a pending error on failure.
 * @exception GitHubMRConfigError when the owner or repo is not configured, the token
 *            file cannot be read, is empty or too large, or the constructor
 *            refuses the values.
 */

GithubMrClient *GithubMrClient::from_env(const sp_val *env)
{
	const char *token = sp_strip(env_value(env, "SPEAR_GITHUB_TOKEN"));
	const char *token_file = sp_strip(env_value(env, "SPEAR_GITHUB_TOKEN_FILE"));
	const char *base_url;

	if (sp_empty(token) && !sp_empty(token_file)) {
		/*
		 * Bounded: the file holds one token. A named pipe or a /proc file
		 * must not hang the handler.
		 */

		struct sp_bytes *data = sp_fs_read_bytes_limit(token_file,
							       GITHUB_MR_MAX_TOKEN_FILE_BYTES + 1);

		if (!data) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();

			return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError,
								"the configured SPEAR_GITHUB_TOKEN_FILE could not be read"));
		}

		token = sp_strip(sp_utf8_replace((const char *)data->data, data->len));

		if (sp_empty(token) || data->len > GITHUB_MR_MAX_TOKEN_FILE_BYTES)
			return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError,
								"the configured SPEAR_GITHUB_TOKEN_FILE is empty or too "
								"large to be a token"));
	}

	if (sp_empty(sp_strip(env_value(env, "SPEAR_GITHUB_OWNER"))))
		return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError, "SPEAR_GITHUB_OWNER is not configured"));

	if (sp_empty(sp_strip(env_value(env, "SPEAR_GITHUB_REPO"))))
		return static_cast<GithubMrClient*>(sp_raise(&GitHubMRConfigError, "SPEAR_GITHUB_REPO is not configured"));

	base_url = env_value(env, "SPEAR_GITHUB_BASE_URL");

	return GithubMrClient::create(env_value(env, "SPEAR_GITHUB_OWNER"),
				      env_value(env, "SPEAR_GITHUB_REPO"), token,
				      sp_empty(base_url) ? NULL : base_url, NULL);
}

/**
 * @brief The API URL of the configured repository's pull requests.
 *
 * @param self  The client.
 * @return The URL.
 */

static char *pr_base_url(const GithubMrClient *self)
{
	return sp_fmt("%s/repos/%s/%s/pulls/", self->base,
		      Url::quote(self->owner, ""), Url::quote(self->repo, ""));
}

/**
 * @brief The API URL of one pull request.
 *
 * @param self    The client.
 * @param number  The pull request number.
 * @return The URL.
 */

static char *pr_url(const GithubMrClient *self, int64_t number)
{
	return sp_fmt("%s%lld", pr_base_url(self), (long long)number);
}

/**
 * @brief The API URL of the combined status of one SHA.
 *
 * @param self  The client.
 * @param sha   The full SHA.
 * @return The URL.
 */

static char *commit_status_url(const GithubMrClient *self, const char *sha)
{
	return sp_fmt("%s/repos/%s/%s/commits/%s/status", self->base,
		      Url::quote(self->owner, ""), Url::quote(self->repo, ""), sha);
}

/**
 * @brief The API URL of the check runs of one SHA, one page.
 *
 * @param self   The client.
 * @param sha    The full SHA.
 * @param page   The page number, from 1.
 * @return The URL.
 */

static char *check_runs_url(const GithubMrClient *self, const char *sha, int64_t page)
{
	return sp_fmt("%s/repos/%s/%s/commits/%s/check-runs?filter=latest&per_page=100&page=%lld", self->base,
		      Url::quote(self->owner, ""), Url::quote(self->repo, ""), sha,
		      (long long)page);
}

/**
 * @brief The headers of every request.
 *
 * @param self       The client.
 * @param json_body  The request carries a JSON body.
 * @return The headers, a dict.
 */

static sp_val *headers(const GithubMrClient *self, bool json_body)
{
	sp_val *found = spv_dict_of("Authorization", spv_str(sp_fmt("token %s", self->token)),
				    "Accept", spv_str("application/vnd.github+json"), NULL);

	if (json_body)
		spv_set_str(found, "Content-Type", "application/json");

	return found;
}

/**
 * @brief Sends one request and checks its status.
 *
 * @param self       The client.
 * @param method     HTTP method.
 * @param url        The URL.
 * @param json_body  JSON body to send; NULL for none.
 * @return The reply; NULL with a pending error.
 * @exception GitHubMRAuthError, GitHubMRBlocked, GitHubMRError on a non-2xx status.
 * @exception GitHubMRError on a transport failure.
 */

static GithubTransportReply *send_request(GithubMrClient *self, const char *method,
					  const char *url, const char *json_body)
{
	GithubTransportReply *reply;
	struct sp_bytes body;

	if (json_body) {
		body.data = (const uint8_t *)json_body;
		body.len = strlen(json_body);
	}

	reply = self->transport->request(method, url,
					 headers(self, json_body != NULL),
					 json_body ? &body : NULL,
					 GITHUB_MR_REQUEST_TIMEOUT_SECONDS);

	if (!reply)
		return NULL;

	if (reply->status < 200 || reply->status >= 300)
		return static_cast<GithubTransportReply*>(http_error(reply->status));

	return reply;
}

/**
 * @brief GETs one API object.
 *
 * @param self  The client.
 * @param url   The URL.
 * @return The object, a dict; NULL with a pending error.
 * @exception GitHubMRError when the reply is not a JSON object, and as send_request().
 */

static sp_val *get_json(GithubMrClient *self, const char *url)
{
	GithubTransportReply *reply = send_request(self, "GET", url, NULL);
	sp_val *payload;

	if (!reply)
		return NULL;

	payload = reply->json();

	if (sp_err())
		return NULL;

	if (!spv_is_dict(payload))
		return static_cast<sp_val*>(sp_raise(&GitHubMRError,
					"the GitHub API returned an unexpected response shape"));

	return payload;
}

/**
 * @brief Reads a string field only when its JSON type is a string.
 */

static const char *field_str(const sp_val *object, const char *key)
{
	const sp_val *value = spv_is_dict(object) ? spv_get(object, key) : NULL;

	return spv_is_str(value) ? spv_as_str(value) : NULL;
}

/**
 * @brief Checks a repository object against the configured repository.
 */

static bool same_repo(const GithubMrClient *self, const sp_val *side)
{
	const char *name = spv_is_dict(side) ?
		field_str(spv_get(side, "repo"), "full_name") : NULL;

	return name && sp_streq(sp_lower(name),
			       sp_lower(sp_fmt("%s/%s", self->owner, self->repo)));
}

/**
 * @brief Reads a PR and verifies its identity and target repository.
 */

static sp_val *read_pr(GithubMrClient *self, int64_t number)
{
	sp_val *pr = get_json(self, pr_url(self, number));

	if (!pr)
		return NULL;

	if (!is_int(spv_get(pr, "number")) ||
	    spv_get_int(pr, "number", -1) != number ||
	    !same_repo(self, spv_get(pr, "base")))
		return static_cast<sp_val*>(sp_raise(&GitHubMRBlocked,
			"the pull request does not belong to the configured repository"));

	return pr;
}

/**
 * @brief A branch from one of the allowed namespaces.
 */

static bool valid_source_branch(const char *ref)
{
	return ref && Re::fullmatch_p("(?:fix|feature|feat)/[A-Za-z0-9][A-Za-z0-9._-]*",
				     0, ref);
}

/**
 * @brief The current PR's merge gates, excluding the CI queries.
 *
 * The refusal is fixed sanitized text per gate, in a fixed order: identity
 * first, then state, draft, repository, branch, SHA, mergeable. Nothing here
 * carries a token or a raw response field.
 *
 * @param self   The client.
 * @param pr     The PR document.
 * @param sha    The expected head SHA, lower case.
 * @param recheck  True when this is the verification re-read.
 * @return 0; -1 with a pending error.
 * @exception GitHubMRBlocked when a gate refuses.
 */

static int eligibility_error(GithubMrClient *self, const sp_val *pr, const char *sha,
			     bool recheck)
{
	const sp_val *head = spv_get(pr, "head");
	const sp_val *base = spv_get(pr, "base");
	const char *reason = NULL;

	if (!sp_streq(field_str(pr, "state"), "open") ||
	    !is_bool(spv_get(pr, "merged"), false))
		reason = "merge blocked; the pull request is not open";
	else if (!is_bool(spv_get(pr, "draft"), false))
		reason = "merge blocked; the pull request is a draft";
	else if (!same_repo(self, head) || !same_repo(self, base))
		reason = "the pull request does not belong to the configured repository";
	else if (!sp_streq(field_str(base, "ref"), TARGET_BRANCH))
		reason = "merge blocked; the base branch is not main";
	else if (!valid_source_branch(field_str(head, "ref")))
		reason = "merge blocked; the head branch is not from an allowed namespace";
	else if (!sp_streq(safe_sha(spv_get(head, "sha")), sha))
		reason = "merge blocked; head SHA does not match the expected one";
	else if (!is_bool(spv_get(pr, "mergeable"), true))
		reason = "merge blocked; the pull request is not mergeable";
	else if (!sp_streq(field_str(pr, "mergeable_state"), "clean"))
		reason = "merge blocked; the mergeable_state is not clean";

	if (reason) {
		if (recheck)
			reason = "merge blocked; pull request changed during verification";

		return sp_raise(&GitHubMRBlocked, "%s", reason), -1;
	}

	return 0;
}

/**
 * @brief Requires an entire bounded page of a counted result.
 *
 * More than 100 entries or an inconsistent count are refused rather than
 * treating a partial list as complete.
 */

static const sp_val *complete_items(const sp_val *object, const char *key)
{
	const sp_val *count = spv_get(object, "total_count");
	const sp_val *items = spv_get(object, key);
	int64_t n = spv_as_int(count, -1);

	if (!is_int(count) || n < 0 || n > 100 || !spv_is_list(items) ||
	    (size_t)n != spv_len(items))
		return static_cast<const sp_val*>(sp_raise(&GitHubMRBlocked,
			"CI evidence is missing or incomplete (limit: 100 entries per list)"));

	return items;
}

/**
 * @brief Reads the status contexts and latest check runs for exactly one SHA.
 *
 * The combined status API supplies the commit SHA at object level. Check
 * runs supply head_sha per run. A commit with no status contexts can still
 * be verified by successful check runs; absence of both is never success.
 */

static sp_val *ci_checks(GithubMrClient *self, const char *sha)
{
	sp_val *status = get_json(self, sp_fmt("%s?per_page=100&page=1",
					     commit_status_url(self, sha)));
	sp_val *runs;
	const sp_val *contexts, *checks;
	const char *state;
	bool statuses_ok, runs_ok = true;
	size_t i;

	if (!status)
		return NULL;

	if (!sp_streq(safe_sha(spv_get(status, "sha")), sha))
		return static_cast<sp_val*>(sp_raise(&GitHubMRBlocked,
			"combined status belongs to a different SHA"));

	contexts = complete_items(status, "statuses");
	if (!contexts)
		return NULL;

	runs = get_json(self, check_runs_url(self, sha, 1));
	if (!runs)
		return NULL;

	checks = complete_items(runs, "check_runs");
	if (!checks)
		return NULL;

	state = field_str(status, "state");
	statuses_ok = sp_streq(state, "success") ||
		(!spv_len(contexts) && sp_streq(state, "pending"));

	for (i = 0; i < spv_len(contexts); i++) {
		const sp_val *context = spv_at(contexts, i);

		if (sp_empty(field_str(context, "context")) ||
		    !sp_streq(field_str(context, "state"), "success"))
			statuses_ok = false;
	}

	for (i = 0; i < spv_len(checks); i++) {
		const sp_val *run = spv_at(checks, i);

		if (!spv_is_dict(run) ||
		    !sp_streq(safe_sha(spv_get(run, "head_sha")), sha) ||
		    !sp_streq(field_str(run, "status"), "completed") ||
		    !sp_streq(field_str(run, "conclusion"), "success"))
			runs_ok = false;
	}

	return spv_dict_of(
		"combined_status", optional(state &&
			(sp_streq(state, "success") || sp_streq(state, "pending") ||
			 sp_streq(state, "failure") || sp_streq(state, "error")) ?
			state : NULL),
		"check_runs_ok", spv_bool(runs_ok),
		"all_checks_pass", spv_bool(statuses_ok && runs_ok &&
			(spv_len(contexts) || spv_len(checks))), NULL);
}

/**
 * @brief Exposes a bounded, sanitized status; never exposes raw JSON.
 */

sp_val *GithubMrClient::status(const sp_val *number, bool no_network)
{
	int64_t n;
	sp_val *pr;
	const sp_val *head, *base;
	const char *state, *mergeable_state;

	if (no_network)
		return static_cast<sp_val*>(sp_raise(&GitHubMRDenied,
			"network access is disabled (no-network mode)"));

	n = validate_number(number);
	if (n < 0)
		return NULL;

	pr = read_pr(this, n);
	if (!pr)
		return NULL;

	head = spv_get(pr, "head");
	base = spv_get(pr, "base");
	state = field_str(pr, "state");
	mergeable_state = field_str(pr, "mergeable_state");

	return spv_dict_of("number", spv_int(n),
		"state", optional(sp_streq(state, "open") ? "open" :
				  sp_streq(state, "closed") ? "closed" : NULL),
		"head_ref", optional(spv_is_dict(head) ? safe_str(spv_get(head, "ref")) : NULL),
		"base_ref", optional(spv_is_dict(base) ? safe_str(spv_get(base, "ref")) : NULL),
		"head_sha", optional(spv_is_dict(head) ? safe_sha(spv_get(head, "sha")) : NULL),
		"mergeable_state", optional(sp_streq(mergeable_state, "clean") ? "clean" : "not clean"),
		"web_url", NULL, "merged", bool_or_none(spv_get(pr, "merged")), NULL);
}

/**
 * @brief Reports the actual CI evidence for the current head.
 */

sp_val *GithubMrClient::checks(const sp_val *number, bool no_network)
{
	int64_t n;
	sp_val *pr, *checks;
	const sp_val *head;
	const char *sha;

	if (no_network)
		return static_cast<sp_val*>(sp_raise(&GitHubMRDenied,
			"network access is disabled (no-network mode)"));

	n = validate_number(number);
	if (n < 0)
		return NULL;

	pr = read_pr(this, n);
	if (!pr)
		return NULL;

	head = spv_get(pr, "head");
	sha = spv_is_dict(head) ? safe_sha(spv_get(head, "sha")) : NULL;
	if (!sha)
		return static_cast<sp_val*>(sp_raise(&GitHubMRBlocked, "invalid pull request head SHA"));

	checks = ci_checks(this, sha);
	if (!checks)
		return NULL;

	spv_set(checks, "mergeable", bool_or_none(spv_get(pr, "mergeable")));
	spv_set_str(checks, "mergeable_state",
		    sp_streq(field_str(pr, "mergeable_state"), "clean") ? "clean" : "not clean");
	spv_set_str(checks, "head_sha", sha);
	return checks;
}

/**
 * @brief Performs one guarded merge, then verifies its postcondition.
 *
 * GitHub receives the expected SHA atomically with the merge request; the
 * server's branch protection remains in force. No mutation is retried.
 */

sp_val *GithubMrClient::merge(const sp_val *number, const char *expected_sha,
			     const struct github_mr_client_merge_opts *opts)
{
	int64_t n;
	const char *sha, *merged_sha;
	sp_val *pr, *checks, *payload;
	GithubTransportReply *reply;
	const sp_val *head;

	if (authorize_merge(opts ? opts->mode : NULL, opts && opts->operator_confirmed,
			    opts && opts->capability, opts && opts->no_network) < 0)
		return NULL;

	n = validate_number(number);
	sha = validate_sha(expected_sha);
	if (n < 0 || !sha)
		return NULL;

	pr = read_pr(this, n);
	if (!pr)
		return NULL;

	if (eligibility_error(this, pr, sha, false) < 0)
		return NULL;

	checks = ci_checks(this, sha);
	if (!checks)
		return NULL;
	if (!is_bool(spv_get(checks, "all_checks_pass"), true))
		return static_cast<sp_val*>(sp_raise(&GitHubMRBlocked,
			"merge blocked; not all CI checks are green at the expected SHA"));

	pr = read_pr(this, n);
	if (!pr)
		return NULL;
	if (eligibility_error(this, pr, sha, true) < 0)
		return NULL;

	reply = send_request(this, "PUT", sp_fmt("%s/merge", pr_url(this, n)),
			     sp_json_dumps(spv_dict_of("sha", spv_str(sha), NULL)));
	if (!reply)
		return NULL;

	payload = reply->json();
	if (sp_err())
		return NULL;
	if (!spv_is_dict(payload) || !is_bool(spv_get(payload, "merged"), true) ||
	    !(merged_sha = safe_sha(spv_get(payload, "sha"))))
		return static_cast<sp_val*>(sp_raise(&GitHubMRError,
			"merge API did not confirm success; inspect the PR before retrying"));

	pr = read_pr(this, n);
	if (!pr)
		return NULL;
	head = spv_get(pr, "head");

	if (!is_bool(spv_get(pr, "merged"), true) ||
	    !sp_streq(field_str(pr, "state"), "closed") ||
	    !spv_is_dict(head) || !sp_streq(safe_sha(spv_get(head, "sha")), sha) ||
	    !sp_streq(safe_sha(spv_get(pr, "merge_commit_sha")), merged_sha))
		return static_cast<sp_val*>(sp_raise(&GitHubMRError,
			"merge was accepted but the resulting PR could not be verified; do not retry"));

	return spv_dict_of("number", spv_int(n), "accepted", spv_bool(true),
		"merged", spv_bool(true), "pending", spv_bool(false),
		"state", spv_str("closed"), "mergeable_state", NULL,
		"merged_commit_sha", spv_str(merged_sha), "web_url", NULL,
		"message", spv_str("pull request merged and verified"), NULL);
}

GithubMrClient *github_mr_configure_from_env(const sp_val *env)
{
	return GithubMrClient::from_env(env);
}
