/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Authoritative evidence about a constraint, from providers that are not the
 * model.
 *
 *   source predicate provider  a deterministic predicate over the packet's
 *                              own fields and the final source.
 *   project check provider     a project check explicitly bound to a
 *                              provision.
 *
 * A binding is the project's own statement that this check is evidence for
 * this provision, made in projects.json ("normative_checks") against the
 * provision's stable identity: its instance id, or a printed key naming
 * exactly one instance of the bound revision. A passing ordinary test proves
 * nothing normative; a model suggesting a binding makes none.
 *
 *   {"normative_checks": [{
 *       "id": "ack-subtype",
 *       "standard": "EXAMPLE-STD-1.0", "revision": "2024",
 *       "provisions": ["Rule 8.4.1.1-2@9f4e826caf39"],
 *       "command": "ctest --test-dir build -R ack_subtype",
 *       "evidence": {"kind": "test", "success": "exit_zero",
 *                    "semantics": "PASS_AND_FAIL_DECISIVE"},
 *       "enabled": true}],
 *    "normative_applicability": [{
 *       "provision": "Rule 8.4.1.1-3@371c5d2e09fd",
 *       "applicability": "NOT_APPLICABLE", "reason": "..."}]}
 *
 * A check runs through the caller's confined runner, on the final source, and
 * counts only for the source epoch it ran on. A pass establishes SATISFIED
 * for the provisions bound to it and nothing else. A failure establishes
 * VIOLATED only under PASS_AND_FAIL_DECISIVE. A check that could not run, or
 * broke, establishes nothing.
 */

#ifndef NORMATIVE_NORMATIVE_EVIDENCE_H
#define NORMATIVE_NORMATIVE_EVIDENCE_H

#include <common/sp.h>

struct normative_constraint_set;

/**
 * @brief What the outcome of a bound check establishes.
 */

#define NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED "PASS_ESTABLISHES_SATISFIED"
#define NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE "PASS_AND_FAIL_DECISIVE"

/**
 * @brief How one run of a check ended.
 */

#define NORMATIVE_EVIDENCE_PASSED "PASSED"
#define NORMATIVE_EVIDENCE_FAILED "FAILED"
#define NORMATIVE_EVIDENCE_NOT_RUN "NOT_RUN"
#define NORMATIVE_EVIDENCE_ERROR "ERROR"

/**
 * @brief Lists the supported evidence semantics.
 *
 * @return NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED, then
 *         NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE.
 */

const struct sp_strv *normative_evidence_semantics(void);

/**
 * @brief A project check bound to provisions of one standard revision.
 */

struct constraint_check_binding {
	const char *binding_id;
	const char *standard_id;
	const char *revision;
	struct sp_strv *provisions; /**< instance ids or printed keys */
	const char *check_kind;     /**< "test" or "check" */
	const char *command;
	const char *semantics;
	const char *success;
	bool requires_final_epoch;
	const char *scope;
	const char *authority;
	bool enabled;
};

/**
 * @brief Creates a binding with the defaults.
 *
 * @return A binding with NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED as
 *         semantics, "exit_zero" as success, "workspace" as scope, "" as
 *         authority, an empty provision list, requiring the final epoch and
 *         enabled; the other fields are left to the caller.
 */

struct constraint_check_binding *constraint_check_binding_new(void);

/**
 * @brief The project's statement that a provision applies to it, or does not.
 */

struct applicability_declaration {
	const char *provision;
	const char *status; /**< "APPLICABLE" or "NOT_APPLICABLE" */
	const char *reason;
	const char *authority;
};

/**
 * @brief Creates an empty declaration.
 *
 * @return A declaration whose fields are left to the caller.
 */

struct applicability_declaration *applicability_declaration_new(void);

/**
 * @brief One run of one bound check, as it happened.
 */

struct constraint_check_evidence {
	const char *binding_id;
	struct sp_strv *constraint_ids;
	const char *source_epoch;
	const char *command;
	const char *status;        /**< one of the NORMATIVE_EVIDENCE_* run outcomes */
	sp_val *exit_code;         /**< int, NULL when the check gave none */
	const char *output_sha256;
	const char *output_tail;
};

/**
 * @brief Creates an empty run record.
 *
 * @return A record with an empty id list and "" as output tail; the other
 *         fields are left to the caller.
 */

struct constraint_check_evidence *constraint_check_evidence_new(void);

/**
 * @brief What one provider establishes about one constraint.
 */

struct normative_evidence_evidence {
	const char *constraint_id;
	const char *provider;     /**< "predicate" or "check" */
	const char *kind;         /**< the predicate type, or the binding id */
	const char *status;       /**< "SATISFIED", "VIOLATED" or "NOT_DEMONSTRATED" */
	bool decisive;
	const char *source_epoch;
	const char *reason;
	sp_val *facts;            /**< list of [path, line, excerpt] lists */
};

/**
 * @brief Creates an empty piece of evidence.
 *
 * @return Evidence with an empty fact list; the other fields are left to the caller.
 */

struct normative_evidence_evidence *normative_evidence_evidence_new(void);

/**
 * @brief Names the authority behind a piece of evidence.
 *
 * @param self  Evidence.
 * @return "provider:kind".
 */

char *normative_evidence_evidence_authority(const struct normative_evidence_evidence *self);

/**
 * @brief Reads the bindings and declarations a project spec states for a standard.
 *
 * An entry that is malformed, uses unsupported evidence semantics or is bound
 * to another standard or revision is not a binding: each is reported, none is
 * guessed at.
 *
 * @param spec          Project spec with "normative_checks" and
 *                      "normative_applicability"; may be NULL.
 * @param standard_id   Bound standard.
 * @param revision      Bound revision.
 * @param authority     Where the spec comes from, recorded on every result.
 * @param bindings      Receives a vector of struct constraint_check_binding *.
 * @param declarations  Receives a vector of struct applicability_declaration *.
 * @param problems      Receives one line per rejected entry.
 * @return 0; -1 with a pending error on failure.
 * @exception AttributeError when the spec, or the "evidence" of an entry, is
 *            not a dict.
 */

int normative_evidence_load(const sp_val *spec, const char *standard_id, const char *revision,
			    const char *authority, struct sp_vec **bindings,
			    struct sp_vec **declarations, struct sp_strv **problems);

/**
 * @brief A deterministic predicate's decision of a constraint, from the final source.
 */

struct source_predicate_provider {
	const char *name; /**< "predicate" */
};

/**
 * @brief Creates the source predicate provider.
 *
 * @return The provider.
 */

struct source_predicate_provider *source_predicate_provider_new(void);

/**
 * @brief Evaluates the predicates of every resolved constraint of a packet.
 *
 * A constraint no predicate can decide contributes nothing.
 *
 * @param self    Provider.
 * @param packet  Constraint packet.
 * @param files   Final text of the source files (path -> const char *).
 * @param epoch   Source epoch the files were read at.
 * @return Vector of struct normative_evidence_evidence *, each decisive; NULL
 *         with a pending error on failure.
 */

struct sp_vec *source_predicate_provider_evidence(struct source_predicate_provider *self,
						  const struct normative_constraint_set *packet,
						  const struct sp_map *files, const char *epoch);

/**
 * @brief Names the packet constraints a binding covers.
 *
 * @param ctx      Caller's context.
 * @param binding  Binding being run.
 * @return Vector of struct constraint *, empty or NULL when it covers none.
 */

typedef struct sp_vec *(*normative_evidence_bound_fn)(
	void *ctx, const struct constraint_check_binding *binding);

/**
 * @brief Runs one command, confined by the caller.
 *
 * @param ctx        Caller's context.
 * @param command    Command of the binding.
 * @param status     Receives one of the NORMATIVE_EVIDENCE_* run outcomes.
 * @param exit_code  Receives the exit code as an int, NULL when there is none.
 * @param output     Receives what the command printed.
 * @return 0; -1 with a pending error, which the provider records as an ERROR run.
 */

typedef int (*normative_evidence_runner_fn)(void *ctx, const char *command,
					    const char **status, sp_val **exit_code,
					    const char **output);

/**
 * @brief Reads the source epoch.
 *
 * @param ctx  Caller's context.
 * @return Fingerprint of the source as it stands.
 */

typedef const char *(*normative_evidence_fingerprint_fn)(void *ctx);

/**
 * @brief Audits one step of a check.
 *
 * @param ctx       Caller's context.
 * @param event     "normative_check_started" or "normative_check_finished".
 * @param metadata  Dict describing the step.
 */

typedef void (*normative_evidence_notice_fn)(void *ctx, const char *event, sp_val *metadata);

/**
 * @brief The project checks bound to the packet's provisions, run once each.
 *
 * A check that changes the source it was run on proves nothing about the
 * final source: its run is recorded on a "changed-by-check:" epoch.
 */

struct project_check_provider {
	const char *name;        /**< "check" */
	struct sp_vec *bindings; /**< struct constraint_check_binding * */
	normative_evidence_bound_fn bound;
	void *bound_ctx;
	normative_evidence_runner_fn runner; /**< NULL: no check is run */
	void *runner_ctx;
	normative_evidence_fingerprint_fn fingerprint;
	void *fingerprint_ctx;
	normative_evidence_notice_fn notice; /**< NULL: nothing is audited */
	void *notice_ctx;
	struct sp_vec *runs;     /**< struct constraint_check_evidence *, in order */
};

/**
 * @brief Creates a project check provider.
 *
 * @param bindings         Vector of struct constraint_check_binding *; may be NULL.
 * @param bound            Names the constraints a binding covers.
 * @param bound_ctx        Context of bound.
 * @param runner           Runs a command; NULL records every check as not run.
 * @param runner_ctx       Context of runner.
 * @param fingerprint      Reads the source epoch.
 * @param fingerprint_ctx  Context of fingerprint.
 * @param notice           Audits each step; may be NULL.
 * @param notice_ctx       Context of notice.
 * @return The provider, without runs.
 */

struct project_check_provider *project_check_provider_new(
	struct sp_vec *bindings, normative_evidence_bound_fn bound, void *bound_ctx,
	normative_evidence_runner_fn runner, void *runner_ctx,
	normative_evidence_fingerprint_fn fingerprint, void *fingerprint_ctx,
	normative_evidence_notice_fn notice, void *notice_ctx);

/**
 * @brief Runs every enabled binding that covers a constraint and reports what it shows.
 *
 * Each run is appended to the provider's runs. A pass is decisive for every
 * covered constraint; a failure only when the binding makes it so; a check
 * that did not run or broke establishes nothing.
 *
 * @param self    Provider.
 * @param packet  Constraint packet; unused, the bound callback names the constraints.
 * @param files   Final text of the source files; unused.
 * @param epoch   Source epoch the caller read the files at.
 * @return Vector of struct normative_evidence_evidence *, one per covered
 *         constraint and binding; NULL with a pending error on failure.
 */

struct sp_vec *project_check_provider_evidence(struct project_check_provider *self,
					       const struct normative_constraint_set *packet,
					       const struct sp_map *files, const char *epoch);

#endif
