/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The general GitLab API: any REST path under the configured API base, any
 * method, and the GraphQL endpoint beside it.
 *
 * The host, the base and the token are operator configuration, reused from
 * the merge request adapter; a model names a path relative to /api/v4 only.
 * The token's own scope is the boundary: no endpoint is singled out. The
 * token never appears in a rendered reply or an audit summary.
 */

#ifndef HARNESS_GITLAB_API_H
#define HARNESS_GITLAB_API_H

#include <client/harness/gitlab_mr.h>

class GitlabApiReply;

/** Pages one call may follow. */

#define GITLAB_API_MAX_PAGES 10

/** Bytes of a rendered reply handed to the model. */

#define GITLAB_API_OUTPUT_BYTES (24 * 1024)

/** Largest body read from one API request in the general tools. */

#define GITLAB_API_MAX_RESPONSE_BYTES (8 * 1024 * 1024)

/** Bytes of a job log's tail shown by default, and at most. */

#define GITLAB_API_LOG_TAIL_BYTES 8000
#define GITLAB_API_LOG_TAIL_MAX 64000

/**
 * @brief The outcome of one general API call, whatever its HTTP status.
 */

class GitlabApiReply {
public:
	int64_t status;         /**< HTTP status of the last request. */
	const char *method;     /**< Method, upper case; POST for GraphQL. */
	const char *path;       /**< Path after expansion, with its query. */
	const char *audit_path; /**< Path after expansion, without its query. */
	sp_val *data;           /**< Decoded JSON, lists joined across pages; NULL for text. */
	const char *text;       /**< The body as text when it is not JSON; "" otherwise. */
	const char *raw;        /**< The last body as received, invalid UTF-8 replaced. */
	const char *error;      /**< GitLab's own message on a failure; "" otherwise. */
	const char *next_page;  /**< The page that continues the list; "" when none. */
	int64_t pages;          /**< Pages read. */
	size_t bytes_in;        /**< Body bytes received. */
	size_t bytes_out;       /**< Body bytes sent. */
	bool truncated;         /**< A body was cut at the read limit. */

	/**
	 * @brief Whether the call succeeded: a 2xx status and, for GraphQL, no errors.
	 *
	 * @return true on success.
	 */

	bool ok() const;

	/**
	 * @brief The reply as the model reads it: one status line, then the body.
	 *
	 * The body is compact JSON or the text, cut to @p cap bytes with a marker
	 * saying how to narrow the request. The client's token is redacted.
	 *
	 * @param client  The client whose token is redacted.
	 * @param cap     Bytes of body shown.
	 * @return The text.
	 */

	char *render(const GitlabMrClient *client, size_t cap) const;

	/**
	 * @brief One line for the audit trail: method, path without query, status, bytes.
	 *
	 * @return The line.
	 */

	char *audit_summary() const;
};

/**
 * @brief Checks and normalises an HTTP method.
 *
 * @param method  The method, any case.
 * @return GET, POST, PUT, PATCH or DELETE; NULL with a pending error.
 * @exception ValueError for any other method.
 */

const char *gitlab_api_method(const char *method);

/**
 * @brief Whether a normalised method changes something on the server.
 *
 * @param method  A method gitlab_api_method() returned.
 * @return true for POST, PUT, PATCH and DELETE.
 */

bool gitlab_api_method_writes(const char *method);

/**
 * @brief Whether a GraphQL document holds a mutation.
 *
 * Comments and strings are skipped; any `mutation` keyword left counts, so a
 * doubtful document is a write.
 *
 * @param query  The document.
 * @return true when it may mutate.
 */

bool gitlab_api_graphql_writes(const char *query);

/**
 * @brief Checks a model-supplied API path and expands its placeholders.
 *
 * The path is relative to the API base; a leading "/" or "api/v4/" is
 * dropped. A segment ":id" becomes the URL-encoded configured project and
 * ":group" the configured group; a path whose first segment is no top-level
 * API resource is taken relative to the configured project. An absolute URL,
 * a backslash, a fragment, userinfo, whitespace, control characters, empty
 * segments and "." or ".." segments (also percent-encoded) are refused.
 *
 * @param client  The client giving project and group.
 * @param path    The path, with an optional query.
 * @return The path to append to the base; NULL with a pending error.
 * @exception ValueError when the path is refused.
 * @exception GitLabMRConfigError when a placeholder has no configured value.
 */

char *gitlab_api_expand_path(const GitlabMrClient *client, const char *path);

/**
 * @brief Sends one REST call, following pages of a list on request.
 *
 * Pages are followed only for GET, through GitLab's X-Next-Page header,
 * up to @p max_pages (at most GITLAB_API_MAX_PAGES). An HTTP error is a reply,
 * not an error, so the caller can show and audit it.
 *
 * @param client     The client.
 * @param method     HTTP method, any case.
 * @param path       API path, as gitlab_api_expand_path() takes it.
 * @param body       JSON body; NULL or None for none.
 * @param max_pages  Pages to read; values below 1 read one.
 * @return The reply; NULL with a pending error.
 * @exception ValueError when the method or path is refused.
 * @exception GitLabMRConfigError when a placeholder has no configured value.
 * @exception GitLabMRError on a transport failure.
 */

GitlabApiReply *gitlab_api_request(GitlabMrClient *client, const char *method,
				   const char *path, const sp_val *body, int64_t max_pages);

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
				   const sp_val *variables);

/**
 * @brief The latest pipeline of a ref and its jobs, as text.
 *
 * @param client  The client; it needs a configured project.
 * @param ref     Branch or tag; NULL or "" for the default branch.
 * @return The report; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when a call fails.
 */

char *gitlab_api_pipeline_report(GitlabMrClient *client, const char *ref);

/**
 * @brief The end of one job's log, cleaned of terminal sequences, as text.
 *
 * @param client      The client; it needs a configured project.
 * @param job_id      The job.
 * @param tail_bytes  Bytes of the end kept; clamped to GITLAB_API_LOG_TAIL_MAX.
 * @return The report; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when a call fails.
 */

char *gitlab_api_job_log(GitlabMrClient *client, int64_t job_id, int64_t tail_bytes);

/**
 * @brief The project's GitLab Pages: settings, deployment and latest pages job, as text.
 *
 * A Pages endpoint the token may not read is reported, not raised.
 *
 * @param client  The client; it needs a configured project.
 * @return The report; NULL with a pending error.
 * @exception GitLabMRAuthError, GitLabMRBlocked, GitLabMRError when the project cannot be read.
 */

char *gitlab_api_pages_report(GitlabMrClient *client);

#endif
