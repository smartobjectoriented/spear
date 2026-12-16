/* SPDX-License-Identifier: GPL-2.0 */
/* Copyright (C) 2026 heig-vd */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The model reviewers and repair architects of the supervisor.
 *
 * The local reviewer sends one OpenAI-compatible completion to the operator's
 * own loopback endpoint (SPEAR_API_BASE, SPEAR_MODEL_NAME): no external API,
 * no credential, no remote fallback. The OpenAI reviewer is a separate,
 * explicitly selected provider reached at its fixed HTTPS endpoint with the
 * operator's key. Both are shown the operator's item and the attributed
 * evidence of the current turn, labelled as untrusted data, and must answer
 * one JSON object:
 *
 *     {"verdict": "pass"|"fail"|"ambiguous", "rationale": "...",
 *      "citations": ["<tool recorded this turn>", ...]}
 *
 * Anything else (malformed JSON, another verdict, a pass citing nothing or a
 * tool the turn never recorded, a timeout, a transport failure) is
 * conservative: the verdict is "ambiguous" or the review is unavailable, and
 * the item waits for the operator.
 *
 * The repair architects answer one bounded question for one failed item: may
 * it take one more scoped attempt, and with what corrective instruction.
 */

#ifndef SUPERVISOR_LOCAL_SUPERVISOR_REVIEW_H
#define SUPERVISOR_LOCAL_SUPERVISOR_REVIEW_H

#include <common/sp.h>

/**
 * @brief The endpoint and model SPEAR's own chat uses when nothing names another.
 */

#define LOCAL_SUPERVISOR_REVIEW_DEFAULT_API_BASE "http://127.0.0.1:8080/v1"
#define LOCAL_SUPERVISOR_REVIEW_DEFAULT_MODEL "qwen4"

/**
 * @brief The hosts a local review endpoint may be reached at: loopback only.
 *
 * @return The set "127.0.0.1", "::1", "localhost".
 */

const Set *local_supervisor_review_local_hosts(void);

/**
 * @brief The review endpoint is not one this reviewer may call.
 *
 * Not loopback, no model named where one is required, or no key. Refused at
 * configuration, before any call.
 */

SP_EXC_DECLARE(ReviewConfigError);

/**
 * @brief Bounds of one review, in characters.
 *
 * The prompt is cut from the front (evidence first, objective last, so the
 * objective survives), and every tool result shown to the model is cut to
 * RESULT_CHARS with the cut said out loud.
 */

#define LOCAL_SUPERVISOR_REVIEW_MAX_PROMPT_CHARS 24000
#define LOCAL_SUPERVISOR_REVIEW_RESULT_CHARS 6000
#define LOCAL_SUPERVISOR_REVIEW_MAX_CITATIONS 8
#define LOCAL_SUPERVISOR_REVIEW_MAX_CITATION_CHARS 200
#define LOCAL_SUPERVISOR_REVIEW_MAX_RATIONALE_CHARS 2000

/**
 * @brief The three verdicts a reviewer may return.
 *
 * @return "pass", "fail", "ambiguous", in that order.
 */

const Strv *local_supervisor_review_verdicts(void);

/**
 * @brief The endpoint did not give a usable answer.
 *
 * Down, timed out, or answered something unusable. Never retried and never
 * sent elsewhere: the caller treats it as "no verdict".
 */

SP_EXC_DECLARE(ReviewUnavailable);

/**
 * @brief The fixed endpoint of the OpenAI reviewer and architect.
 */

#define LOCAL_SUPERVISOR_REVIEW_OPENAI_API_URL "https://api.openai.com/v1/responses"

/**
 * @brief Token bounds of one remote call.
 */

#define LOCAL_SUPERVISOR_REVIEW_MAX_REMOTE_INPUT_TOKENS 4000
#define LOCAL_SUPERVISOR_REVIEW_MAX_REMOTE_OUTPUT_TOKENS 1200

/**
 * @brief Bound, in characters, of one corrective instruction an architect returns.
 */

#define LOCAL_SUPERVISOR_REVIEW_MAX_REPAIR_INSTRUCTION_CHARS 2000

/**
 * @brief The two actions an architect may decide.
 *
 * @return "retry", "stop", in that order.
 */

const Strv *local_supervisor_review_repair_actions(void);

/**
 * @brief One HTTP request of a reviewer or an architect.
 */

struct local_supervisor_review_request {
	const char *url;
	const char *method; /**< Always "POST". */
	sp_val *headers;    /**< Dict of header name to value, in sending order. */
	const char *body;   /**< The JSON payload. */
};

/**
 * @brief Transport of one request; a test substitutes its own.
 *
 * An answer of any HTTP status is a success of the transport: the caller
 * reports a status outside 200..299 as the endpoint's refusal.
 *
 * @param ctx      The pointer registered with the function.
 * @param request  What to send.
 * @param timeout  Seconds the whole exchange may take.
 * @param status   Receives the HTTP status of the answer.
 * @param body     Receives the bytes of the answer.
 * @return 0, or -1 with a pending error when the endpoint did not answer.
 * @exception OSError (or a subclass, TimeoutError included) on a transport failure.
 */

typedef int (*local_supervisor_review_opener_fn)(
	void *ctx, const struct local_supervisor_review_request *request, double timeout,
	int64_t *status, struct sp_bytes *body);

/**
 * @brief Judges one finished turn: what the supervisor's reviewer calls.
 *
 * @param ctx       The pointer returned with the function.
 * @param plan      The operator's plan.
 * @param item      The plan entry of the item under review.
 * @param evidence  The attributed evidence of the turn, as a dict.
 * @return The verdict dict ("verdict", "reviewer", then "rationale", "citations" or "reason");
 *         NULL with a pending error when no verdict could be had. A NULL without a pending
 *         error is a malformed verdict: test sp_err().
 * @exception ReviewUnavailable when the endpoint gave no usable answer.
 */

typedef sp_val *(*local_supervisor_review_evaluate_fn)(void *ctx, const sp_val *plan,
							const sp_val *item,
							const sp_val *evidence);

/**
 * @brief Decides one bounded recovery: what the supervisor's repair step calls.
 *
 * @param ctx       The pointer returned with the function.
 * @param plan      The operator's plan.
 * @param item      The plan entry of the failed item.
 * @param evidence  The attributed evidence of the failed turn, as a dict.
 * @param attempt   Number of the attempt this decision would authorize.
 * @return The corrective instruction; NULL without a pending error to decline (test
 *         sp_err()), NULL with one when the architect is unavailable.
 * @exception ReviewUnavailable when the endpoint gave no usable decision.
 */

typedef const char *(*local_supervisor_review_repair_fn)(void *ctx, const sp_val *plan,
							  const sp_val *item,
							  const sp_val *evidence, int64_t attempt);

/**
 * @brief Checks the operator's endpoint, and the model when one is given.
 *
 * The endpoint must be http(s) on a loopback host: a host that is not this
 * machine is refused, not followed.
 *
 * @param api_base  The endpoint; NULL or blank is refused.
 * @param model     The served model, or NULL when none is named.
 * @return The endpoint, stripped of surrounding whitespace and trailing slashes; NULL with a
 *         pending error.
 * @exception ReviewConfigError when the endpoint is missing, is not a URL, is not http(s), is
 *            not loopback, or when a model is given but blank.
 */

const char *local_supervisor_review_validate_endpoint(const char *api_base, const char *model);

/**
 * @brief Checks a live-review configuration: an explicit endpoint and an explicit model.
 *
 * A review is never made against a default model the operator did not choose.
 *
 * @param api_base   The endpoint.
 * @param model      The served model.
 * @param base_out   Receives the validated endpoint.
 * @param model_out  Receives the stripped model name.
 * @return 0, or -1 with a pending error.
 * @exception ReviewConfigError when the endpoint is refused or no model is named.
 */

int local_supervisor_review_require_explicit_model(const char *api_base, const char *model,
						   const char **base_out, const char **model_out);

/**
 * @brief Renders the evidence as the text a citation may be matched against.
 *
 * @param evidence  Evidence dict: "console", "tool_calls", "assistant_text".
 * @return The console, one "tool: status" line and the result of each call, then the
 *         assistant's text, joined by newlines.
 */

char *local_supervisor_review_evidence_text(const sp_val *evidence);

/**
 * @brief Builds the review prompt: the turn's evidence, then the objective.
 *
 * The evidence comes first because a prompt over the bound is cut from the
 * front: the objective and the acceptance criteria always survive. Every
 * part is labelled as data that carries no authority.
 *
 * @param item      The plan entry: "message", "accepts".
 * @param evidence  Evidence dict of the turn.
 * @return The prompt, of at most LOCAL_SUPERVISOR_REVIEW_MAX_PROMPT_CHARS characters.
 */

char *local_supervisor_review_build_prompt(const sp_val *item, const sp_val *evidence);

/**
 * @brief Validates the model's answer as a structured verdict.
 *
 * A fenced JSON block is accepted, as is one object surrounded by prose. A
 * verdict outside the three values, a pass that cites nothing and a pass
 * citing a tool the turn never recorded are downgraded to "ambiguous".
 *
 * @param text            The model's answer.
 * @param recorded_tools  Names of the tools the turn recorded; NULL for none.
 * @return The verdict dict, "reviewer" being "model"; NULL with a pending error.
 * @exception ReviewUnavailable when the answer carries no JSON object.
 */

sp_val *local_supervisor_review_parse_verdict(const char *text,
					      const Strv *recorded_tools);

/**
 * @brief Arguments of local_supervisor_review_model_reviewer().
 *
 * Start from LOCAL_SUPERVISOR_REVIEW_MODEL_REVIEWER_OPTS_DEFAULTS.
 */

struct local_supervisor_review_model_reviewer_opts {
	const char *api_base; /**< The operator's loopback endpoint. */
	const char *model;    /**< The served model. */
	sp_val *timeout;      /**< Seconds; NULL reads SPEAR_REVIEW_TIMEOUT, 120 when unset. */
	int64_t max_tokens;   /**< Bound of the answer. */
	local_supervisor_review_opener_fn opener; /**< NULL for the HTTP transport. */
	void *opener_ctx;
	bool require_model;   /**< The operator must name the served model. */
};

/**
 * @brief Default arguments of local_supervisor_review_model_reviewer().
 */

#define LOCAL_SUPERVISOR_REVIEW_MODEL_REVIEWER_OPTS_DEFAULTS { .max_tokens = 1024 }

/**
 * @brief Wires the local model reviewer.
 *
 * The endpoint is checked to be loopback before any call; this module reads
 * no endpoint or model from the environment, so a caller that forgets to
 * configure is refused. Incomplete evidence is answered "ambiguous" without
 * asking the model.
 *
 * @param opts      The configuration; NULL for the defaults, which name no endpoint.
 * @param evaluate  Receives the reviewer.
 * @param ctx       Receives the pointer to pass to it.
 * @return 0, or -1 with a pending error.
 * @exception ReviewConfigError when the endpoint or the model is refused.
 * @exception ValueError when SPEAR_REVIEW_TIMEOUT is not a number.
 */

int local_supervisor_review_model_reviewer(
	const struct local_supervisor_review_model_reviewer_opts *opts,
	local_supervisor_review_evaluate_fn *evaluate, void **ctx);

/**
 * @brief Checks that a model is named for a remote call; there is no default.
 *
 * @param model  The model the operator chose.
 * @return The stripped model name; NULL with a pending error.
 * @exception ReviewConfigError when no model is named.
 */

const char *local_supervisor_review_validate_openai_model(const char *model);

/**
 * @brief Arguments of local_supervisor_review_openai_reviewer().
 */

struct local_supervisor_review_openai_reviewer_opts {
	const char *model;   /**< Required: the model called against the API. */
	const char *api_key; /**< Required: the operator's key, used for the call only. */
	sp_val *timeout;     /**< Seconds; NULL reads SPEAR_REVIEW_TIMEOUT, 120 when unset. */
	local_supervisor_review_opener_fn opener; /**< NULL for HTTP with redirects refused. */
	void *opener_ctx;
	const sp_val *environment; /**< Accepted and not read. */
};

/**
 * @brief Wires the OpenAI API reviewer.
 *
 * The key is sent to the fixed official endpoint and nowhere else: no
 * redirect is followed, and neither the key nor the server's error body is
 * ever echoed. What is sent is the same bounded projection the local
 * reviewer builds. Incomplete evidence never leaves the machine.
 *
 * @param opts      The configuration.
 * @param evaluate  Receives the reviewer; its verdicts carry "reviewer": "openai" when it
 *                  answers without calling, "model" otherwise.
 * @param ctx       Receives the pointer to pass to it.
 * @return 0, or -1 with a pending error.
 * @exception ReviewConfigError when the model or the key is missing.
 * @exception ValueError when SPEAR_REVIEW_TIMEOUT is not a number.
 */

int local_supervisor_review_openai_reviewer(
	const struct local_supervisor_review_openai_reviewer_opts *opts,
	local_supervisor_review_evaluate_fn *evaluate, void **ctx);

/**
 * @brief Replaces obvious credential formats by "[redacted]", best effort.
 *
 * What survives is not declared safe: the text may still carry confidential
 * data no pattern recognises.
 *
 * @param text  The text; NULL reads as "".
 * @return The redacted text.
 */

char *local_supervisor_review_redact_secrets(const char *text);

/**
 * @brief Builds the architect's prompt: the failure, bounded evidence, the objective.
 *
 * The projection is minimal: why the attempt ended, which attempt failed
 * and which one the decision authorizes, the failed turn's evidence with
 * obvious credentials redacted, then the operator's own item, acceptance
 * criteria and tool budget.
 *
 * @param item      The plan entry of the failed item.
 * @param evidence  Evidence dict of the failed turn.
 * @param attempt   Number of the attempt the decision would authorize.
 * @return The prompt, of at most LOCAL_SUPERVISOR_REVIEW_MAX_PROMPT_CHARS characters.
 */

char *local_supervisor_review_build_repair_prompt(const sp_val *item, const sp_val *evidence,
						  int64_t attempt);

/**
 * @brief Validates the architect's answer as a decision; fails closed.
 *
 * The decision is one object: "retry" with a non-empty instruction, itself
 * redacted and cut to the bound, or "stop".
 *
 * @param text  The architect's answer.
 * @return A dict with "action", "reason" and, for a retry, "instruction"; NULL with a pending
 *         error.
 * @exception ReviewUnavailable when the answer is not such a decision.
 */

sp_val *local_supervisor_review_parse_repair(const char *text);

/**
 * @brief Arguments of local_supervisor_review_local_repairer().
 *
 * Start from LOCAL_SUPERVISOR_REVIEW_LOCAL_REPAIRER_OPTS_DEFAULTS.
 */

struct local_supervisor_review_local_repairer_opts {
	const char *api_base; /**< Required: the operator's loopback endpoint. */
	const char *model;    /**< Required: the served model. */
	sp_val *timeout;      /**< Seconds; NULL reads SPEAR_REVIEW_TIMEOUT, 120 when unset. */
	local_supervisor_review_opener_fn opener; /**< NULL for the HTTP transport. */
	void *opener_ctx;
	int64_t max_tokens;   /**< Bound of the answer. */
};

/**
 * @brief Default arguments of local_supervisor_review_local_repairer().
 */

#define LOCAL_SUPERVISOR_REVIEW_LOCAL_REPAIRER_OPTS_DEFAULTS { .max_tokens = 512 }

/**
 * @brief Wires the local repair architect.
 *
 * Same transport and same rules as the local reviewer: a loopback endpoint
 * and an explicitly named model. The architect declines on incomplete
 * evidence without asking the model.
 *
 * @param opts    The configuration; NULL for the defaults, which name no endpoint.
 * @param repair  Receives the architect.
 * @param ctx     Receives the pointer to pass to it.
 * @return 0, or -1 with a pending error.
 * @exception ReviewConfigError when the endpoint or the model is refused.
 * @exception ValueError when SPEAR_REVIEW_TIMEOUT is not a number.
 */

int local_supervisor_review_local_repairer(
	const struct local_supervisor_review_local_repairer_opts *opts,
	local_supervisor_review_repair_fn *repair, void **ctx);

/**
 * @brief Arguments of local_supervisor_review_openai_repairer().
 */

struct local_supervisor_review_openai_repairer_opts {
	const char *model;   /**< Required: the model called against the API. */
	const char *api_key; /**< Required: the operator's key, used for the call only. */
	sp_val *timeout;     /**< Seconds; NULL reads SPEAR_REVIEW_TIMEOUT, 120 when unset. */
	local_supervisor_review_opener_fn opener; /**< NULL for HTTP with redirects refused. */
	void *opener_ctx;
};

/**
 * @brief Wires the OpenAI API repair architect.
 *
 * Same controls as the remote reviewer: the fixed endpoint, redirects
 * refused, bounded output, no retry, no fallback. What is sent is the
 * redacted projection local_supervisor_review_build_repair_prompt() builds;
 * incomplete evidence never leaves the machine.
 *
 * @param opts    The configuration.
 * @param repair  Receives the architect.
 * @param ctx     Receives the pointer to pass to it.
 * @return 0, or -1 with a pending error.
 * @exception ReviewConfigError when the model or the key is missing.
 * @exception ValueError when SPEAR_REVIEW_TIMEOUT is not a number.
 */

int local_supervisor_review_openai_repairer(
	const struct local_supervisor_review_openai_repairer_opts *opts,
	local_supervisor_review_repair_fn *repair, void **ctx);

#endif
