/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The general GitLab API: REST paths and GraphQL documents sent with the
 * operator's token to the operator's base, plus three reports built on them.
 */

#include <client/harness/gitlab_api.h>

#include <common/sp_re.h>
#include <common/sp_term.h>
#include <common/sp_url.h>

#include <algorithm>

/*
 * First path segments that name an API resource of their own; any other path
 * is relative to the configured project.
 */

static const char *const top_level[] = {
	"projects", "groups", "users", "user", "namespaces", "version", "metadata",
	"search", "todos", "issues", "issues_statistics", "merge_requests", "events",
	"snippets", "runners", "jobs", "keys", "licenses", "templates", "application",
	"applications", "topics", "personal_access_tokens", "deploy_keys", "deploy_tokens",
	"features", "hooks", "broadcast_messages", "markdown", "avatar", "admin", "sidekiq",
	"geo", "geo_nodes", "packages", "registry", "ci", "dependency_proxy", "usage_data",
	"license", "pages", "organizations", "member_roles", "audit_events", "bulk_imports",
	"import", "integrations", "experiments", "discover-cert-based-clusters",
};

static const char *const write_methods[] = { "POST", "PUT", "PATCH", "DELETE" };

/**
 * @brief Whether a string is one of a table's.
 *
 * @param value   The string.
 * @param values  The table.
 * @param count   Its length.
 * @return true when it is.
 */

static bool in_table(const char *value, const char *const *values, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
		if (sp_streq(value, values[i]))
			return true;

	return false;
}

/**
 * @brief Checks and normalises an HTTP method.
 *
 * @param method  The method, any case.
 * @return GET, POST, PUT, PATCH or DELETE; NULL with a pending error.
 * @exception ValueError for any other method.
 */

const char *gitlab_api_method(const char *method)
{
	const char *upper = sp_upper(sp_strip(sp_or(method, "GET")));

	if (sp_empty(upper))
		return "GET";

	if (sp_streq(upper, "GET") || in_table(upper, write_methods, SP_ARRAY_LEN(write_methods)))
		return upper;

	return static_cast<const char*>(sp_raise(&ValueError,
			"method must be one of GET, POST, PUT, PATCH, DELETE"));
}

/**
 * @brief Whether a normalised method changes something on the server.
 *
 * @param method  A method gitlab_api_method() returned.
 * @return true for POST, PUT, PATCH and DELETE.
 */

bool gitlab_api_method_writes(const char *method)
{
	return in_table(method, write_methods, SP_ARRAY_LEN(write_methods));
}

/**
 * @brief Whether a GraphQL document holds a mutation.
 *
 * Comments and strings are skipped; any `mutation` keyword left counts, so a
 * doubtful document is a write.
 *
 * @param query  The document.
 * @return true when it may mutate.
 */

bool gitlab_api_graphql_writes(const char *query)
{
	char *code = sp_strdup(sp_or(query, ""));

	code = Re::sub_p("\"\"\"[\\s\\S]*?\"\"\"", 0, " ", code, 0);
	code = Re::sub_p("\"(?:[^\"\\\\\\n]|\\\\.)*\"", 0, " ", code, 0);
	code = Re::sub_p("#[^\\n]*", 0, " ", code, 0);

	return Re::search_p("(?<![A-Za-z0-9_])mutation(?![A-Za-z0-9_])", 0, code) != NULL;
}

/**
 * @brief Whether a decoded path segment is a dot segment once split on '/'.
 *
 * @param segment  The segment, as the model wrote it.
 * @return true for ".", ".." or a dot segment hidden in an encoded slash.
 */

static bool dot_segment(const char *segment)
{
	struct sp_bytes raw = Url::unquote_to_bytes(segment);
	Strv *parts;
	size_t i;

	if (memchr(raw.data, 0, raw.len))
		return true;

	parts = sp_split(sp_utf8_replace((const char *)raw.data, raw.len), "/");

	for (i = 0; i < parts->len; i++)
		if (sp_streq(parts->items[i], ".") || sp_streq(parts->items[i], ".."))
			return true;

	return false;
}

/**
 * @brief Checks a model-supplied API path and expands its placeholders.
 *
 * @param client  The client giving project and group.
 * @param path    The path, with an optional query.
 * @return The path to append to the base; NULL with a pending error.
 * @exception ValueError when the path is refused.
 * @exception GitLabMRConfigError when a placeholder has no configured value.
 */

char *gitlab_api_expand_path(const GitlabMrClient *client, const char *path)
{
	char *where, *query;
	const char *first;
	Strv *segments;
	size_t i;

	path = sp_strip(sp_or(path, ""));

	if (Re::search_p("[\\x00-\\x20\\x7f\\\\#]", 0, path) || sp_contains(path, "://") ||
	    sp_startswith(path, "//"))
		return static_cast<char*>(sp_raise(&ValueError,
				"the path must be an API path relative to /api/v4, without host, "
				"whitespace, backslash or fragment (percent-encode what needs it)"));

	path = sp_lstrip_chars(path, "/");
	path = sp_removeprefix(path, "api/v4/");
	sp_partition(path, "?", &where, &query);

	if (sp_empty(where) || sp_contains(where, "@"))
		return static_cast<char*>(sp_raise(&ValueError,
				"the path must name an API resource, without userinfo"));

	segments = sp_split(where, "/");
	first = segments->items[0];

	for (i = 0; i < segments->len; i++) {
		const char *segment = segments->items[i];

		if (sp_empty(segment) || dot_segment(segment))
			return static_cast<char*>(sp_raise(&ValueError,
					"the path must not hold empty, '.' or '..' segments"));

		if (sp_streq(segment, ":id")) {
			if (!client->project)
				return static_cast<char*>(sp_raise(&GitLabMRConfigError,
						"SPEARKA_GITLAB_PROJECT is not configured; name the "
						"project in the path (projects/<url-encoded path>)"));

			segments->items[i] = Url::quote(client->project, "");
		} else if (sp_streq(segment, ":group")) {
			if (!client->group)
				return static_cast<char*>(sp_raise(&GitLabMRConfigError,
						"neither SPEARKA_GITLAB_GROUP nor SPEARKA_GITLAB_PROJECT is "
						"configured; name the group in the path"));

			segments->items[i] = Url::quote(client->group, "");
		}
	}

	where = sp_join("/", segments);

	/* A leading placeholder names its resource: ":id/x" is "projects/<id>/x". */

	if (sp_streq(first, ":id"))
		where = sp_fmt("projects/%s", where);
	else if (sp_streq(first, ":group"))
		where = sp_fmt("groups/%s", where);
	else if (!in_table(first, top_level, SP_ARRAY_LEN(top_level))) {
		if (!client->project)
			return static_cast<char*>(sp_raise(&GitLabMRConfigError,
					"SPEARKA_GITLAB_PROJECT is not configured; name the project "
					"in the path (projects/<url-encoded path>/...)"));

		where = sp_fmt("projects/%s/%s", Url::quote(client->project, ""), where);
	}

	return sp_empty(query) ? where : sp_fmt("%s?%s", where, query);
}

/**
 * @brief The path with its page parameter set.
 *
 * @param path  Path with an optional query.
 * @param page  The page.
 * @return The new path.
 */

static char *with_page(const char *path, const char *page)
{
	char *where, *query;
	Strv *kept = Strv::create();
	Strv *params;
	size_t i;

	sp_partition(path, "?", &where, &query);
	params = sp_empty(query) ? Strv::create() : sp_split(query, "&");

	for (i = 0; i < params->len; i++)
		if (!sp_startswith(params->items[i], "page="))
			kept->push(params->items[i]);

	kept->push(sp_fmt("page=%s", page));

	return sp_fmt("%s?%s", where, sp_join("&", kept));
}

/**
 * @brief Text safe for a terminal and a model: control characters but newline and tab become spaces.
 *
 * @param data  Bytes, not necessarily UTF-8.
 * @param len   Their number.
 * @return The text.
 */

static char *safe_text(const char *data, size_t len)
{
	return Re::sub_p("[\\x00-\\x08\\x0b-\\x1f\\x7f]", 0, " ", sp_utf8_replace(data, len), 0);
}

/**
 * @brief Cuts a text to a byte count, on a character boundary.
 *
 * @param text  The text.
 * @param cap   Bytes kept.
 * @return The head of the text.
 */

static char *cut(const char *text, size_t cap)
{
	size_t len = strlen(text);

	if (len <= cap)
		return sp_strdup(text);

	while (cap && ((unsigned char)text[cap] & 0xc0) == 0x80)
		cap--;

	return sp_strndup(text, cap);
}

/**
 * @brief Replaces every occurrence of the client's token.
 *
 * @param client  The client.
 * @param text    The text.
 * @return The text without the token.
 */

static char *redact(const GitlabMrClient *client, const char *text)
{
	if (!client->token || strlen(client->token) < 4)
		return sp_strdup(text);

	return sp_replace(text, client->token, "[REDACTED]");
}

/**
 * @brief Decodes one body: JSON when it parses, text otherwise.
 *
 * @param reply  The transport's reply.
 * @param data   Receives the JSON value, NULL for text.
 * @param text   Receives the text, "" for JSON.
 */

static void decode(const TransportReply *reply, sp_val **data, const char **text)
{
	const char *body = (const char *)reply->body.data;
	const char *first = sp_lstrip(body);

	*data = NULL;
	*text = "";

	if (sp_utf8_valid(body, reply->body.len) && !memchr(body, 0, reply->body.len) &&
	    (*first == '{' || *first == '[')) {
		sp_val *value = sp_json_loads(body);

		if (!sp_err() && value) {
			*data = value;

			return;
		}

		sp_err_clear();
	}

	*text = safe_text(body, reply->body.len);
}

/**
 * @brief GitLab's own message in an error body, short and safe.
 *
 * @param reply  The transport's reply.
 * @return The message; "" when the body gives none.
 */

static const char *error_message(const TransportReply *reply)
{
	static const char *const keys[] = { "message", "error", "error_description" };
	sp_val *data;
	const char *text;
	Strv *parts = Strv::create();
	size_t i;

	decode(reply, &data, &text);

	if (!spv_is_dict(data))
		return cut(sp_strip(Re::sub_p("\\s+", 0, " ", text, 0)), 300);

	for (i = 0; i < SP_ARRAY_LEN(keys); i++) {
		const sp_val *value = spv_get(data, keys[i]);

		if (value && !spv_is_none(value))
			parts->push(spv_is_str(value) ? spv_as_str(value) :
							sp_json_dumps_ex(value, SP_JSON_UNICODE | SP_JSON_COMPACT, -1));
	}

	return cut(Re::sub_p("[\\x00-\\x1f\\x7f]", 0, " ", sp_join("; ", parts), 0), 300);
}

/**
 * @brief Sends one request with the general tools' read limit.
 *
 * @param client  The client.
 * @param method  HTTP method.
 * @param url     The URL.
 * @param body    JSON text to send; NULL for none.
 * @return The transport's reply; NULL with a pending error.
 * @exception GitLabMRError on a transport failure.
 */

static TransportReply *send(GitlabMrClient *client, const char *method, const char *url,
			    const char *body)
{
	GitlabMrTransport *transport = client->transport;
	size_t max_bytes = transport->max_bytes;
	bool truncate = transport->truncate;
	sp_val *headers = spv_dict_of("PRIVATE-TOKEN", spv_str(client->token), "Accept",
				      spv_str("application/json"), NULL);
	struct sp_bytes bytes;
	TransportReply *reply;

	if (body) {
		spv_set_str(headers, "Content-Type", "application/json");
		bytes.data = (const uint8_t *)body;
		bytes.len = strlen(body);
	}

	transport->max_bytes = GITLAB_API_MAX_RESPONSE_BYTES;
	transport->truncate = true;
	reply = transport->request(method, url, headers, body ? &bytes : NULL,
				   GITLAB_MR_REQUEST_TIMEOUT_SECONDS);
	transport->max_bytes = max_bytes;
	transport->truncate = truncate;

	return reply;
}

/**
 * @brief Builds an empty reply for a method and an expanded path.
 *
 * @param method  The method.
 * @param path    The expanded path, with its query.
 * @return The reply.
 */

static GitlabApiReply *new_reply(const char *method, const char *path)
{
	GitlabApiReply *self = SP_NEW(GitlabApiReply);
	char *where, *query;

	sp_partition(path, "?", &where, &query);
	self->method = method;
	self->path = path;
	self->audit_path = where;
	self->text = "";
	self->raw = "";
	self->error = "";
	self->next_page = "";

	return self;
}

/**
 * @brief Sends one REST call, following pages of a list on request.
 *
 * @param client     The client.
 * @param method     HTTP method, any case.
 * @param path       API path.
 * @param body       JSON body; NULL or None for none.
 * @param max_pages  Pages to read; values below 1 read one.
 * @return The reply; NULL with a pending error.
 * @exception ValueError when the method or path is refused.
 * @exception GitLabMRConfigError when a placeholder has no configured value.
 * @exception GitLabMRError on a transport failure.
 */

GitlabApiReply *gitlab_api_request(GitlabMrClient *client, const char *method,
				   const char *path, const sp_val *body, int64_t max_pages)
{
	const char *json = NULL;
	GitlabApiReply *self;
	char *expanded, *current;

	method = gitlab_api_method(method);

	if (!method)
		return NULL;

	expanded = gitlab_api_expand_path(client, path);

	if (!expanded)
		return NULL;

	if (body && !spv_is_none(body)) {
		if (sp_streq(method, "GET"))
			return static_cast<GitlabApiReply*>(sp_raise(&ValueError,
					"a GET takes no body; put its parameters in the query"));

		json = sp_json_dumps_ex(body, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);

		if (!json)
			return NULL;
	}

	max_pages = std::max((int64_t)1, std::min(max_pages, (int64_t)GITLAB_API_MAX_PAGES));
	self = new_reply(method, expanded);
	self->bytes_out = json ? strlen(json) : 0;
	current = expanded;

	for (;;) {
		TransportReply *reply = send(client, method, sp_fmt("%s/%s", client->base, current),
					     json);
		sp_val *data;
		const char *text;

		if (!reply)
			return NULL;

		self->pages++;
		self->status = reply->status;
		self->bytes_in += reply->body.len;
		self->truncated = self->truncated || reply->truncated;

		if (reply->status < 200 || reply->status >= 300) {
			self->error = error_message(reply);
			self->data = NULL;
			self->text = "";
			self->next_page = "";

			return self;
		}

		decode(reply, &data, &text);
		self->raw = sp_utf8_replace((const char *)reply->body.data, reply->body.len);
		self->next_page = reply->next_page;

		if (self->pages > 1 && spv_is_list(self->data) && spv_is_list(data))
			spv_extend(self->data, data);
		else {
			self->data = data;
			self->text = text;
		}

		if (!sp_streq(method, "GET") || sp_empty(self->next_page) ||
		    !spv_is_list(self->data) || self->pages >= max_pages)
			return self;

		current = with_page(expanded, self->next_page);
	}
}

/**
 * @brief Sends one GraphQL document to the endpoint beside the API base.
 *
 * @param client     The client.
 * @param query      The document.
 * @param variables  Its variables, a dict; NULL or None for none.
 * @return The reply; NULL with a pending error.
 * @exception ValueError when the query is empty or the variables no object.
 * @exception GitLabMRError on a transport failure.
 */

GitlabApiReply *gitlab_api_graphql(GitlabMrClient *client, const char *query,
				   const sp_val *variables)
{
	sp_val *payload;
	GitlabApiReply *self;
	TransportReply *reply;
	const char *json, *root, *text;
	char *head, *tail;

	if (sp_empty(sp_strip(sp_or(query, ""))))
		return static_cast<GitlabApiReply*>(sp_raise(&ValueError, "the GraphQL query is empty"));

	if (variables && !spv_is_none(variables) && !spv_is_dict(variables))
		return static_cast<GitlabApiReply*>(sp_raise(&ValueError,
				"the GraphQL variables must be a JSON object"));

	payload = spv_dict_of("query", spv_str(query), NULL);

	if (spv_is_dict(variables))
		spv_set(payload, "variables", spv_copy(variables));

	json = sp_json_dumps_ex(payload, SP_JSON_UNICODE | SP_JSON_COMPACT, -1);

	if (!json)
		return NULL;

	/* The GraphQL endpoint is the REST one's sibling: .../api/v4 -> .../api/graphql. */

	sp_rpartition(client->base, "/", &head, &tail);
	root = sp_fmt("%s/graphql", head);
	self = new_reply("POST", "graphql");
	self->bytes_out = strlen(json);
	reply = send(client, "POST", root, json);

	if (!reply)
		return NULL;

	self->pages = 1;
	self->status = reply->status;
	self->bytes_in = reply->body.len;
	self->truncated = reply->truncated;

	if (reply->status < 200 || reply->status >= 300) {
		self->error = error_message(reply);

		return self;
	}

	decode(reply, &self->data, &text);
	self->text = text;

	if (spv_is_dict(self->data) && spv_truthy(spv_get(self->data, "errors"))) {
		const sp_val *first = spv_at(spv_get(self->data, "errors"), 0);
		const sp_val *message = spv_is_dict(first) ? spv_get(first, "message") : NULL;

		self->error = cut(Re::sub_p("[\\x00-\\x1f\\x7f]", 0, " ",
					    spv_is_str(message) ? spv_as_str(message) :
								  "GraphQL errors", 0), 300);
	}

	return self;
}

/**
 * @brief Whether the call succeeded: a 2xx status and, for GraphQL, no errors.
 *
 * @return true on success.
 */

bool GitlabApiReply::ok() const
{
	return this->status >= 200 && this->status < 300 && sp_empty(this->error);
}

/**
 * @brief What a failed status usually means, for the model's next step.
 *
 * @param status  The HTTP status.
 * @return The hint; "" when there is none.
 */

static const char *hint(int64_t status)
{
	if (status == 401)
		return " The token is missing, expired or revoked: the operator must renew it.";

	if (status == 403)
		return " The token's scope or role does not allow this (a read_api token "
		       "cannot write; some settings need the Maintainer role).";

	if (status == 404)
		return " Not found, or not visible to the token. Check the path "
		       "(a project path must be URL-encoded, or use :id).";

	return "";
}

/**
 * @brief The reply as the model reads it: one status line, then the body.
 *
 * @param client  The client whose token is redacted.
 * @param cap     Bytes of body shown.
 * @return The text.
 */

char *GitlabApiReply::render(const GitlabMrClient *client, size_t cap) const
{
	char *head, *body;
	size_t len;

	if (this->status < 200 || this->status >= 300)
		return redact(client, sp_fmt("ERROR gitlab_api: %s %s — HTTP %lld%s%s.%s",
					     this->method, this->path, (long long)this->status,
					     sp_empty(this->error) ? "" : ": ", this->error,
					     hint(this->status)));

	head = sp_fmt("%s: %s %s — HTTP %lld", this->ok() ? "OK" : "ERROR gitlab_api",
		      this->method, this->path, (long long)this->status);

	if (!this->ok())
		head = sp_fmt("%s, GraphQL error: %s", head, this->error);

	if (spv_is_list(this->data))
		head = sp_fmt("%s, %lld items", head, (long long)spv_len(this->data));

	if (this->pages > 1)
		head = sp_fmt("%s from %lld pages", head, (long long)this->pages);

	if (!sp_empty(this->next_page))
		head = sp_fmt("%s; more remain: next page %s (call again with page=%s or a "
			      "larger max_pages)", head, this->next_page, this->next_page);

	if (this->truncated)
		head = sp_cat(head, "; the body was cut at the read limit", NULL);

	body = this->data ? sp_json_dumps_ex(this->data, SP_JSON_UNICODE | SP_JSON_COMPACT, -1) :
			    sp_strdup(this->text);

	if (!body) {
		sp_err_clear();
		body = (char *)"";
	}

	body = redact(client, body);
	len = strlen(body);

	if (len > cap)
		body = sp_fmt("%s\n[... output cut: %zu of %zu bytes shown; narrow the request "
			      "with per_page, filters or a more specific path ...]",
			      cut(body, cap), strlen(cut(body, cap)), len);

	return redact(client, sp_empty(body) ? head : sp_fmt("%s\n%s", head, body));
}

/**
 * @brief One line for the audit trail: method, path without query, status, bytes.
 *
 * @return The line.
 */

char *GitlabApiReply::audit_summary() const
{
	return sp_fmt("%s %s HTTP %lld in=%zu out=%zu pages=%lld", this->method, this->audit_path,
		      (long long)this->status, this->bytes_in, this->bytes_out,
		      (long long)this->pages);
}

/**
 * @brief Raises the sanitized error of a failed reply, for the reports.
 *
 * @param reply  The failed reply.
 * @return Always NULL, with the error pending.
 * @exception GitLabMRAuthError for 401 and 403.
 * @exception GitLabMRBlocked for 404.
 * @exception GitLabMRError otherwise.
 */

static void *fail(const GitlabApiReply *reply)
{
	const struct sp_exc_type *type = reply->status == 401 || reply->status == 403 ? &GitLabMRAuthError :
				reply->status == 404 ? &GitLabMRBlocked : &GitLabMRError;

	return sp_raise(type, "GitLab refused %s %s (HTTP %lld%s%s)", reply->method,
			reply->audit_path, (long long)reply->status,
			sp_empty(reply->error) ? "" : ": ", reply->error);
}

/**
 * @brief GETs one path that must succeed.
 *
 * @param client  The client.
 * @param path    API path.
 * @return The decoded value; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when it fails.
 */

static sp_val *get(GitlabMrClient *client, const char *path)
{
	GitlabApiReply *reply = gitlab_api_request(client, "GET", path, NULL, 1);

	if (!reply)
		return NULL;

	if (!reply->ok())
		return static_cast<sp_val*>(fail(reply));

	return reply->data ? reply->data : spv_dict();
}

/**
 * @brief A field as one-line text: "-" for a missing or null value.
 *
 * @param value  The object.
 * @param key    The field.
 * @return The text.
 */

static const char *field(const sp_val *value, const char *key)
{
	const sp_val *found = spv_is_dict(value) ? spv_get(value, key) : NULL;

	if (!found || spv_is_none(found))
		return "-";

	if (spv_is_bool(found))
		return spv_truthy(found) ? "true" : "false";

	return cut(Re::sub_p("[\\x00-\\x1f\\x7f]", 0, " ", spv_to_str(found), 0), 200);
}

/**
 * @brief The latest pipeline of a ref and its jobs, as text.
 *
 * @param client  The client; it needs a configured project.
 * @param ref     Branch or tag; NULL or "" for the default branch.
 * @return The report; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when a call fails.
 */

char *gitlab_api_pipeline_report(GitlabMrClient *client, const char *ref)
{
	Strv *lines = Strv::create();
	sp_val *pipelines, *pipeline, *jobs;
	const char *id;
	int64_t i;

	if (sp_empty(sp_strip(sp_or(ref, "")))) {
		sp_val *project = get(client, ":id");

		if (!project)
			return NULL;

		ref = field(project, "default_branch");
	}

	pipelines = get(client, sp_fmt(":id/pipelines?ref=%s&per_page=1", Url::quote(ref, "")));

	if (!pipelines)
		return NULL;

	if (!spv_is_list(pipelines) || !spv_len(pipelines))
		return sp_fmt("No pipeline found for ref %s.", ref);

	id = field(spv_at(pipelines, 0), "id");
	pipeline = get(client, sp_fmt(":id/pipelines/%s", id));

	if (!pipeline)
		return NULL;

	jobs = get(client, sp_fmt(":id/pipelines/%s/jobs?per_page=100", id));

	if (!jobs)
		return NULL;

	lines->push(sp_fmt("Pipeline #%s on %s (%s): status=%s, source=%s, created=%s, "
			   "finished=%s, %s", id, ref, sp_cpslice(field(pipeline, "sha"), 0, 12),
			   field(pipeline, "status"), field(pipeline, "source"),
			   field(pipeline, "created_at"), field(pipeline, "finished_at"),
			   field(pipeline, "web_url")));

	/* GitLab lists the newest job first; the stages read better in order. */

	for (i = (int64_t)spv_len(jobs) - 1; i >= 0; i--) {
		const sp_val *job = spv_at(jobs, i);

		lines->push(sp_fmt("  [%s] %s: %s (job %s, %ss)", field(job, "stage"),
				   field(job, "name"), field(job, "status"), field(job, "id"),
				   field(job, "duration")));
	}

	if (!spv_len(jobs))
		lines->push("  (no jobs)");

	lines->push("A job's log: gitlab_job_log with its id.");

	return redact(client, sp_join("\n", lines));
}

/**
 * @brief A job log without terminal sequences, carriage-return overwrites or section markers.
 *
 * @param text  The raw log.
 * @return The clean log.
 */

static char *clean_log(const char *text)
{
	Strv *lines = sp_split(sp_term_strip_ansi(text), "\n");
	Strv *out = Strv::create();
	size_t i;

	for (i = 0; i < lines->len; i++) {
		char *line = sp_rstrip_chars(lines->items[i], "\r");
		const char *last = strrchr(line, '\r');

		if (last)
			line = sp_strdup(last + 1);

		/* A section marker alone, timestamped or not, says nothing. */

		line = Re::sub_p("section_(?:start|end):[0-9]+:\\S*", 0, "", line, 0);

		if (Re::fullmatch_p("(?:[0-9-]+T[0-9:.]+Z [0-9a-f]{2}[EO]\\+?)?\\s*", 0, line) &&
		    !Re::fullmatch_p("\\s*", 0, lines->items[i]))
			continue;

		out->push(Re::sub_p("[\\x00-\\x08\\x0b-\\x1f\\x7f]", 0, "", line, 0));
	}

	return sp_join("\n", out);
}

/**
 * @brief The end of one job's log, cleaned of terminal sequences, as text.
 *
 * @param client      The client; it needs a configured project.
 * @param job_id      The job.
 * @param tail_bytes  Bytes of the end kept; clamped to GITLAB_API_LOG_TAIL_MAX.
 * @return The report; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when a call fails.
 */

char *gitlab_api_job_log(GitlabMrClient *client, int64_t job_id, int64_t tail_bytes)
{
	GitlabApiReply *trace;
	sp_val *job;
	const char *log;
	char *head;
	size_t len, start;

	if (job_id < 1)
		return static_cast<char*>(sp_raise(&ValueError, "the job id must be a positive integer"));

	if (tail_bytes < 1)
		tail_bytes = GITLAB_API_LOG_TAIL_BYTES;

	tail_bytes = std::min(tail_bytes, (int64_t)GITLAB_API_LOG_TAIL_MAX);
	job = get(client, sp_fmt(":id/jobs/%lld", (long long)job_id));

	if (!job)
		return NULL;

	trace = gitlab_api_request(client, "GET", sp_fmt(":id/jobs/%lld/trace", (long long)job_id),
				   NULL, 1);

	if (!trace)
		return NULL;

	if (!trace->ok())
		return static_cast<char*>(fail(trace));

	log = clean_log(trace->raw);
	len = strlen(log);
	head = sp_fmt("Job %lld %s [%s] on %s: status=%s, pipeline %s, %s", (long long)job_id,
		      field(job, "name"), field(job, "stage"), field(job, "ref"),
		      field(job, "status"), field(spv_get(job, "pipeline"), "id"),
		      field(job, "web_url"));

	if (trace->truncated)
		head = sp_cat(head, "\n[the log is larger than the read limit: this is the end of "
				    "its first part]", NULL);

	if (len > (size_t)tail_bytes) {
		const char *newline;

		start = len - (size_t)tail_bytes;
		newline = strchr(log + start, '\n');

		if (newline)
			start = (size_t)(newline + 1 - log);

		head = sp_fmt("%s\n[... %zu earlier bytes of the log omitted ...]", head, start);
		log += start;
	}

	return redact(client, sp_fmt("%s\n%s", head, log));
}

/**
 * @brief The conventional gitlab.io address of a gitlab.com project's Pages.
 *
 * @param project  The project path.
 * @return The address.
 */

static char *conventional_pages_url(const char *project)
{
	char *top, *rest;

	sp_partition(project, "/", &top, &rest);

	return sp_fmt("https://%s.gitlab.io/%s", sp_lower(top), rest);
}

/**
 * @brief The project's GitLab Pages: settings, deployment and latest pages job, as text.
 *
 * @param client  The client; it needs a configured project.
 * @return The report; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when the project cannot be read.
 */

char *gitlab_api_pages_report(GitlabMrClient *client)
{
	Strv *lines = Strv::create();
	GitlabApiReply *pages, *jobs;
	sp_val *project;
	const sp_val *latest = NULL, *success = NULL;
	size_t i;

	project = get(client, ":id");

	if (!project)
		return NULL;

	lines->push(sp_fmt("Project %s: visibility=%s, pages_access_level=%s, default branch %s",
			   field(project, "path_with_namespace"), field(project, "visibility"),
			   field(project, "pages_access_level"), field(project, "default_branch")));

	/* "enabled" gives the Pages the project's own visibility. */

	if (sp_streq(field(project, "pages_access_level"), "private") ||
	    (sp_streq(field(project, "pages_access_level"), "enabled") &&
	     !sp_streq(field(project, "visibility"), "public")))
		lines->push("  Pages are access-controlled: visitors must sign in, so fetching "
			    "the site anonymously is refused (403 or a sign-in redirect).");

	pages = gitlab_api_request(client, "GET", ":id/pages", NULL, 1);

	if (!pages)
		return NULL;

	if (pages->ok()) {
		const sp_val *deployments = spv_get(pages->data, "deployments");

		lines->push(sp_fmt("Pages site: %s (force_https=%s, unique domain=%s)",
				   field(pages->data, "url"), field(pages->data, "force_https"),
				   field(pages->data, "is_unique_domain_enabled")));

		for (i = 0; spv_is_list(deployments) && i < spv_len(deployments); i++) {
			const sp_val *deployment = spv_at(deployments, (int64_t)i);

			lines->push(sp_fmt("  deployment %s: created %s, prefix %s",
					   field(deployment, "url"), field(deployment, "created_at"),
					   field(deployment, "path_prefix")));
		}
	} else {
		lines->push(sp_fmt("Pages API: HTTP %lld%s%s (404: no deployment, or Pages "
				   "disabled; 403: the endpoint needs the Maintainer role)",
				   (long long)pages->status, sp_empty(pages->error) ? "" : ": ",
				   pages->error));

		if (sp_startswith(client->base, "https://gitlab.com/"))
			lines->push(sp_fmt("  Conventional address (unverified): %s",
					   conventional_pages_url(field(project, "path_with_namespace"))));
	}

	jobs = gitlab_api_request(client, "GET", ":id/jobs?per_page=100", NULL, 1);

	if (!jobs)
		return NULL;

	if (!jobs->ok()) {
		lines->push(sp_fmt("Jobs: HTTP %lld%s%s", (long long)jobs->status,
				   sp_empty(jobs->error) ? "" : ": ", jobs->error));

		return redact(client, sp_join("\n", lines));
	}

	for (i = 0; spv_is_list(jobs->data) && i < spv_len(jobs->data); i++) {
		const sp_val *job = spv_at(jobs->data, (int64_t)i);
		const char *name = field(job, "name");

		if (!sp_streq(name, "pages") && !sp_startswith(name, "pages:"))
			continue;

		if (!latest)
			latest = job;

		if (!success && sp_streq(field(job, "status"), "success"))
			success = job;
	}

	if (!latest)
		lines->push("No pages job among the 100 most recent jobs.");

	if (latest)
		lines->push(sp_fmt("Latest pages job %s: status=%s, ref %s, finished %s, pipeline "
				   "%s, %s", field(latest, "id"), field(latest, "status"),
				   field(latest, "ref"), field(latest, "finished_at"),
				   field(spv_get(latest, "pipeline"), "id"), field(latest, "web_url")));

	if (success && success != latest)
		lines->push(sp_fmt("Last successful pages job %s: ref %s, finished %s",
				   field(success, "id"), field(success, "ref"),
				   field(success, "finished_at")));

	return redact(client, sp_join("\n", lines));
}
