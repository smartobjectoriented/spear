/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Bounded, advisory comparisons of observed command exit results: remembers
 * the last result of each command and remarks on first failures, repeated
 * failures, status transitions and results that prove nothing.
 */

#include <client/learning/causal_review.h>

#include <client/agent/host.h>
#include <common/sp_fs.h>
#include <common/sp_shlex.h>

/**
 * @brief What the review remembers of one command.
 */

struct seen_entry {
	CausalReviewObservation *observation;
	bool has_marker;         /**< whether a repeated failure was already remarked */
	int64_t marker_before;   /**< generation of that remark */
	int64_t marker_previous; /**< earlier exit code of that remark */
	int64_t marker_code;     /**< exit code of that remark */
	const char *marker_env;  /**< environment of that remark; may be NULL */
};

/**
 * @brief Tells whether the causal review is enabled.
 *
 * @return false only when SPEARKA_CAUSAL_REVIEW is "0".
 */

bool CausalReview::enabled()
{
	return !sp_streq(sp_env_get("SPEARKA_CAUSAL_REVIEW", "1"), "0");
}

/**
 * @brief Tells whether a value is the integer zero.
 *
 * @param value  Exit code; NULL is None.
 * @return true for an int equal to 0.
 */

static bool is_zero(const sp_val *value)
{
	return spv_is_int(value) && value->u.i == 0;
}

/**
 * @brief Recognizes the known ambiguous zero statuses of a command.
 *
 * Not a full shell parser: a zero status the tool itself flagged, or a
 * command ending in a status print after ";" or "||".
 *
 * @param item  Record of the call.
 * @return true when the zero exit may not belong to the intended check.
 */

bool CausalReview::possibly_masked(const ToolRecord *item)
{
	sp_val *parsed, *hint = NULL;
	Strv *tokens;
	ssize_t last = -1;
	const char *next;
	size_t i;

	if (!is_zero(item->exit_code))
		return false;

	parsed = sp_json_loads(item->result ? item->result : "");

	if (!parsed && sp_err())
		sp_err_clear();
	else if (spv_is_dict(parsed))
		hint = spv_get(parsed, "hint");

	if (spv_is_str(hint) && sp_startswith(spv_as_str(hint), "exit_code 0 here"))
		return true;

	/*
	 * A trailing status print can make the outer command succeed even when
	 * the experiment failed. Treat it conservatively as inconclusive.
	 */

	tokens = sp_shlex_tokens(item->command ? item->command : "", ";&|");

	if (!tokens) {
		sp_err_clear();

		return false;
	}

	for (i = 0; i < tokens->len; i++) {
		if (sp_streq(tokens->items[i], ";") || sp_streq(tokens->items[i], "||"))
			last = (ssize_t)i;
	}

	if (last < 0 || (size_t)last + 1 >= tokens->len)
		return false;

	next = tokens->items[last + 1];

	return sp_streq(next, "echo") || sp_streq(next, "printf") || sp_streq(next, "true");
}

/**
 * @brief Allocates an empty observation.
 *
 * @return A zeroed observation.
 */

CausalReviewObservation *CausalReviewObservation::create()
{
	CausalReviewObservation *self = SP_NEW(CausalReviewObservation);

	self->call_id = "";

	return self;
}

/**
 * @brief Builds an observation.
 *
 * @param call_id      Identifier of the call.
 * @param exit_code    Its int exit code; NULL when it did not complete.
 * @param before       Mutation generation before the call.
 * @param after        Mutation generation after the call.
 * @param environment  Identity of the shell environment; may be NULL.
 * @return The observation.
 */

static CausalReviewObservation *observation_of(const char *call_id, sp_val *exit_code,
							int64_t before, int64_t after,
							const char *environment)
{
	CausalReviewObservation *self = CausalReviewObservation::create();

	self->call_id = call_id;
	self->exit_code = exit_code;
	self->before = before;
	self->after = after;
	self->environment = environment;

	return self;
}

/**
 * @brief Allocates an empty comparison.
 *
 * @return A zeroed comparison.
 */

Comparison *Comparison::create()
{
	Comparison *self = SP_NEW(Comparison);

	self->kind = "";

	return self;
}

/**
 * @brief Builds a comparison.
 *
 * @param kind      Kind of the comparison.
 * @param current   Observation remarked on.
 * @param previous  Earlier observation of the same command; may be NULL.
 * @return The comparison.
 */

static Comparison *comparison_of(const char *kind, CausalReviewObservation *current,
					CausalReviewObservation *previous)
{
	Comparison *self = Comparison::create();

	self->kind = kind;
	self->current = current;
	self->previous = previous;

	return self;
}

/**
 * @brief Compares the shell environment of the two observations.
 *
 * @return "same_snapshot", "changed_snapshot", or "unknown" when either
 *         side has no environment identity.
 */

const char *Comparison::environment() const
{
	const CausalReviewObservation *p = this->previous;

	if (!p || sp_empty(p->environment) || sp_empty(this->current->environment))
		return "unknown";

	return sp_streq(p->environment, this->current->environment) ? "same_snapshot"
								     : "changed_snapshot";
}

/**
 * @brief Renders the comparison for the trace.
 *
 * @return A dict with the kind, both call ids, exit codes and generations,
 *         and the environment comparison.
 */

sp_val *Comparison::metadata() const
{
	const CausalReviewObservation *c = this->current, *p = this->previous;

	return spv_dict_of(
		"comparison", spv_str(this->kind), "call_id", spv_str(c->call_id), "exit_code",
		c->exit_code, "generation_before", spv_int(c->before), "generation_after",
		spv_int(c->after), "previous_call_id", p ? spv_str(p->call_id) : NULL,
		"previous_exit_code", p ? p->exit_code : NULL, "previous_generation_before",
		p ? spv_int(p->before) : NULL, "previous_generation_after",
		p ? spv_int(p->after) : NULL, "environment", spv_str(this->environment()),
		NULL);
}

/**
 * @brief Words the comparison for the model.
 *
 * @return The diagnostic text.
 */

char *Comparison::diagnostic() const
{
	const CausalReviewObservation *c = this->current, *p = this->previous;
	char *prefix;

	if (sp_streq(this->kind, "not_executed"))
		return sp_strdup("Causal review: the terminal did not establish a completed "
				 "experiment. This is not evidence of a source defect. "
				 "Inspect the exact refusal or execution diagnostic; if the "
				 "check matters, choose a direct supported invocation and "
				 "preserve its status. Do not change production code merely "
				 "to work around an unexecuted check.");

	if (sp_streq(this->kind, "inconclusive_status"))
		return sp_strdup("Causal review: shell exit 0 may belong to a trailing print, "
				 "fallback or output filter rather than the intended check. "
				 "Do not use it as a successful experimental observation. "
				 "If relevant, rerun the check directly or preserve its exit "
				 "status explicitly; inspect the actual diagnostic.");

	if (!p)
		return sp_fmt(
			"Causal review: observed command exit %s. If this failure "
			"matters to the objective, identify the first relevant failing stage, "
			"check existing project knowledge, and choose a probe whose possible "
			"outcomes distinguish competing causes before changing code. "
			"An expected negative probe or unrelated failure need not be repaired.",
			spv_to_str(c->exit_code));

	prefix = sp_fmt("Causal review: the same command, requested starting directory and "
			"timeout produced exit %s then %s "
			"(observed generations %lld→%lld, %lld→%lld; "
			"carried shell environment: %s). ",
			spv_to_str(p->exit_code), spv_to_str(c->exit_code), (long long)p->before,
			(long long)p->after, (long long)c->before, (long long)c->after,
			this->environment());

	if (sp_streq(this->kind, "repeated_failure"))
		return sp_cat(prefix,
			      "No intervening generation change was recorded. This does "
			      "not establish identical errors or unchanged environment. "
			      "Compare the actual diagnostics; if still unresolved, choose "
			      "a discriminating probe or revise the hypothesis instead of "
			      "repeating the same experiment without a reason.",
			      NULL);

	return sp_cat(prefix,
		      "This is an observed exit-status transition, not proof of a "
		      "cause or of verification. Identify the intended intervention "
		      "and check actual outputs against the predicted result. "
		      "Unobserved changes, build caches, dependencies and external "
		      "state may confound the comparison. Use a control or a safe "
		      "independent check if needed; do not undo unrelated work.",
		      NULL);
}

/**
 * @brief Creates a causal review.
 *
 * @param opts  Limits; NULL for the defaults.
 * @return The review.
 */

CausalReview *CausalReview::create(const struct causal_review_opts *opts)
{
	static const struct causal_review_opts defaults = { 64, 2, 3, 8 };
	CausalReview *self = SP_NEW(CausalReview);
	size_t i;

	if (!opts)
		opts = &defaults;

	self->capacity = opts->capacity > 1 ? opts->capacity : 1;
	self->limits = spv_dict_of("initial_failure", spv_int(opts->max_initial),
				   "repeated_failure", spv_int(opts->max_repeated), "transition",
				   spv_int(opts->max_transitions), "inconclusive_status",
				   spv_int(2), "not_executed", spv_int(2), NULL);
	self->counts = spv_dict();

	for (i = 0; i < self->limits->u.dict->len; i++)
		spv_set_int(self->counts, self->limits->u.dict->entries[i].key, 0);

	self->seen = Map::create();

	return self;
}

/**
 * @brief Counts one remark of a kind, unless its limit is reached.
 *
 * @param self  Review.
 * @param kind  Comparison kind.
 * @return false when the limit for the kind is reached.
 */

static bool take(CausalReview *self, const char *kind)
{
	int64_t count = spv_get_int(self->counts, kind, 0);

	if (count >= spv_get_int(self->limits, kind, 0))
		return false;

	spv_set_int(self->counts, kind, count + 1);

	return true;
}

/**
 * @brief Reads an optional metadata value as text.
 *
 * @param meta  Metadata dict.
 * @param key   Key to read.
 * @return The value's text; NULL when absent or None.
 */

static const char *meta_text(const sp_val *meta, const char *key)
{
	sp_val *value = spv_get(meta, key);

	return spv_is_none(value) ? NULL : spv_to_str(value);
}

/**
 * @brief Records one call and returns a comparison when one is worth a remark.
 *
 * Only a completed shell result with a known identity is an experiment
 * result; a refused, cancelled or timed-out command is reported as not
 * executed. A nonzero exit is a valid negative observation.
 *
 * @param item    Record of the call.
 * @param before  Mutation generation before the call.
 * @param after   Mutation generation after the call.
 * @return The comparison, or NULL when there is nothing to remark or the
 *         limit for its kind is reached.
 */

Comparison *CausalReview::observe(const ToolRecord *item, int64_t before,
					 int64_t after)
{
	const sp_val *meta = spv_truthy(item->metadata) ? item->metadata : NULL;
	sp_val *code = item->exit_code;
	sp_val *key_val = spv_get(meta, "causal_command_key");
	CausalReviewObservation *current, *previous = NULL;
	struct seen_entry *entry, *old;
	const char *kind = NULL;
	const char *key;

	if (!sp_streq(item->name, "terminal"))
		return NULL;

	if (item->refused || item->timed_out || !spv_truthy(spv_get(meta, "causal_executed"))) {
		if (!take(this, "not_executed"))
			return NULL;

		return comparison_of("not_executed",
				     observation_of(item->call_id, NULL, before, after, NULL),
				     NULL);
	}

	if (!spv_truthy(key_val) || !spv_is_int(code) || code->u.i < 0)
		return NULL;

	current = observation_of(item->call_id, code, before, after,
				 meta_text(meta, "causal_env_key"));

	if (CausalReview::possibly_masked(item)) {
		if (!take(this, "inconclusive_status"))
			return NULL;

		return comparison_of("inconclusive_status", current, NULL);
	}

	key = spv_to_str(key_val);
	old = static_cast<struct seen_entry*>(Map::pop(this->seen, key));
	entry = SP_NEW(struct seen_entry);

	if (old) {
		previous = old->observation;
		*entry = *old;
	}

	entry->observation = current;

	if (!previous && code->u.i != 0) {
		kind = "initial_failure";
	} else if (previous) {
		int64_t prev_code = previous->exit_code->u.i;

		if ((prev_code == 0) != (code->u.i == 0)) {
			kind = "transition";
			entry->has_marker = false;
		} else if (code->u.i != 0 && previous->after == before &&
			   previous->before == previous->after && previous->after == before &&
			   before == after) {
			bool same = entry->has_marker && entry->marker_before == before &&
				    entry->marker_previous == prev_code &&
				    entry->marker_code == code->u.i &&
				    (entry->marker_env == current->environment ||
				     (entry->marker_env && current->environment &&
				      sp_streq(entry->marker_env, current->environment)));

			if (!same) {
				kind = "repeated_failure";
				entry->has_marker = true;
				entry->marker_before = before;
				entry->marker_previous = prev_code;
				entry->marker_code = code->u.i;
				entry->marker_env = current->environment;
			}
		}
	}

	this->seen->set(key, entry);

	while ((int64_t)this->seen->len > this->capacity)
		this->seen->del(this->seen->entries[0].key);

	if (!kind || !take(this, kind))
		return NULL;

	return comparison_of(kind, current, previous);
}
