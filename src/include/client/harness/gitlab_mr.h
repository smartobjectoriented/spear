/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/*
 * Controller-side GitLab merge request status and merge adapter.
 *
 * The adapter touches one operator-configured project only
 * (SPEAR_GITLAB_PROJECT), with a token taken from SPEAR_GITLAB_TOKEN or
 * SPEAR_GITLAB_TOKEN_FILE and a strict HTTPS base (SPEAR_GITLAB_BASE_URL,
 * https://gitlab.com/api/v4 by default). None of the three is ever supplied
 * by a model.
 *
 * The token is only ever sent as the PRIVATE-TOKEN request header. Requests
 * go only to URLs built from the configured base, the configured project and
 * a merge request iid. Error messages are fixed, sanitized text: no
 * credential, no raw response body, no header.
 *
 * A merge is refused unless every precondition holds, re-reads the merge
 * request once the API accepted it and reports what the request actually is.
 * Nothing is retried after a mutation. The CI exception is a separate entry,
 * reachable from the operator command only, which relaxes the project's
 * pipeline requirement for the merge and always restores it.
 */

#ifndef HARNESS_GITLAB_MR_H
#define HARNESS_GITLAB_MR_H

#include <common/sp.h>

/** API base used when the operator configured none. */

#define GITLAB_MR_DEFAULT_BASE_URL "https://gitlab.com/api/v4"

/** Host whose web links may always be shown, beside the configured one. */

#define GITLAB_MR_ALLOWED_DEFAULT_HOST "gitlab.com"

/** Timeout of one API request, in seconds. */

#define GITLAB_MR_REQUEST_TIMEOUT_SECONDS 15.0

/** Largest response body accepted from the API, in bytes. */

#define GITLAB_MR_MAX_RESPONSE_BYTES (256 * 1024)

/** Largest token file read, in bytes: far above any real token. */

#define GITLAB_MR_MAX_TOKEN_FILE_BYTES 4096

/** Reads of the merge request while GitLab recomputes its merge status. */

#define GITLAB_MR_MERGEABLE_POLL_ATTEMPTS 6

/** Pause between two of those reads, in seconds. */

#define GITLAB_MR_MERGEABLE_POLL_INTERVAL_SECONDS 0.5

/** Sanitized adapter failure; the message never carries credentials or a raw response body. */

SP_EXC_DECLARE(GitLabMRError);

/** Missing or invalid operator configuration. */

SP_EXC_DECLARE(GitLabMRConfigError);

/** The GitLab API rejected the configured credentials. */

SP_EXC_DECLARE(GitLabMRAuthError);

/** The operation is denied by session policy (mode or no-network). */

SP_EXC_DECLARE(GitLabMRDenied);

/** An actionable precondition failed; nothing was mutated. */

SP_EXC_DECLARE(GitLabMRBlocked);

/**
 * @brief Session execution modes, as supplied by the caller.
 */

enum mode {
	MODE_SAFE, /**< "safe": a merge is denied. */
	MODE_ASK,  /**< "ask": a merge needs the operator's confirmation. */
	MODE_AUTO, /**< "auto": a merge needs the dedicated merge capability. */
};

/**
 * @brief The value of a mode: "safe", "ask" or "auto".
 *
 * @param mode  The mode.
 * @return Its value, a static string.
 */

const char *mode_str(enum mode mode);

/**
 * @brief Reads a mode from its value, ignoring case and surrounding whitespace.
 *
 * @param value  The mode as text; NULL is not a mode.
 * @param out    Receives the mode on success.
 * @return true on success; false with a pending error otherwise.
 * @exception GitLabMRDenied when the value names no mode.
 */

bool mode_parse(const char *value, enum mode *out);

/**
 * @brief One HTTP reply: a status code and the raw body bytes.
 */

struct transport_reply {
	int64_t status;       /**< HTTP status code. */
	struct sp_bytes body; /**< Raw body; empty when there is none. */
};

/**
 * @brief Builds a reply.
 *
 * @param status  HTTP status code.
 * @param body    Body bytes; NULL for an empty body.
 * @param len     Number of body bytes.
 * @return The reply.
 */

struct transport_reply *transport_reply_new(int64_t status, const uint8_t *body, size_t len);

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

sp_val *transport_reply_json(const struct transport_reply *self);

/**
 * @brief Performs one HTTP exchange for a transport.
 *
 * @param self     The transport's own state.
 * @param method   HTTP method, e.g. "GET" or "PUT".
 * @param url      Absolute URL of the request.
 * @param headers  Request headers, a dict of strings in sending order.
 * @param body     Request body; NULL when the request has none.
 * @param timeout  Timeout of the exchange, in seconds.
 * @return The reply, whatever its status; NULL with a pending error on failure.
 */

typedef struct transport_reply *(*gitlab_mr_request_fn)(void *self, const char *method,
							const char *url, const sp_val *headers,
							const struct sp_bytes *body,
							double timeout);

/**
 * @brief Interface the client talks to; injectable so tests can mock it.
 */

struct gitlab_mr_transport {
	gitlab_mr_request_fn request; /**< NULL in the bare interface. */
	void *self;                   /**< Passed back to request. */
};

/**
 * @brief Builds the bare interface, whose request is not implemented.
 *
 * @return A transport with no request function.
 */

struct gitlab_mr_transport *gitlab_mr_transport_new(void);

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
						    const struct sp_bytes *body, double timeout);

/**
 * @brief Bounded, HTTPS-only transport that never follows a redirect.
 */

struct urllib_transport {
	struct gitlab_mr_transport base; /**< First member: usable wherever a transport is asked. */
};

/**
 * @brief Builds the HTTPS transport.
 *
 * @return The transport; its base is what a client takes.
 */

struct urllib_transport *urllib_transport_new(void);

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
						 double timeout);

/**
 * @brief Reads merge request state and merges, against one configured GitLab project only.
 *
 * Opaque: it holds the project path, the token, the validated base URL and
 * the transport.
 */

struct gitlab_mr_client;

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
					      struct gitlab_mr_transport *transport);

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

struct gitlab_mr_client *gitlab_mr_client_from_env(const sp_val *env);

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
				bool no_network);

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
				bool no_network);

/**
 * @brief Session gates of gitlab_mr_client_merge().
 */

struct gitlab_mr_client_merge_opts {
	const char *mode;        /**< Session mode as text; NULL is "safe". */
	bool operator_confirmed; /**< The operator confirmed this merge (ask mode). */
	bool capability;         /**< The dedicated merge capability is granted (auto mode). */
	bool no_network;         /**< The session has no network access. */
};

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
			       const struct gitlab_mr_client_merge_opts *opts);

/**
 * @brief Session gates and options of gitlab_mr_client_merge_skip_ci().
 */

struct gitlab_mr_client_merge_skip_ci_opts {
	const char *mode;        /**< Session mode as text; NULL is "safe". */
	bool operator_confirmed; /**< The operator confirmed this merge (ask mode). */
	bool capability;         /**< The dedicated merge capability is granted (auto mode). */
	bool no_network;         /**< The session has no network access. */
	const sp_val *cancel_pending_pipeline_id; /**< Pending pipeline to cancel; NULL for none. */
};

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
				       const struct gitlab_mr_client_merge_skip_ci_opts *opts);

/**
 * @brief Convenience for the registry wiring: builds a client from the environment.
 *
 * @param env  A dict standing for the environment; NULL reads the process environment.
 * @return The client; NULL with a pending error on failure.
 * @exception GitLabMRConfigError as for gitlab_mr_client_from_env().
 */

struct gitlab_mr_client *gitlab_mr_configure_from_env(const sp_val *env);

#endif
