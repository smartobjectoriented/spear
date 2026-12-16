/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Controller-side GitHub pull request status and merge adapter.
 *
 * The adapter touches one operator-configured repository only
 * (SPEAR_GITHUB_OWNER and SPEAR_GITHUB_REPO), with a token taken from
 * SPEAR_GITHUB_TOKEN or SPEAR_GITHUB_TOKEN_FILE. None of the three is ever
 * supplied by a model.
 *
 * The token is only ever sent as the Authorization request header. Requests
 * go only to URLs built from the configured base and repository. Error
 * messages are fixed, sanitized text: no credential, no raw response body,
 * no header.
 */

#ifndef HARNESS_GITHUB_MR_H
#define HARNESS_GITHUB_MR_H

#include <common/sp.h>

class GithubMrClient;
class GithubMrTransport;
class GithubTransportReply;
class GithubUrllibTransport;

/** API base used when the operator configured none. */

#define GITHUB_MR_DEFAULT_BASE_URL "https://api.github.com"

/** Timeout of one API request, in seconds. */

#define GITHUB_MR_REQUEST_TIMEOUT_SECONDS 15.0

/** Largest response body accepted from the API, in bytes. */

#define GITHUB_MR_MAX_RESPONSE_BYTES (256 * 1024)

/** Largest token file read, in bytes: far above any real token. */

#define GITHUB_MR_MAX_TOKEN_FILE_BYTES 4096

/** Sanitized adapter failure; the message never carries credentials or a raw response body. */

SP_EXC_DECLARE(GitHubMRError);

/** Missing or invalid operator configuration. */

SP_EXC_DECLARE(GitHubMRConfigError);

/** The GitHub API rejected the configured credentials. */

SP_EXC_DECLARE(GitHubMRAuthError);

/** The operation is denied by session policy (mode or no-network). */

SP_EXC_DECLARE(GitHubMRDenied);

/** An actionable precondition failed; nothing was mutated. */

SP_EXC_DECLARE(GitHubMRBlocked);

/**
 * @brief Session execution modes, as supplied by the caller.
 */

enum github_mode {
	GITHUB_MODE_SAFE, /**< "safe": a merge is denied. */
	GITHUB_MODE_ASK,  /**< "ask": a merge needs the operator's confirmation. */
	GITHUB_MODE_AUTO, /**< "auto": a merge needs the dedicated merge capability. */
};

/**
 * @brief Reads a mode from its value, ignoring case and surrounding whitespace.
 *
 * @param value  The mode as text; NULL is not a mode.
 * @param out    Receives the mode on success.
 * @return true on success; false with a pending error otherwise.
 * @exception GitHubMRDenied when the value names no mode.
 */

bool github_mode_parse(const char *value, enum github_mode *out);

/**
 * @brief One HTTP reply: a status code and the raw body bytes.
 */

class GithubTransportReply {
public:
	int64_t status;       /**< HTTP status code. */
	struct sp_bytes body; /**< Raw body; empty when there is none. */

	/**
	 * @brief Builds a reply.
	 *
	 * @param status  HTTP status code.
	 * @param body    Body bytes; NULL for an empty body.
	 * @param len     Number of body bytes.
	 * @return The reply.
	 */

	static GithubTransportReply *create(int64_t status, const uint8_t *body, size_t len);

	/**
	 * @brief The reply's body decoded as JSON.
	 *
	 * An empty body reads as an empty object. A JSON null is NULL without a
	 * pending error: test sp_err() to tell it from a failure.
	 *
	 * @return The decoded value; NULL with a pending error on failure.
	 * @exception GitHubMRError when the body is not valid UTF-8 JSON.
	 */

	sp_val *json() const;
};

/**
 * @brief Interface the client talks to; injectable so tests can mock it.
 */

class GithubMrTransport : public Object {
public:
	/**
	 * @brief Builds the bare interface, whose request is not implemented.
	 *
	 * @return A transport whose request() is not implemented.
	 */

	static GithubMrTransport *create();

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
	 * @exception NotImplementedError in the bare interface.
	 */

	virtual GithubTransportReply *request(const char *method, const char *url,
					      const sp_val *headers, const struct sp_bytes *body,
					      double timeout);
};

/**
 * @brief Bounded, HTTPS-only transport that never follows a redirect.
 */

class GithubUrllibTransport : public GithubMrTransport {
public:
	/**
	 * @brief Builds the HTTPS transport.
	 *
	 * @return The transport; its base is what a client takes.
	 */

	static GithubUrllibTransport *create();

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

	GithubTransportReply *request(const char *method, const char *url, const sp_val *headers,
				      const struct sp_bytes *body, double timeout) override;
};

/**
 * @brief Reads pull request state and merges, against one configured GitHub repository only.
 *
 * Opaque: it holds the owner/repo, the token, the validated base URL and
 * the transport.
 */

class GithubMrClient {
public:
	const char *owner;                 /**< Configured repository owner. */
	const char *repo;                  /**< Configured repository name. */
	const char *token;                 /**< Access token; sent as a header only. */
	const char *base;                  /**< Validated API base, without trailing slash. */
	GithubMrTransport *transport;      /**< Where requests go. */

	/**
	 * @brief Builds a client for one repository.
	 *
	 * @param owner     Repository owner.
	 * @param repo      Repository name.
	 * @param token     Access token; surrounding whitespace is ignored.
	 * @param base_url  HTTPS API base; NULL or blank selects
	 *                  GITHUB_MR_DEFAULT_BASE_URL.
	 * @param transport Transport to use; NULL selects the HTTPS transport.
	 * @return The client; NULL with a pending error on failure.
	 * @exception GitHubMRConfigError when the owner or repo is malformed, the token
	 *            is empty, or the base URL is not a bare HTTPS host.
	 */

	static GithubMrClient *create(const char *owner, const char *repo, const char *token,
				      const char *base_url, GithubMrTransport *transport);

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

	static GithubMrClient *from_env(const sp_val *env);

	/**
	 * @brief A sanitized view of one pull request.
	 *
	 * The dict holds, in this order: number, state, head_ref, base_ref,
	 * head_sha, mergeable_state, web_url and merged; a field the API did not
	 * give, or gave in an unusable form, is None.
	 *
	 * @param number      Pull request number: an int of at least 1, not a bool.
	 * @param no_network  True when the session has no network access.
	 * @return The view; NULL with a pending error on failure.
	 * @exception GitHubMRDenied when no_network is set.
	 * @exception ValueError when number is not a positive integer.
	 * @exception GitHubMRAuthError when the API rejects the credentials.
	 * @exception GitHubMRBlocked when the repository or pull request is not found.
	 * @exception GitHubMRError on any other API or transport failure.
	 */

	sp_val *status(const sp_val *number, bool no_network);

	/**
	 * @brief What stands between one pull request and its merge.
	 *
	 * The dict holds, in this order: mergeable, mergeable_state, head_sha,
	 * combined_status, check_runs_ok, all_checks_pass; a field of the wrong
	 * type is None.
	 *
	 * @param number      Pull request number: an int of at least 1, not a bool.
	 * @param no_network  True when the session has no network access.
	 * @return The checks; NULL with a pending error on failure.
	 * @exception GitHubMRDenied when no_network is set.
	 * @exception ValueError when number is not a positive integer.
	 * @exception GitHubMRBlocked when the pull request does not belong to the
	 *            configured repository or its status cannot be verified.
	 * @exception GitHubMRAuthError when the API rejects the credentials.
	 * @exception GitHubMRError on any other API or transport failure.
	 */

	sp_val *checks(const sp_val *number, bool no_network);

	/**
	 * @brief Merges a pull request only if every precondition holds.
	 *
	 * The request must be open, not a draft, from a feature/, fix/ or feat/
	 * branch of the configured repository into main, at exactly expected_sha,
	 * with all CI checks green for that commit and an explicitly mergeable
	 * status. The SHA is sent as GitHub's own precondition.
	 *
	 * The result reports what the pull request is after the API accepted the
	 * merge. The dict holds number, accepted, merged, pending, state,
	 * mergeable_state, web_url and message.
	 *
	 * @param number        Pull request number: an int of at least 1, not a bool.
	 * @param expected_sha  Full 40-character hex head SHA that was verified.
	 * @param opts          Session gates; NULL is safe mode with nothing granted.
	 * @return The merge result; NULL with a pending error on failure.
	 * @exception GitHubMRDenied when the mode is unknown or safe, the network is
	 *            disabled, ask mode lacks the confirmation or auto mode lacks the
	 *            capability.
	 * @exception ValueError when number or expected_sha is malformed.
	 * @exception GitHubMRBlocked when a precondition fails or the API refuses;
	 *            nothing was mutated in the first case.
	 * @exception GitHubMRAuthError when the API rejects the credentials.
	 * @exception GitHubMRError on any other API or transport failure.
	 */

	sp_val *merge(const sp_val *number, const char *expected_sha,
		      const struct github_mr_client_merge_opts *opts);
};

/**
 * @brief Session gates of GithubMrClient::merge().
 */

struct github_mr_client_merge_opts {
	const char *mode;        /**< Session mode as text; NULL is "safe". */
	bool operator_confirmed; /**< The operator confirmed this merge (ask mode). */
	bool capability;         /**< The dedicated merge capability is granted (auto mode). */
	bool no_network;         /**< The session has no network access. */
};

/**
 * @brief Convenience for the registry wiring: builds a client from the environment.
 *
 * @param env  A dict standing for the environment; NULL reads the process environment.
 * @return The client; NULL with a pending error on failure.
 * @exception GitHubMRConfigError as for GithubMrClient::from_env().
 */

GithubMrClient *github_mr_configure_from_env(const sp_val *env);

#endif