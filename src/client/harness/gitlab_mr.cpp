/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * Controller-side GitLab merge request status and merge adapter.
 *
 * One operator-configured project only; the token is only ever sent as the
 * PRIVATE-TOKEN header, and every error message is fixed, sanitized text. A
 * merge is refused unless every precondition holds and is reported from what
 * the merge request is afterwards, never from the API's acceptance alone.
 */

#include <client/harness/gitlab_mr.h>

#include <common/sp_fs.h>
#include <common/sp_http.h>
#include <common/sp_re.h>
#include <common/sp_time.h>
#include <common/sp_url.h>

#define SHA_RE "[0-9a-fA-F]{40}"
#define PROJECT_RE "[A-Za-z0-9][A-Za-z0-9_.-]*(?:/[A-Za-z0-9][A-Za-z0-9_.-]*)+"
#define TARGET_BRANCH "main"

SP_EXC_DEFINE(GitLabMRError, Exception);
SP_EXC_DEFINE(GitLabMRConfigError, GitLabMRError);
SP_EXC_DEFINE(GitLabMRAuthError, GitLabMRError);
SP_EXC_DEFINE(GitLabMRDenied, GitLabMRError);
SP_EXC_DEFINE(GitLabMRBlocked, GitLabMRError);

static const char *const source_branch_prefixes[] = { "feature/", "fix/", "feat/" };
static const char *const open_states[] = { "opened", "open" };
static const char *const mergeable_statuses[] = { "can_be_merged", "mergeable" };

/*
 * The detailed merge statuses that mean the only thing standing between the
 * merge request and the merge is the pipeline requirement. Both are the CI
 * exception's scope; every other non-mergeable status is a refusal.
 */

static const char *const ci_only_blocked_statuses[] = { "ci_still_running", "ci_must_pass" };

static const char *const mode_values[] = { "safe", "ask", "auto" };

/**
 * @brief Whether a string is one of a table's.
 *
 * @param value   The string; NULL is in no table.
 * @param values  The table.
 * @param count   Its length.
 * @return true when the string is in the table.
 */

static bool one_of(const char *value, const char *const *values, size_t count)
{
	size_t i;

	for (i = 0; value && i < count; i++) {
		if (sp_streq(value, values[i]))
			return true;
	}

	return false;
}

#define ONE_OF(value, table) one_of(value, table, SP_ARRAY_LEN(table))

/**
 * @brief The merge request client's state.
 */

struct gitlab_mr_client {
	const char *project;                  /**< Validated project path. */
	const char *token;                    /**< Access token; sent as a header only. */
	const char *base;                     /**< Validated API base, without trailing slash. */
	struct gitlab_mr_transport *transport; /**< Where requests go. */
};

/**
 * @brief The value of a mode: "safe", "ask" or "auto".
 *
 * @param mode  The mode.
 * @return Its value, a static string.
 */

const char *mode_str(enum mode mode)
{
	return mode_values[mode];
}

/**
 * @brief Reads a mode from its value, ignoring case and surrounding whitespace.
 *
 * @param value  The mode as text; NULL is not a mode.
 * @param out    Receives the mode on success.
 * @return true on success; false with a pending error otherwise.
 * @exception GitLabMRDenied when the value names no mode.
 */

bool mode_parse(const char *value, enum mode *out)
{
	const char *text = sp_lower(sp_strip(value ? value : "None"));
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(mode_values); i++) {
		if (sp_streq(text, mode_values[i])) {
			*out = (enum mode)i;

			return true;
		}
	}

	sp_raise(&GitLabMRDenied, "unknown execution mode; merge is denied");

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

struct transport_reply *transport_reply_new(int64_t status, const uint8_t *body, size_t len)
{
	struct transport_reply *self = SP_NEW(struct transport_reply);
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
 * @param self  The reply.
 * @return The decoded value; NULL with a pending error on failure.
 * @exception GitLabMRError when the body is not valid UTF-8 JSON.
 */

sp_val *transport_reply_json(const struct transport_reply *self)
{
	const char *text = (const char *)self->body.data;
	sp_val *value;

	if (!self->body.len)
		return spv_dict();

	if (!sp_utf8_valid(text, self->body.len) || memchr(text, 0, self->body.len))
		return static_cast<sp_val*>(sp_raise(&GitLabMRError,
				"the GitLab API returned a response that is not valid JSON"));

	value = sp_json_loads(text);

	if (sp_err()) {
		if (!sp_err_is(&ValueError))
			return NULL;

		sp_err_clear();

		return static_cast<sp_val*>(sp_raise(&GitLabMRError,
				"the GitLab API returned a response that is not valid JSON"));
	}

	return value;
}

/**
 * @brief Builds the bare interface, whose request is not implemented.
 *
 * @return A transport with no request function.
 */

struct gitlab_mr_transport *gitlab_mr_transport_new(void)
{
	return SP_NEW(struct gitlab_mr_transport);
}

/**
 * @brief Sends one request through a transport.
 *
 * @param self     The transport.
 * @param method   HTTP method.
 * @param url      Absolute URL of the request.
 * @param headers  Request headers, a dict of strings.
 * @param body     Request body; NULL when the request has none.
 * @param timeout  Timeout in seconds; callers wanting the default pass
 *                 GITLAB_MR_REQUEST_TIMEOUT_SECONDS.
 * @return The reply; NULL with a pending error on failure.
 * @exception NotImplementedError when the transport has no request function.
 */

struct transport_reply *gitlab_mr_transport_request(struct gitlab_mr_transport *self,
						    const char *method, const char *url,
						    const sp_val *headers,
						    const struct sp_bytes *body, double timeout)
{
	if (!self->request)
		return static_cast<struct transport_reply*>(sp_raise(&NotImplementedError, "%s", ""));

	return self->request(self->self, method, url, headers, body, timeout);
}

/**
 * @brief The HTTPS transport behind the transport interface.
 *
 * @param self     The struct urllib_transport.
 * @param method   HTTP method.
 * @param url      Absolute URL.
 * @param headers  Request headers.
 * @param body     Request body, or NULL.
 * @param timeout  Timeout in seconds.
 * @return As urllib_transport_request().
 */

static struct transport_reply *urllib_request(void *self, const char *method, const char *url,
					      const sp_val *headers, const struct sp_bytes *body,
					      double timeout)
{
	return urllib_transport_request(static_cast<struct urllib_transport*>(self), method, url, headers, body, timeout);
}

/**
 * @brief Builds the HTTPS transport.
 *
 * @return The transport; its base is what a client takes.
 */

struct urllib_transport *urllib_transport_new(void)
{
	struct urllib_transport *self = SP_NEW(struct urllib_transport);

	self->base.request = urllib_request;
	self->base.self = self;

	return self;
}

/**
 * @brief Sends one request over HTTPS, with a bounded response.
 *
 * An HTTP error status is returned as a reply with an empty body, so the
 * client maps it to its sanitized text; the body is discarded, never
 * returned or logged.
 *
 * @param self     The transport.
 * @param method   HTTP method.
 * @param url      Absolute URL; must start with "https://".
 * @param headers  Request headers, a dict of strings.
 * @param body     Request body; NULL when the request has none.
 * @param timeout  Timeout in seconds.
 * @return The reply; NULL with a pending error on failure.
 * @exception GitLabMRError when the URL is not HTTPS, the API redirects, the
 *            network fails or the response exceeds GITLAB_MR_MAX_RESPONSE_BYTES.
 */

struct transport_reply *urllib_transport_request(struct urllib_transport *self,
						 const char *method, const char *url,
						 const sp_val *headers, const struct sp_bytes *body,
						 double timeout)
{
	struct sp_http_req *request;
	struct sp_http_resp *response;
	const char *name;
	sp_val *value;

	if (!sp_startswith(url, "https://"))
		return static_cast<struct transport_reply*>(sp_raise(&GitLabMRError, "only HTTPS requests to the GitLab API are allowed"));

	request = sp_http_req_new(method, url);

	SPV_DICT_FOREACH(headers, name, value)
		sp_http_req_header(request, name, spv_to_str(value));

	if (body) {
		request->body = body->data;
		request->body_len = body->len;
	}

	/* A timeout bounds each wait for the peer, not the whole exchange. */

	request->connect_timeout = timeout;
	request->read_timeout = timeout;
	request->max_bytes = GITLAB_MR_MAX_RESPONSE_BYTES + 1;
	request->truncate = true;
	response = sp_http_request(request);

	if (!response) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<struct transport_reply*>(sp_raise(&GitLabMRError, "network failure while contacting the GitLab API"));
	}

	/* GitLab API calls must never be redirected; refuse instead. */

	if ((response->status == 301 || response->status == 302 || response->status == 303 ||
	     response->status == 307 || response->status == 308) &&
	    (sp_http_resp_header(response, "Location") || sp_http_resp_header(response, "URI")))
		return static_cast<struct transport_reply*>(sp_raise(&GitLabMRError, "the GitLab API attempted an HTTP redirect; "
						"redirects are not followed"));

	/*
	 * Surface an error status to the client, which maps it to a sanitized
	 * error; the bounded body is discarded, never returned or logged.
	 */

	if (response->status < 200 || response->status >= 300)
		return transport_reply_new(response->status, NULL, 0);

	if (response->body_len > GITLAB_MR_MAX_RESPONSE_BYTES)
		return static_cast<struct transport_reply*>(sp_raise(&GitLabMRError, "the GitLab API response exceeds the size limit"));

	return transport_reply_new(response->status, (const uint8_t *)response->body,
				   response->body_len);
}

/**
 * @brief Raises the sanitized error that maps an HTTP status (its code only).
 *
 * @param status  The HTTP status.
 * @return Always NULL, with the error pending.
 * @exception GitLabMRAuthError for 401 and 403.
 * @exception GitLabMRBlocked for 404, 405, 406, 409, 412 and 422.
 * @exception GitLabMRError for any other status.
 */

static void *http_error(int64_t status)
{
	if (status == 401 || status == 403)
		return sp_raise(&GitLabMRAuthError,
				"the GitLab API rejected the configured credentials (HTTP %lld)",
				(long long)status);

	if (status == 404)
		return sp_raise(&GitLabMRBlocked,
				"the configured project or merge request was not found (HTTP 404)");

	if (status == 405 || status == 406 || status == 409 || status == 412 || status == 422)
		return sp_raise(&GitLabMRBlocked,
				"the GitLab API refused the merge request operation (HTTP %lld)",
				(long long)status);

	return sp_raise(&GitLabMRError, "the GitLab API returned an error (HTTP %lld)",
			(long long)status);
}

/**
 * @brief Checks the configured project path.
 *
 * @param project  The path; NULL is not a string.
 * @return The path, stripped; NULL with a pending error.
 * @exception GitLabMRConfigError when it is missing or not group/project.
 */

static const char *validate_project(const char *project)
{
	if (!project)
		return static_cast<const char*>(sp_raise(&GitLabMRConfigError, "the GitLab project must be a string"));

	project = sp_strip(project);

	if (!sp_re_fullmatch_p(PROJECT_RE, 0, project))
		return static_cast<const char*>(sp_raise(&GitLabMRConfigError,
				"SPEAR_GITLAB_PROJECT must be a GitLab project path of the form "
				"group/project (e.g. mecatronyx/opencnc/opencn-ng)"));

	return project;
}

/**
 * @brief Checks the configured API base.
 *
 * @param base_url  The base; NULL or blank selects the default.
 * @return The base without trailing slash; NULL with a pending error.
 * @exception GitLabMRConfigError when it is not a bare HTTPS host with a
 *            path, without query or fragment.
 * @exception ValueError when it cannot be split as a URL.
 */

static const char *validate_base_url(const char *base_url)
{
	struct sp_url *parts;

	if (!base_url || sp_empty(sp_strip(base_url)))
		return GITLAB_MR_DEFAULT_BASE_URL;

	base_url = sp_strip(base_url);
	parts = sp_url_split(base_url);

	if (!parts)
		return NULL;

	if (!sp_streq(parts->scheme, "https"))
		return static_cast<const char*>(sp_raise(&GitLabMRConfigError,
				"SPEAR_GITLAB_BASE_URL must use the https scheme"));

	if (sp_empty(parts->netloc) || !sp_empty(sp_url_username(parts)) ||
	    !sp_empty(sp_url_password(parts)))
		return static_cast<const char*>(sp_raise(&GitLabMRConfigError,
				"SPEAR_GITLAB_BASE_URL must be a bare HTTPS host with a path"));

	if (!sp_empty(parts->query) || !sp_empty(parts->fragment))
		return static_cast<const char*>(sp_raise(&GitLabMRConfigError,
				"SPEAR_GITLAB_BASE_URL must not carry a query or fragment"));

	if (sp_empty(sp_strip_chars(parts->path, "/")))
		return static_cast<const char*>(sp_raise(&GitLabMRConfigError,
				"SPEAR_GITLAB_BASE_URL must include an API path such as /api/v4"));

	return sp_rstrip_chars(base_url, "/");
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
 * @brief Checks a merge request iid.
 *
 * Any integer is a valid result: test sp_err() after the call.
 *
 * @param iid  The iid.
 * @return The iid; -1 with a pending error.
 * @exception ValueError when it is not an integer of at least 1.
 */

static int64_t validate_iid(const sp_val *iid)
{
	if (!is_int(iid) || spv_as_int(iid, 0) < 1) {
		sp_raise(&ValueError, "the merge request iid must be a positive integer");

		return -1;
	}

	return spv_as_int(iid, 0);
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
	if (!sha || !sp_re_fullmatch_p(SHA_RE, 0, sha))
		return static_cast<const char*>(sp_raise(&ValueError, "the expected merge request SHA must be a full "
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

	if (!value)
		return NULL;

	text = sp_re_sub_p("[\\x00-\\x1f\\x7f]", 0, " ", spv_to_str(value), 0);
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
	if (spv_is_str(value) && sp_re_fullmatch_p(SHA_RE, 0, spv_as_str(value)))
		return sp_lower(spv_as_str(value));

	return NULL;
}

/**
 * @brief A web URL that is plainly an HTTPS link to the API host, or nothing.
 *
 * A URL carrying credentials in its userinfo, or a query or fragment, is
 * dropped too.
 *
 * @param value     The value.
 * @param base_url  The configured API base.
 * @param out       Receives the URL, or NULL when it is dropped.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the value or the base cannot be split as a URL.
 */

static int safe_web_url(const sp_val *value, const char *base_url, const char **out)
{
	struct sp_url *parts, *base;

	*out = NULL;

	if (!spv_is_str(value) || sp_empty(spv_as_str(value)))
		return 0;

	parts = sp_url_split(spv_as_str(value));

	if (!parts)
		return -1;

	if (!sp_streq(parts->scheme, "https") || sp_empty(parts->netloc))
		return 0;

	if (!sp_empty(sp_url_username(parts)) || !sp_empty(sp_url_password(parts)))
		return 0;

	if (!sp_empty(parts->query) || !sp_empty(parts->fragment))
		return 0;

	base = sp_url_split(base_url);

	if (!base)
		return -1;

	if (!sp_streq(parts->netloc, base->netloc) &&
	    !sp_streq(parts->netloc, GITLAB_MR_ALLOWED_DEFAULT_HOST))
		return 0;

	*out = sp_cpslice(spv_as_str(value), 0, 500);

	return 0;
}

/**
 * @brief The commit a merge produced, from the field GitLab actually sets.
 *
 * merge_commit_sha is the real field; merged_commit_sha is still accepted.
 *
 * @param mr  The merge request.
 * @return The SHA; NULL when neither field holds one.
 */

static const char *merged_commit_sha(const sp_val *mr)
{
	const char *sha = safe_sha(spv_get(mr, "merge_commit_sha"));

	return sha ? sha : safe_sha(spv_get(mr, "merged_commit_sha"));
}

/**
 * @brief The merge request's pipeline.
 *
 * @param mr  The merge request.
 * @return The head pipeline, else the pipeline, when it is a dict; NULL otherwise.
 */

static sp_val *pipeline_of(const sp_val *mr)
{
	sp_val *pipeline = spv_get(mr, "head_pipeline");

	if (!spv_truthy(pipeline))
		pipeline = spv_get(mr, "pipeline");

	return spv_is_dict(pipeline) ? pipeline : NULL;
}

/**
 * @brief Applies the session gates of a merge.
 *
 * @param mode                The session mode as text; NULL is "safe".
 * @param operator_confirmed  The operator confirmed the merge.
 * @param capability          The dedicated merge capability is granted.
 * @param no_network          The session has no network access.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRDenied when a gate refuses.
 */

static int authorize_merge(const char *mode, bool operator_confirmed, bool capability,
			   bool no_network)
{
	enum mode parsed;

	if (!mode_parse(mode ? mode : "safe", &parsed))
		return -1;

	if (no_network)
		return SP_RAISE_INT(&GitLabMRDenied, "merge is denied because network access is "
						     "disabled (no-network mode)");

	if (parsed == MODE_SAFE)
		return SP_RAISE_INT(&GitLabMRDenied, "merge is denied in safe mode");

	if (parsed == MODE_ASK && !operator_confirmed)
		return SP_RAISE_INT(&GitLabMRDenied,
				    "merge requires explicit operator confirmation in ask mode; "
				    "the adapter never confirms on its own");

	if (parsed == MODE_AUTO && !capability)
		return SP_RAISE_INT(&GitLabMRDenied,
				    "merge in auto mode requires the dedicated GitLab merge "
				    "capability; generic remote write authorization is not "
				    "sufficient");

	return 0;
}

/**
 * @brief Builds a client for one project.
 *
 * @param project    Project path of the form group/project.
 * @param token      Access token; surrounding whitespace is ignored.
 * @param base_url   HTTPS API base with a path; NULL or blank selects
 *                   GITLAB_MR_DEFAULT_BASE_URL.
 * @param transport  Transport to use; NULL selects the HTTPS transport.
 * @return The client; NULL with a pending error on failure.
 * @exception GitLabMRConfigError when the project path is malformed, the token
 *            is empty, or the base URL is not a bare HTTPS host with a path
 *            and without query or fragment.
 */

struct gitlab_mr_client *gitlab_mr_client_new(const char *project, const char *token,
					      const char *base_url,
					      struct gitlab_mr_transport *transport)
{
	struct gitlab_mr_client *self = SP_NEW(struct gitlab_mr_client);

	self->project = validate_project(project);

	if (!self->project)
		return NULL;

	token = token ? sp_strip(token) : "";

	if (sp_empty(token))
		return static_cast<struct gitlab_mr_client*>(sp_raise(&GitLabMRConfigError, "no GitLab token configured; set "
						      "SPEAR_GITLAB_TOKEN or SPEAR_GITLAB_TOKEN_FILE"));

	self->token = token;
	self->base = validate_base_url(base_url);

	if (!self->base)
		return NULL;

	self->transport = transport ? transport : &urllib_transport_new()->base;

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
 * Reads SPEAR_GITLAB_PROJECT, SPEAR_GITLAB_TOKEN, SPEAR_GITLAB_TOKEN_FILE
 * (only when no token is set; a bounded read) and SPEAR_GITLAB_BASE_URL.
 *
 * @param env  A dict standing for the environment; NULL reads the process environment.
 * @return The client; NULL with a pending error on failure.
 * @exception GitLabMRConfigError when the project is not configured, the token
 *            file cannot be read, is empty or too large, or the constructor
 *            refuses the values.
 */

struct gitlab_mr_client *gitlab_mr_client_from_env(const sp_val *env)
{
	const char *token = sp_strip(env_value(env, "SPEAR_GITLAB_TOKEN"));
	const char *token_file = sp_strip(env_value(env, "SPEAR_GITLAB_TOKEN_FILE"));
	const char *base_url;

	if (sp_empty(token) && !sp_empty(token_file)) {
		/*
		 * Bounded: the file holds one token. A named pipe or a /proc file
		 * must not hang the handler.
		 */

		struct sp_bytes *data = sp_fs_read_bytes_limit(token_file,
							       GITLAB_MR_MAX_TOKEN_FILE_BYTES + 1);

		if (!data) {
			if (!sp_err_is(&OSError))
				return NULL;

			sp_err_clear();

			return static_cast<struct gitlab_mr_client*>(sp_raise(&GitLabMRConfigError,
					"the configured SPEAR_GITLAB_TOKEN_FILE could not be read"));
		}

		token = sp_strip(sp_utf8_replace((const char *)data->data, data->len));

		if (sp_empty(token) || data->len > GITLAB_MR_MAX_TOKEN_FILE_BYTES)
			return static_cast<struct gitlab_mr_client*>(sp_raise(&GitLabMRConfigError,
					"the configured SPEAR_GITLAB_TOKEN_FILE is empty or too "
					"large to be a token"));
	}

	if (sp_empty(sp_strip(env_value(env, "SPEAR_GITLAB_PROJECT"))))
		return static_cast<struct gitlab_mr_client*>(sp_raise(&GitLabMRConfigError, "SPEAR_GITLAB_PROJECT is not configured"));

	base_url = env_value(env, "SPEAR_GITLAB_BASE_URL");

	return gitlab_mr_client_new(env_value(env, "SPEAR_GITLAB_PROJECT"), token,
				    sp_empty(base_url) ? GITLAB_MR_DEFAULT_BASE_URL : base_url,
				    NULL);
}

/**
 * @brief The API URL of the configured project.
 *
 * @param self  The client.
 * @return The URL.
 */

static char *project_url(const struct gitlab_mr_client *self)
{
	return sp_fmt("%s/projects/%s", self->base, sp_url_quote(self->project, ""));
}

/**
 * @brief The API URL every merge request URL of the project starts with.
 *
 * @param self  The client.
 * @return The URL, ending with a slash.
 */

static char *mr_base_url(const struct gitlab_mr_client *self)
{
	return sp_fmt("%s/projects/%s/merge_requests/", self->base,
		      sp_url_quote(self->project, ""));
}

/**
 * @brief The API URL of one merge request.
 *
 * @param self  The client.
 * @param iid   The merge request iid.
 * @return The URL.
 */

static char *mr_url(const struct gitlab_mr_client *self, int64_t iid)
{
	return sp_fmt("%s%lld", mr_base_url(self), (long long)iid);
}

/**
 * @brief The headers of every request.
 *
 * @param self       The client.
 * @param json_body  The request carries a JSON body.
 * @return The headers, a dict.
 */

static sp_val *headers(const struct gitlab_mr_client *self, bool json_body)
{
	sp_val *found = spv_dict_of("PRIVATE-TOKEN", spv_str(self->token), "Accept",
				    spv_str("application/json"), NULL);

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
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError on a non-2xx status.
 * @exception GitLabMRError on a transport failure.
 */

static struct transport_reply *send_request(struct gitlab_mr_client *self, const char *method,
					    const char *url, const char *json_body)
{
	struct transport_reply *reply;
	struct sp_bytes body;

	if (json_body) {
		body.data = (const uint8_t *)json_body;
		body.len = strlen(json_body);
	}

	reply = gitlab_mr_transport_request(self->transport, method, url,
					    headers(self, json_body != NULL),
					    json_body ? &body : NULL,
					    GITLAB_MR_REQUEST_TIMEOUT_SECONDS);

	if (!reply)
		return NULL;

	if (reply->status < 200 || reply->status >= 300)
		return static_cast<struct transport_reply*>(http_error(reply->status));

	return reply;
}

/**
 * @brief GETs one API object.
 *
 * @param self  The client.
 * @param url   The URL.
 * @return The object, a dict; NULL with a pending error.
 * @exception GitLabMRError when the reply is not a JSON object, and as send_request().
 */

static sp_val *get_json(struct gitlab_mr_client *self, const char *url)
{
	struct transport_reply *reply = send_request(self, "GET", url, NULL);
	sp_val *payload;

	if (!reply)
		return NULL;

	payload = transport_reply_json(reply);

	if (sp_err())
		return NULL;

	if (!spv_is_dict(payload))
		return static_cast<sp_val*>(sp_raise(&GitLabMRError,
				"the GitLab API returned an unexpected response shape"));

	return payload;
}

/**
 * @brief GETs one merge request.
 *
 * @param self  The client.
 * @param iid   Its iid.
 * @return The merge request; NULL with a pending error.
 * @exception GitLabMRError and its kinds, as get_json().
 */

static sp_val *get_mr(struct gitlab_mr_client *self, int64_t iid)
{
	return get_json(self, mr_url(self, iid));
}

static sp_val *mr_view(struct gitlab_mr_client *self, const sp_val *mr);
static struct sp_strv *check_project_binding(struct gitlab_mr_client *self, const sp_val *mr,
					     int64_t iid);
static int require_ci_setting(struct gitlab_mr_client *self, int64_t project_id);
static bool verified_project_id(const sp_val *mr, int64_t *out);

/**
 * @brief A sanitized view of one merge request.
 *
 * The dict holds, in this order: iid, state, source_branch, target_branch,
 * sha, detailed_merge_status, pipeline_status, pipeline_sha, web_url and
 * merged_commit_sha; a field the API did not give, or gave in an unusable
 * form, is None.
 *
 * @param self        The client.
 * @param iid         Merge request iid: an int of at least 1, not a bool.
 * @param no_network  True when the session has no network access.
 * @return The view; NULL with a pending error on failure.
 * @exception GitLabMRDenied when no_network is set.
 * @exception ValueError when iid is not a positive integer.
 * @exception GitLabMRAuthError when the API rejects the credentials.
 * @exception GitLabMRBlocked when the project or merge request is not found.
 * @exception GitLabMRError on any other API or transport failure.
 */

sp_val *gitlab_mr_client_status(struct gitlab_mr_client *self, const sp_val *iid,
				bool no_network)
{
	int64_t number;
	sp_val *mr;

	if (no_network)
		return static_cast<sp_val*>(sp_raise(&GitLabMRDenied, "merge request status was not fetched because "
						 "network access is disabled (no-network mode)"));

	number = validate_iid(iid);

	if (sp_err())
		return NULL;

	mr = get_mr(self, number);

	return mr ? mr_view(self, mr) : NULL;
}

/**
 * @brief A field when it is a boolean, else None.
 *
 * @param value  The field.
 * @return The field, or NULL.
 */

static sp_val *bool_or_none(sp_val *value)
{
	return spv_is_bool(value) ? value : NULL;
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
 * @brief What stands between one merge request and its merge.
 *
 * The dict holds, in this order: ci_required, detailed_merge_status,
 * merge_status, has_conflicts, blocking_discussions_resolved, can_merge,
 * pipeline_id and pipeline_status; a field of the wrong type is None.
 *
 * @param self        The client.
 * @param iid         Merge request iid: an int of at least 1, not a bool.
 * @param no_network  True when the session has no network access.
 * @return The checks; NULL with a pending error on failure.
 * @exception GitLabMRDenied when no_network is set.
 * @exception ValueError when iid is not a positive integer.
 * @exception GitLabMRBlocked when the merge request does not belong to the
 *            configured project or the project's CI setting cannot be read.
 * @exception GitLabMRAuthError when the API rejects the credentials.
 * @exception GitLabMRError on any other API or transport failure.
 */

sp_val *gitlab_mr_client_checks(struct gitlab_mr_client *self, const sp_val *iid,
				bool no_network)
{
	struct sp_strv *issues;
	sp_val *mr, *pipeline, *user, *id;
	int64_t number, project_id;
	int setting;

	if (no_network)
		return static_cast<sp_val*>(sp_raise(&GitLabMRDenied, "network access disabled"));

	number = validate_iid(iid);

	if (sp_err())
		return NULL;

	mr = get_mr(self, number);

	if (!mr)
		return NULL;

	issues = check_project_binding(self, mr, number);

	if (issues->len)
		return static_cast<sp_val*>(sp_raise(&GitLabMRBlocked, "%s", sp_join("; ", issues)));

	if (!verified_project_id(mr, &project_id))
		return NULL;

	setting = require_ci_setting(self, project_id);

	if (setting < 0)
		return NULL;

	pipeline = pipeline_of(mr);

	if (!pipeline)
		pipeline = spv_dict();

	user = spv_get(mr, "user");
	id = spv_get(pipeline, "id");

	return spv_dict_of(
		"ci_required", spv_bool(setting),
		"detailed_merge_status", optional(safe_str(spv_get(mr, "detailed_merge_status"))),
		"merge_status", optional(safe_str(spv_get(mr, "merge_status"))),
		"has_conflicts", bool_or_none(spv_get(mr, "has_conflicts")),
		"blocking_discussions_resolved",
		bool_or_none(spv_get(mr, "blocking_discussions_resolved")),
		"can_merge", spv_is_dict(user) ? bool_or_none(spv_get(user, "can_merge")) : NULL,
		"pipeline_id", spv_is_int(id) || spv_is_bool(id) ? id : NULL,
		"pipeline_status", optional(safe_str(spv_get(pipeline, "status"))), NULL);
}

static int check_merge_preconditions(struct gitlab_mr_client *self, const sp_val *mr,
				     int64_t iid, const char *expected,
				     bool allow_ci_only_blocker);
static sp_val *merge_result(struct gitlab_mr_client *self, int64_t iid, const sp_val *after);

/**
 * @brief Merges a merge request only if every precondition holds.
 *
 * The request must be open, not a draft, from a feature/, fix/ or feat/
 * branch of the configured project into main, at exactly expected_sha, with
 * a successful pipeline for that commit and a mergeable status. The SHA is
 * sent as GitLab's own precondition, and approvals, conflicts and branch
 * protection are left to the server: no bypass is ever asked for.
 *
 * The result reports what the merge request is after the API accepted the
 * merge. The dict holds iid, accepted, merged, pending, state,
 * detailed_merge_status, merged_commit_sha, web_url and message.
 *
 * @param self          The client.
 * @param iid           Merge request iid: an int of at least 1, not a bool.
 * @param expected_sha  Full 40-character hex head SHA that was verified.
 * @param opts          Session gates; NULL is safe mode with nothing granted.
 * @return The merge result; NULL with a pending error on failure.
 * @exception GitLabMRDenied when the mode is unknown or safe, the network is
 *            disabled, ask mode lacks the confirmation or auto mode lacks the
 *            capability.
 * @exception ValueError when iid or expected_sha is malformed.
 * @exception GitLabMRBlocked when a precondition fails or the API refuses;
 *            nothing was mutated in the first case.
 * @exception GitLabMRAuthError when the API rejects the credentials.
 * @exception GitLabMRError on any other API or transport failure.
 */

sp_val *gitlab_mr_client_merge(struct gitlab_mr_client *self, const sp_val *iid,
			       const char *expected_sha,
			       const struct gitlab_mr_client_merge_opts *opts)
{
	static const struct gitlab_mr_client_merge_opts defaults = {};
	const char *expected, *url;
	sp_val *before, *after;
	int64_t number;

	if (!opts)
		opts = &defaults;

	if (authorize_merge(opts->mode, opts->operator_confirmed, opts->capability,
			    opts->no_network) < 0)
		return NULL;

	number = validate_iid(iid);

	if (sp_err())
		return NULL;

	expected = validate_sha(expected_sha);

	if (!expected)
		return NULL;

	url = sp_fmt("%s%lld/merge", mr_base_url(self), (long long)number);
	before = get_mr(self, number);

	if (!before || check_merge_preconditions(self, before, number, expected, false) < 0)
		return NULL;

	if (!send_request(self, "PUT", url,
			  sp_json_dumps(spv_dict_of("sha", spv_str(expected), NULL))))
		return NULL;

	/*
	 * The API accepted the request; that is not the merge. Re-read and
	 * report what the merge request actually is now.
	 */

	after = get_mr(self, number);

	return after ? merge_result(self, number, after) : NULL;
}

static bool is_ci_only_blocked(const sp_val *mr);
static int set_ci_setting(struct gitlab_mr_client *self, int64_t project_id, bool value);
static int restore_ci_setting_or_raise(struct gitlab_mr_client *self, int64_t project_id,
				       bool original);
static sp_val *wait_for_mergeable(struct gitlab_mr_client *self, int64_t iid,
				  const char *expected, int64_t attempts, double delay,
				  bool allow_ci_only);
static int execute_merge(struct gitlab_mr_client *self, int64_t iid, const char *expected);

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
 * @brief Checks and sends the cancellation of a pending pipeline.
 *
 * A distinct, explicitly selected operator action: a running, unrelated or
 * changed pipeline is never cancelled.
 *
 * @param self      The client.
 * @param before    The merge request as first read.
 * @param original  The project's CI setting.
 * @param cancel    Id of the pipeline to cancel.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRBlocked when the cancellation preconditions are not met.
 * @exception GitLabMRError and its kinds when the API refuses.
 */

static int cancel_pending(struct gitlab_mr_client *self, const sp_val *before, bool original,
			  const sp_val *cancel)
{
	sp_val *pipeline = pipeline_of(before);
	sp_val *user = spv_get(before, "user");

	if (!pipeline)
		pipeline = spv_dict();

	if (original || !is_ci_only_blocked(before) || !is_int(cancel) ||
	    spv_as_int(cancel, 0) < 1 || !spv_eq(spv_get(pipeline, "id"), cancel) ||
	    !spv_eq(spv_get(pipeline, "status"), spv_str("pending")) ||
	    !is_bool(spv_get(before, "has_conflicts"), false) ||
	    !is_bool(spv_get(before, "blocking_discussions_resolved"), true) ||
	    !spv_is_dict(user) || !is_bool(spv_get(user, "can_merge"), true))
		return SP_RAISE_INT(&GitLabMRBlocked, "pending-pipeline cancellation "
						      "preconditions not met; no mutation was made");

	/*
	 * A cancellation request is not proof that the pipeline stopped. The
	 * following merge request reads and the server's merge check decide.
	 */

	if (!send_request(self, "POST",
			  sp_fmt("%s/pipelines/%lld/cancel", project_url(self),
				 (long long)spv_as_int(cancel, 0)),
			  NULL))
		return -1;

	return 0;
}

/**
 * @brief The part of a CI-exception merge that runs under the restoration scope.
 *
 * @param self          The client.
 * @param number        The merge request iid.
 * @param expected      The expected head SHA.
 * @param project_id    The merge request's project.
 * @param original      The project's CI setting before the merge.
 * @param relax_needed  The setting has to be disabled for the merge.
 * @param after         Receives the merge request as read after the merge.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRBlocked when the setting cannot be verified as disabled
 *            or another merge check blocks the request.
 * @exception GitLabMRError and its kinds when the API refuses.
 */

static int merge_relaxed(struct gitlab_mr_client *self, int64_t number, const char *expected,
			 int64_t project_id, bool original, bool relax_needed, sp_val **after)
{
	sp_val *candidate, *user;
	int setting;

	if (relax_needed) {
		/*
		 * The restoration scope starts before the first PUT: a timeout may
		 * come after the server applied it.
		 */

		if (set_ci_setting(self, project_id, false) < 0)
			return -1;

		setting = require_ci_setting(self, project_id);

		if (setting < 0)
			return -1;

		if (setting)
			return SP_RAISE_INT(&GitLabMRBlocked,
					    "the temporary CI setting could not be verified as "
					    "disabled; merge not attempted");
	}

	/*
	 * GitLab itself must report mergeable, even when the setting was
	 * already off; every read rechecks the exact head and the structure.
	 */

	candidate = wait_for_mergeable(self, number, expected, GITLAB_MR_MERGEABLE_POLL_ATTEMPTS,
				       GITLAB_MR_MERGEABLE_POLL_INTERVAL_SECONDS,
				       !original || relax_needed);

	if (!candidate)
		return -1;

	if (is_ci_only_blocked(candidate)) {
		/*
		 * The detailed status may keep reporting an active pipeline with
		 * the requirement disabled: the ordinary merge endpoint decides.
		 */

		setting = require_ci_setting(self, project_id);

		if (setting < 0)
			return -1;

		if (setting)
			return SP_RAISE_INT(&GitLabMRBlocked, "CI requirement is not disabled");

		user = spv_get(candidate, "user");

		if (is_bool(spv_get(candidate, "has_conflicts"), true) ||
		    is_bool(spv_get(candidate, "blocking_discussions_resolved"), false) ||
		    spv_eq(spv_get(candidate, "merge_status"), spv_str("cannot_be_merged")) ||
		    (spv_is_dict(user) && is_bool(spv_get(user, "can_merge"), false)))
			return SP_RAISE_INT(&GitLabMRBlocked,
					    "another GitLab merge check blocks this request");
	}

	if (execute_merge(self, number, expected) < 0)
		return -1;

	*after = get_mr(self, number);

	return *after ? 0 : -1;
}

/**
 * @brief Operator-only merge under the explicit CI exception.
 *
 * Every precondition of the ordinary merge is re-verified, except that the
 * pipeline requirement alone no longer blocks: the head SHA must still be
 * exact and a pipeline, when one exists, must belong to it. When the
 * project requires a successful pipeline, that setting is disabled,
 * verified, and always restored afterwards, also when the merge fails or the
 * network answers ambiguously; a restoration that cannot be verified is
 * raised and never hidden by the merge outcome. A setting that was already
 * off is never changed.
 *
 * The result is the one of gitlab_mr_client_merge() with two more keys:
 * ci_setting_restored and cancel_pending_pipeline_id.
 *
 * @param self          The client.
 * @param iid           Merge request iid: an int of at least 1, not a bool.
 * @param expected_sha  Full 40-character hex head SHA that was verified.
 * @param opts          Session gates and options; NULL is safe mode.
 * @return The merge result; NULL with a pending error on failure.
 * @exception GitLabMRDenied as for gitlab_mr_client_merge().
 * @exception ValueError when iid or expected_sha is malformed.
 * @exception GitLabMRBlocked when a precondition fails, the cancellation
 *            preconditions are not met, the CI setting cannot be read or
 *            verified, or another merge check blocks the request.
 * @exception GitLabMRAuthError when the API rejects the credentials.
 * @exception GitLabMRError on any other failure, and with a message starting
 *            with "CRITICAL:" when the project setting could not be restored.
 */

sp_val *gitlab_mr_client_merge_skip_ci(struct gitlab_mr_client *self, const sp_val *iid,
				       const char *expected_sha,
				       const struct gitlab_mr_client_merge_skip_ci_opts *opts)
{
	static const struct gitlab_mr_client_merge_skip_ci_opts defaults = {};
	const char *expected;
	sp_val *before, *after = NULL, *result;
	int64_t number, project_id;
	bool original, relax_needed;
	int setting, rc;

	if (!opts)
		opts = &defaults;

	if (authorize_merge(opts->mode, opts->operator_confirmed, opts->capability,
			    opts->no_network) < 0)
		return NULL;

	number = validate_iid(iid);

	if (sp_err())
		return NULL;

	expected = validate_sha(expected_sha);

	if (!expected)
		return NULL;

	before = get_mr(self, number);

	if (!before || check_merge_preconditions(self, before, number, expected, true) < 0)
		return NULL;

	if (!verified_project_id(before, &project_id))
		return NULL;

	setting = require_ci_setting(self, project_id);

	if (setting < 0)
		return NULL;

	original = setting;

	if (opts->cancel_pending_pipeline_id &&
	    cancel_pending(self, before, original, opts->cancel_pending_pipeline_id) < 0)
		return NULL;

	relax_needed = original && is_ci_only_blocked(before);
	rc = merge_relaxed(self, number, expected, project_id, original, relax_needed, &after);

	if (relax_needed) {
		struct sp_err_state *pending = sp_err_fetch();

		if (restore_ci_setting_or_raise(self, project_id, original) < 0) {
			const char *state;

			if (!sp_err_is(&GitLabMRError))
				return NULL;

			sp_err_clear();
			state = after && spv_len(after) ? spv_to_str(optional(safe_str(
								  spv_get(after, "state"))))
							: "unknown";

			return static_cast<sp_val*>(sp_raise(&GitLabMRError,
					"CRITICAL: original project CI setting could not be "
					"restored and verified; check GitLab settings immediately "
					"(MR state=%s)",
					state));
		}

		sp_err_restore(pending);
	}

	if (rc < 0)
		return NULL;

	result = merge_result(self, number, after);

	if (!result)
		return NULL;

	spv_set_bool(result, "ci_setting_restored", relax_needed);
	spv_set(result, "cancel_pending_pipeline_id",
		opts->cancel_pending_pipeline_id ? spv_copy(opts->cancel_pending_pipeline_id)
						 : NULL);

	return result;
}

/**
 * @brief The merge request's own project id.
 *
 * This is the field the project settings GET is verified against, so the
 * setting relaxation targets exactly the merge request's project.
 *
 * @param mr   The merge request.
 * @param out  Receives the project id.
 * @return true; false with a pending error.
 * @exception GitLabMRBlocked when project_id is missing or not an integer.
 */

static bool verified_project_id(const sp_val *mr, int64_t *out)
{
	const sp_val *pid = spv_get(mr, "project_id");

	if (!is_int(pid)) {
		sp_raise(&GitLabMRBlocked, "the merge request's project_id is missing; the project "
					   "binding cannot be verified for the CI exception");

		return false;
	}

	*out = spv_as_int(pid, 0);

	return true;
}

/**
 * @brief Reads the project's pipeline requirement, for this project id only.
 *
 * A missing or non-boolean field is refused rather than guessed at.
 *
 * @param self        The client.
 * @param project_id  The merge request's project.
 * @return 1 when a successful pipeline is required, 0 when not; -1 with a
 *         pending error.
 * @exception GitLabMRBlocked when the response describes another project or
 *            the setting is not a boolean.
 * @exception GitLabMRError and its kinds when the API refuses.
 */

static int require_ci_setting(struct gitlab_mr_client *self, int64_t project_id)
{
	sp_val *payload = get_json(self, project_url(self));
	const sp_val *setting;

	if (!payload)
		return -1;

	if (!spv_eq(spv_get(payload, "id"), spv_int(project_id)))
		return SP_RAISE_INT(&GitLabMRBlocked, "the project settings response does not "
						      "describe the merge request's project");

	setting = spv_get(payload, "only_allow_merge_if_pipeline_succeeds");

	if (!spv_is_bool(setting))
		return SP_RAISE_INT(&GitLabMRBlocked,
				    "the project's only_allow_merge_if_pipeline_succeeds setting "
				    "could not be read as a boolean; the CI exception was not "
				    "attempted");

	return spv_truthy(setting) ? 1 : 0;
}

/**
 * @brief PUTs exactly this one project setting, nothing else in the body.
 *
 * @param self        The client.
 * @param project_id  The merge request's project.
 * @param value       The value to set.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRError and its kinds when the API refuses.
 */

static int set_ci_setting(struct gitlab_mr_client *self, int64_t project_id, bool value)
{
	char *body = sp_json_dumps(spv_dict_of("only_allow_merge_if_pipeline_succeeds",
					       spv_bool(value), NULL));

	return send_request(self, "PUT", project_url(self), body) ? 0 : -1;
}

/**
 * @brief Puts the setting back to its original value and verifies it.
 *
 * Any failure, an ambiguous network error included, is raised: a setting
 * whose restoration cannot be verified must be surfaced, not assumed.
 *
 * @param self        The client.
 * @param project_id  The merge request's project.
 * @param original    The original value.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRError when the restoration cannot be completed or verified.
 */

static int restore_ci_setting_or_raise(struct gitlab_mr_client *self, int64_t project_id,
				       bool original)
{
	int verified = -1;

	if (set_ci_setting(self, project_id, original) == 0)
		verified = require_ci_setting(self, project_id);

	if (verified < 0) {
		if (!sp_err_is(&GitLabMRError))
			return -1;

		sp_err_clear();

		return SP_RAISE_INT(&GitLabMRError,
				    "restoration of the project's "
				    "only_allow_merge_if_pipeline_succeeds setting could not be "
				    "completed or verified");
	}

	if ((bool)verified != original)
		return SP_RAISE_INT(&GitLabMRError,
				    "restoration of the project's "
				    "only_allow_merge_if_pipeline_succeeds setting could not be "
				    "verified via the project GET");

	return 0;
}

/**
 * @brief Whether the merge request's only blocker is the pipeline requirement.
 *
 * GitLab reports a CI-only status, the head SHA is exact and, when a
 * pipeline exists, it belongs to that same SHA. A stale pipeline SHA is a
 * stale read, never a CI-only blocker.
 *
 * @param mr  The merge request.
 * @return true when only CI blocks it.
 */

static bool is_ci_only_blocked(const sp_val *mr)
{
	const char *head;
	sp_val *pipeline;

	if (!ONE_OF(safe_str(spv_get(mr, "detailed_merge_status")), ci_only_blocked_statuses))
		return false;

	head = safe_sha(spv_get(mr, "sha"));
	pipeline = pipeline_of(mr);

	if (pipeline && !sp_streq(safe_sha(spv_get(pipeline, "sha")), head))
		return false;

	return head != NULL;
}

/**
 * @brief Re-reads the merge request until GitLab says it is mergeable, bounded and short.
 *
 * This waits only for GitLab's asynchronous status recomputation after the
 * setting changed. Every re-read re-runs the full precondition set with the
 * CI-only widening.
 *
 * @param self           The client.
 * @param iid            The merge request iid.
 * @param expected       The expected head SHA.
 * @param attempts       Reads at most.
 * @param delay          Seconds between two reads.
 * @param allow_ci_only  Accept a request that only CI blocks after the last read.
 * @return The merge request as last read; NULL with a pending error.
 * @exception GitLabMRBlocked when a precondition fails or it does not become
 *            mergeable.
 * @exception GitLabMRError and its kinds when the API refuses.
 */

static sp_val *wait_for_mergeable(struct gitlab_mr_client *self, int64_t iid,
				  const char *expected, int64_t attempts, double delay,
				  bool allow_ci_only)
{
	const char *last = NULL;
	sp_val *mr = NULL;
	int64_t attempt;

	for (attempt = 0; attempt < attempts; attempt++) {
		const char *detailed;

		mr = get_mr(self, iid);

		if (!mr || check_merge_preconditions(self, mr, iid, expected, true) < 0)
			return NULL;

		detailed = safe_str(spv_get(mr, "detailed_merge_status"));

		if (ONE_OF(detailed, mergeable_statuses))
			return mr;

		last = detailed;

		if (attempt + 1 < attempts && sp_time_sleep(delay) < 0)
			return NULL;
	}

	if (allow_ci_only && is_ci_only_blocked(mr))
		return mr;

	return static_cast<sp_val*>(sp_raise(&GitLabMRBlocked, "the merge request did not become mergeable after the "
					  "CI setting was relaxed (detailed_merge_status=%s)",
			last ? last : "unknown"));
}

/**
 * @brief Asks GitLab to merge at exactly the expected SHA, never automatically later.
 *
 * @param self      The client.
 * @param iid       The merge request iid.
 * @param expected  The expected head SHA.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRError and its kinds when the API refuses.
 */

static int execute_merge(struct gitlab_mr_client *self, int64_t iid, const char *expected)
{
	char *body = sp_json_dumps(spv_dict_of("sha", spv_str(expected), "auto_merge",
					       spv_bool(false), NULL));

	return send_request(self, "PUT", sp_fmt("%s%lld/merge", mr_base_url(self), (long long)iid),
			    body) ? 0 : -1;
}

static struct sp_strv *check_pipeline(const sp_val *mr, const char *expected,
				      bool allow_ci_only_blocker);
static struct sp_strv *check_mergeable(const sp_val *mr, bool allow_ci_only_blocker);

/**
 * @brief Gathers every failed merge precondition into one refusal.
 *
 * allow_ci_only_blocker is the CI exception's single widening: the
 * pipeline requirement no longer blocks on its own, provided the head SHA is
 * exact and the pipeline, when one exists, belongs to it.
 *
 * @param self                   The client.
 * @param mr                     The merge request.
 * @param iid                    The requested iid.
 * @param expected               The expected head SHA.
 * @param allow_ci_only_blocker  Apply the CI exception's widening.
 * @return 0; -1 with a pending error.
 * @exception GitLabMRBlocked listing every failed precondition.
 */

static int check_merge_preconditions(struct gitlab_mr_client *self, const sp_val *mr,
				     int64_t iid, const char *expected,
				     bool allow_ci_only_blocker)
{
	struct sp_strv *issues = sp_strv_new();
	const char *state = safe_str(spv_get(mr, "state"));
	const char *title = safe_str(spv_get(mr, "title"));
	const char *source = safe_str(spv_get(mr, "source_branch"));
	const char *target = safe_str(spv_get(mr, "target_branch"));
	const char *head;
	bool prefixed = false;
	size_t i;

	if (!ONE_OF(state, open_states))
		sp_strv_push(issues, sp_fmt("merge request is not open (state=%s)",
					    state ? state : "None"));

	title = title ? title : "";

	if (spv_truthy(spv_get(mr, "draft")) || sp_streq(sp_lower(sp_cpslice(title, 0, 6)), "draft:") ||
	    sp_streq(sp_lower(sp_cpslice(title, 0, 4)), "wip:"))
		sp_strv_push(issues, "merge request is a draft");

	source = source ? source : "";

	for (i = 0; i < SP_ARRAY_LEN(source_branch_prefixes); i++)
		prefixed = prefixed || sp_startswith(source, source_branch_prefixes[i]);

	if (!prefixed)
		sp_strv_push(issues, sp_fmt("source branch is not a feature/fix/feat branch "
					    "(source=%s)",
					    sp_empty(source) ? "unknown" : source));

	if (!sp_streq(target, TARGET_BRANCH))
		sp_strv_push(issues, sp_fmt("target branch is not %s (target=%s)", TARGET_BRANCH,
					    target ? target : "unknown"));

	sp_strv_extend(issues, check_project_binding(self, mr, iid));
	head = safe_sha(spv_get(mr, "sha"));

	if (!sp_streq(head, expected))
		sp_strv_push(issues, sp_fmt("head SHA does not match the expected SHA "
					    "(expected=%s, actual=%s)",
					    expected, head ? head : "unknown"));

	sp_strv_extend(issues, check_pipeline(mr, expected, allow_ci_only_blocker));
	sp_strv_extend(issues, check_mergeable(mr, allow_ci_only_blocker));

	if (issues->len)
		return SP_RAISE_INT(&GitLabMRBlocked, "merge blocked; no mutation was made: %s",
				    sp_join("; ", issues));

	return 0;
}

/**
 * @brief Checks that the merge request belongs to the configured project.
 *
 * The iid must match the one requested, the three project ids must be
 * present and equal (a missing id is an unverifiable binding), and the
 * reference, when the API gives one, must name the configured project and
 * the requested iid.
 *
 * @param self  The client.
 * @param mr    The merge request.
 * @param iid   The requested iid.
 * @return The issues found; empty when the binding holds.
 */

static struct sp_strv *check_project_binding(struct gitlab_mr_client *self, const sp_val *mr,
					     int64_t iid)
{
	static const char *const names[] = { "project_id", "target_project_id",
					     "source_project_id" };
	struct sp_strv *issues = sp_strv_new();
	const sp_val *reported_iid = spv_get(mr, "iid");
	const sp_val *ids[SP_ARRAY_LEN(names)];
	const sp_val *references;
	bool all_ints = true;
	size_t i;

	if (spv_is_bool(reported_iid) || !spv_eq(reported_iid, spv_int(iid)))
		sp_strv_push(issues, "the merge request's iid does not match the requested iid");

	for (i = 0; i < SP_ARRAY_LEN(names); i++) {
		ids[i] = spv_get(mr, names[i]);

		if (!is_int(ids[i])) {
			all_ints = false;
			sp_strv_push(issues, sp_fmt("the merge request's %s is missing; its project "
						    "binding cannot be verified",
						    names[i]));
		}
	}

	if (all_ints && !(spv_eq(ids[0], ids[1]) && spv_eq(ids[1], ids[2]))) {
		if (!spv_eq(ids[2], ids[0]))
			sp_strv_push(issues, "merge request source comes from a different project");
		else
			sp_strv_push(issues,
				     "merge request does not belong to the configured project");
	}

	references = spv_get(mr, "references");

	if (spv_is_dict(references)) {
		const sp_val *full = spv_get(references, "full");

		if (spv_is_str(full) &&
		    !sp_streq(spv_as_str(full), sp_fmt("%s!%lld", self->project, (long long)iid)))
			sp_strv_push(issues, "merge request reference does not match the configured "
					     "project");
	}

	return issues;
}

/**
 * @brief Checks the merge request's pipeline against the expected head.
 *
 * @param mr                     The merge request.
 * @param expected               The expected head SHA.
 * @param allow_ci_only_blocker  Waive the success requirement, never the
 *                               exact-SHA check.
 * @return The issues found; empty when the pipeline is acceptable.
 */

static struct sp_strv *check_pipeline(const sp_val *mr, const char *expected,
				      bool allow_ci_only_blocker)
{
	sp_val *pipeline = pipeline_of(mr);
	const char *pipeline_sha, *status;

	if (!pipeline) {
		/* With the requirement waived there is no pipeline to belong to another commit. */

		if (allow_ci_only_blocker)
			return sp_strv_new();

		return sp_strv_of("no pipeline has run for this merge request", NULL);
	}

	pipeline_sha = safe_sha(spv_get(pipeline, "sha"));

	if (!sp_streq(pipeline_sha, expected))
		return sp_strv_of(sp_fmt("the pipeline does not belong to the expected head SHA "
					 "(pipeline sha=%s)",
					 pipeline_sha ? pipeline_sha : "unknown"),
				  NULL);

	status = safe_str(spv_get(pipeline, "status"));

	if (!sp_streq(status, "success")) {
		if (allow_ci_only_blocker)
			return sp_strv_new();

		return sp_strv_of(sp_fmt("the pipeline for this SHA is not successful (pipeline "
					 "status=%s); re-check status once it finishes",
					 status ? status : "unknown"),
				  NULL);
	}

	return sp_strv_new();
}

/**
 * @brief Checks GitLab's own verdict on the merge.
 *
 * @param mr                     The merge request.
 * @param allow_ci_only_blocker  Accept a status that only CI blocks.
 * @return The issues found; empty when the request is mergeable.
 */

static struct sp_strv *check_mergeable(const sp_val *mr, bool allow_ci_only_blocker)
{
	const char *detailed = safe_str(spv_get(mr, "detailed_merge_status"));

	if (ONE_OF(detailed, mergeable_statuses))
		return sp_strv_new();

	if (allow_ci_only_blocker && ONE_OF(detailed, ci_only_blocked_statuses))
		return sp_strv_new();

	return sp_strv_of(sp_fmt("merge request is not mergeable (detailed_merge_status=%s); "
				 "approvals, conflicts and branch protection must resolve on the "
				 "GitLab side",
				 detailed ? detailed : "unknown"),
			  NULL);
}

/**
 * @brief The sanitized view of a merge request.
 *
 * @param self  The client.
 * @param mr    The merge request.
 * @return The view; NULL with a pending error.
 * @exception ValueError when its web URL cannot be split.
 */

static sp_val *mr_view(struct gitlab_mr_client *self, const sp_val *mr)
{
	sp_val *pipeline = pipeline_of(mr);
	const char *web_url;

	if (safe_web_url(spv_get(mr, "web_url"), self->base, &web_url) < 0)
		return NULL;

	return spv_dict_of(
		"iid", spv_get(mr, "iid"),
		"state", optional(safe_str(spv_get(mr, "state"))),
		"source_branch", optional(safe_str(spv_get(mr, "source_branch"))),
		"target_branch", optional(safe_str(spv_get(mr, "target_branch"))),
		"sha", optional(safe_sha(spv_get(mr, "sha"))),
		"detailed_merge_status", optional(safe_str(spv_get(mr, "detailed_merge_status"))),
		"pipeline_status",
		pipeline ? optional(safe_str(spv_get(pipeline, "status"))) : NULL,
		"pipeline_sha", pipeline ? optional(safe_sha(spv_get(pipeline, "sha"))) : NULL,
		"web_url", optional(web_url),
		"merged_commit_sha", optional(merged_commit_sha(mr)), NULL);
}

/**
 * @brief What a merge request is after the API accepted its merge.
 *
 * @param self   The client.
 * @param iid    The merge request iid.
 * @param after  The merge request as read after the merge.
 * @return The result; NULL with a pending error.
 * @exception ValueError when its web URL cannot be split.
 */

static sp_val *merge_result(struct gitlab_mr_client *self, int64_t iid, const sp_val *after)
{
	const char *state = safe_str(spv_get(after, "state"));
	bool merged = sp_streq(state, "merged");
	bool pending = !merged && ONE_OF(state, open_states);
	const char *web_url;
	sp_val *result;

	if (safe_web_url(spv_get(after, "web_url"), self->base, &web_url) < 0)
		return NULL;

	result = spv_dict_of(
		"iid", spv_int(iid), "accepted", spv_bool(true), "merged", spv_bool(merged),
		"pending", spv_bool(pending), "state", optional(state),
		"detailed_merge_status", optional(safe_str(spv_get(after, "detailed_merge_status"))),
		"merged_commit_sha", merged ? optional(merged_commit_sha(after)) : NULL,
		"web_url", optional(web_url), NULL);

	if (merged)
		spv_set_str(result, "message", "merge request merged");
	else if (pending)
		spv_set_str(result, "message",
			    "the merge request is accepted but not merged yet; re-check status");
	else
		spv_set_str(result, "message",
			    sp_fmt("the merge request is no longer open (state=%s)",
				   state ? state : "None"));

	return result;
}

/**
 * @brief Convenience for the registry wiring: builds a client from the environment.
 *
 * @param env  A dict standing for the environment; NULL reads the process environment.
 * @return The client; NULL with a pending error on failure.
 * @exception GitLabMRConfigError as for gitlab_mr_client_from_env().
 */

struct gitlab_mr_client *gitlab_mr_configure_from_env(const sp_val *env)
{
	return gitlab_mr_client_from_env(env);
}
