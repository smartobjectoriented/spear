/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a recorded turn has to survive before it becomes training material:
 * the verdict, the change, and the secrets, checked in that order. A private
 * key refuses the row; every other finding is redacted and counted.
 */

#include <client/training/training_promotion.h>

#include <client/training/training_data.h>
#include <client/training/trajectory_episodes.h>

/**
 * @brief Gives the findings that cannot be made safe by replacing them.
 *
 * @return The set of redaction categories that refuse a row: "private_key".
 */

const struct sp_set *training_promotion_refused_findings(void)
{
	static struct sp_set *refused;

	/*
	 * A private key in a recorded result means the key was on that
	 * machine's disk and was printed: scrubbing the text does not undo it.
	 */

	if (!refused)
		refused = sp_set_of("private_key", NULL);

	return refused;
}

/**
 * @brief Builds the redaction report that travels with a decision.
 *
 * @param categories  Categories found, in any order.
 * @param count       Number of values replaced.
 * @return Dict {"categories": sorted list, "redaction_count": count}.
 */

static sp_val *report(const struct sp_strv *categories, int64_t count)
{
	return spv_dict_of("categories", spv_from_strv(sp_strv_sorted(categories)),
			   "redaction_count", spv_int(count), NULL);
}

/**
 * @brief Allocates a decision: not stored, not positive, no reason, no redaction report.
 *
 * @return The new decision.
 */

struct promotion_decision *promotion_decision_new(void)
{
	struct promotion_decision *self = SP_NEW(struct promotion_decision);

	self->reasons = sp_strv_new();

	return self;
}

/**
 * @brief Gives the decision as one line for the operator.
 *
 * @param self  Decision to describe.
 * @return The reasons joined by "; ", or "promoted" / "stored, not to imitate"
 *         when there is none.
 */

char *promotion_decision_describe(const struct promotion_decision *self)
{
	char *joined = sp_join("; ", self->reasons);

	if (joined[0])
		return joined;

	return sp_strdup(self->positive ? "promoted" : "stored, not to imitate");
}

/**
 * @brief Scrubs a row and reports what was found, and how much.
 *
 * The policy reports {policy_version, redaction_count, categories} rather
 * than a count per finding, so the categories are what the refusal tests.
 *
 * @param row     Recorded row.
 * @param policy  Redaction policy.
 * @param found   Receives the categories found, as text.
 * @param count   Receives the number of values replaced.
 * @return The scrubbed row.
 */

static sp_val *redact(const sp_val *row, const struct training_redaction_policy *policy,
		      struct sp_strv **found, int64_t *count)
{
	sp_val *metadata = NULL;
	sp_val *cleaned = training_redaction_policy_redact(policy, row, &metadata);
	sp_val *categories;
	sp_val *name;
	sp_val *raw_count;

	if (!metadata)
		metadata = spv_dict();

	categories = spv_get(metadata, "categories");
	*found = sp_strv_new();

	if (spv_truthy(categories)) {
		SPV_LIST_FOREACH(categories, name)
			sp_strv_push(*found, spv_to_str(name));
	}

	raw_count = spv_get(metadata, "redaction_count");
	*count = spv_truthy(raw_count) ? spv_as_int(raw_count, 0) : 0;

	return cleaned;
}

/**
 * @brief Decides whether a recorded row may be stored, and whether it may be imitated.
 *
 * Reads the row and nothing else. The verdict it reads was decided when the
 * turn ran, by the project's own build and tests; nothing here judges the
 * work again, only what may be done with the record of it.
 *
 * @param row      Recorded row; anything but a dict is refused.
 * @param policy   Redaction policy; NULL builds one from the environment.
 * @param cleaned  Receives the scrubbed row, or NULL when the row is refused.
 * @return The decision; NULL with a pending error on failure.
 */

struct promotion_decision *training_promotion_decide(const sp_val *row,
						     struct training_redaction_policy *policy,
						     sp_val **cleaned)
{
	struct promotion_decision *decision = promotion_decision_new();
	const struct sp_set *refused_findings = training_promotion_refused_findings();
	struct sp_strv *found;
	struct sp_strv *refused = sp_strv_new();
	const char *verdict;
	sp_val *raw_verdict;
	sp_val *result;
	int64_t count;
	size_t i;

	*cleaned = NULL;

	if (!policy)
		policy = training_redaction_policy_from_environment(NULL);

	if (!spv_is_dict(row)) {
		sp_strv_push(decision->reasons, "not a recorded row");

		return decision;
	}

	result = redact(row, policy, &found, &count);

	for (i = 0; i < found->len; i++) {
		if (sp_set_has(refused_findings, found->items[i]) &&
		    !sp_strv_contains(refused, found->items[i]))
			sp_strv_push(refused, found->items[i]);
	}

	sp_strv_sort(refused);

	if (refused->len) {
		for (i = 0; i < refused->len; i++)
			sp_strv_push(decision->reasons,
				     sp_fmt("refused: a %s appears in this turn",
					    sp_replace(refused->items[i], "_", " ")));

		decision->redactions = report(found, count);

		return decision;
	}

	raw_verdict = spv_get(result, "verdict");
	verdict = spv_truthy(raw_verdict) ? spv_to_str(raw_verdict) : "unrated";

	if (strcmp(verdict, "pass") != 0) {
		sp_strv_push(decision->reasons, strcmp(verdict, "fail") == 0
				? "the project did not verify this turn"
				: "nothing judged this turn");
	} else if (!spv_truthy(spv_get(result, "steps"))) {
		/*
		 * A pass is only meaningful on a turn that wrote: the build gate
		 * does not run otherwise, so such a pass was never tested.
		 */

		sp_strv_push(decision->reasons, "verified but the turn ran no tool");
	}

	decision->positive = decision->reasons->len == 0;

	if (found->len)
		sp_strv_push(decision->reasons,
			     sp_fmt("redacted %lld value(s): %s", (long long)count,
				    sp_join(", ", sp_strv_sorted(found))));

	decision->stored = true;
	decision->redactions = report(found, count);
	*cleaned = result;

	return decision;
}

/**
 * @brief Withdraws the positive-candidate claim from an eligibility value.
 *
 * @param eligibility  Current value.
 * @return "incomplete" for a positive candidate, the value itself otherwise.
 */

static sp_val *demote(sp_val *eligibility)
{
	const char *positive = training_eligibility_str(TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE);

	if (spv_is_str(eligibility) && strcmp(eligibility->u.s, positive) == 0)
		return spv_str(training_eligibility_str(TRAINING_ELIGIBILITY_INCOMPLETE));

	return eligibility;
}

/**
 * @brief Builds the episode to store for a row, and gives the decision behind it.
 *
 * An episode that may be stored but not imitated carries the promotion
 * reasons and no longer claims to be a positive candidate.
 *
 * @param row      Recorded row.
 * @param opts     Options; NULL for the defaults.
 * @param episode  Receives the episode, or NULL when the row must not be stored.
 * @return The decision; NULL with a pending error on failure.
 * @exception TrajectoryConversionError when the row cannot be shaped into an episode.
 */

struct promotion_decision *
training_promotion_promote(const sp_val *row, const struct training_promotion_promote_opts *opts,
			   struct training_episode **episode)
{
	static const struct training_promotion_promote_opts defaults = {};
	struct trajectory_episodes_episode_from_row_opts row_opts = { 0 };
	struct promotion_decision *decision;
	struct training_episode *converted;
	struct training_episode *promoted;
	sp_val *cleaned;
	sp_val *metadata;
	sp_val *eligibility;

	*episode = NULL;

	if (!opts)
		opts = &defaults;

	decision = training_promotion_decide(row, opts->policy, &cleaned);

	if (!decision)
		return NULL;

	if (!cleaned || !decision->stored)
		return decision;

	row_opts.system = opts->system ? opts->system : "";
	row_opts.session_id = opts->session_id;
	row_opts.index = opts->index;
	row_opts.tool_schemas = opts->tool_schemas;
	converted = trajectory_episodes_episode_from_row(cleaned, &row_opts);

	if (!converted)
		return NULL;

	metadata = spv_copy(converted->training_metadata);

	if (!spv_is_dict(metadata))
		metadata = spv_dict();

	spv_set(metadata, "promotion",
		spv_dict_of("positive", spv_bool(decision->positive),
			    "reasons", spv_from_strv(decision->reasons),
			    "redactions", decision->redactions ? spv_copy(decision->redactions)
							       : spv_dict(),
			    NULL));

	/*
	 * An episode the policy will not have imitated must not claim to be a
	 * positive candidate, whatever the verdict said. The verdict is about
	 * the code; this is about the record.
	 */

	if (!decision->positive) {
		eligibility = spv_has(metadata, "eligibility") ? spv_get(metadata, "eligibility")
							       : spv_str("");
		spv_set(metadata, "eligibility", demote(eligibility));
	}

	promoted = SP_NEW(struct training_episode);
	*promoted = *converted;
	promoted->training_metadata = metadata;
	*episode = promoted;

	return decision;
}
