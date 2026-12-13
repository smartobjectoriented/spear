/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Evidence-based readiness decisions for governed training data: each
 * training stage is judged on what the store really holds, and a cheap index
 * keeps rebuildable counters as episodes are sealed.
 */

#include <client/training/training_readiness.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <client/training/preference_dataset.h>
#include <client/training/sft_dataset.h>
#include <client/training/training_data.h>
#include <client/training/training_governance.h>
#include <client/training/training_splits.h>
#include <client/training/training_store.h>

static const char *const training_readiness_state_values[] = {
	"EMPTY", /* TRAINING_READINESS_STATE_EMPTY */
	"COLLECTING", /* TRAINING_READINESS_STATE_COLLECTING */
	"READY", /* TRAINING_READINESS_STATE_READY */
	"BLOCKED", /* TRAINING_READINESS_STATE_BLOCKED */
	"NEEDS_REVIEW", /* TRAINING_READINESS_STATE_NEEDS_REVIEW */
};
static_assert(TRAINING_READINESS_STATE_EMPTY == 0 &&
	      TRAINING_READINESS_STATE_COLLECTING == 1 && TRAINING_READINESS_STATE_READY == 2 &&
	      TRAINING_READINESS_STATE_BLOCKED == 3 && TRAINING_READINESS_STATE_NEEDS_REVIEW == 4,
	      "the table follows the order of its enum");

static const char *const readiness_level_values[] = {
	"NOT_READY", /* READINESS_LEVEL_NOT_READY */
	"READY_FOR_SMOKE", /* READINESS_LEVEL_READY_FOR_SMOKE */
	"READY_FOR_EXPERIMENT", /* READINESS_LEVEL_READY_FOR_EXPERIMENT */
};
static_assert(READINESS_LEVEL_NOT_READY == 0 && READINESS_LEVEL_READY_FOR_SMOKE == 1 &&
	      READINESS_LEVEL_READY_FOR_EXPERIMENT == 2,
	      "the table follows the order of its enum");

static const char *const training_strategy_recommendation_values[] = {
	"COLLECT_MORE_DATA", /* TRAINING_STRATEGY_RECOMMENDATION_COLLECT_MORE_DATA */
	"SFT_ONLY", /* TRAINING_STRATEGY_RECOMMENDATION_SFT_ONLY */
	"SFT_THEN_UNPAIRED_PREFERENCE", /* TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_UNPAIRED_PREFERENCE */
	"SFT_THEN_PAIRED_PREFERENCE", /* TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_PAIRED_PREFERENCE */
	"NEEDS_MANUAL_DATA_REVIEW", /* TRAINING_STRATEGY_RECOMMENDATION_NEEDS_MANUAL_DATA_REVIEW */
};
static_assert(TRAINING_STRATEGY_RECOMMENDATION_COLLECT_MORE_DATA == 0 &&
	      TRAINING_STRATEGY_RECOMMENDATION_SFT_ONLY == 1 &&
	      TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_UNPAIRED_PREFERENCE == 2 &&
	      TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_PAIRED_PREFERENCE == 3 &&
	      TRAINING_STRATEGY_RECOMMENDATION_NEEDS_MANUAL_DATA_REVIEW == 4,
	      "the table follows the order of its enum");

/**
 * @brief Gives the stored text of a readiness state.
 *
 * @param state  State to name.
 * @return The value written in reports, e.g. "NEEDS_REVIEW".
 */

const char *training_readiness_state_str(enum training_readiness_state state)
{
	return training_readiness_state_values[state];
}

/**
 * @brief Gives the stored text of a readiness level.
 *
 * @param level  Level to name.
 * @return The value written in reports, e.g. "READY_FOR_SMOKE".
 */

const char *readiness_level_str(enum readiness_level level)
{
	return readiness_level_values[level];
}

/**
 * @brief Gives the stored text of a recommendation.
 *
 * @param recommendation  Recommendation to name.
 * @return The value written in reports, e.g. "SFT_ONLY".
 */

const char *
training_strategy_recommendation_str(enum training_strategy_recommendation recommendation)
{
	return training_strategy_recommendation_values[recommendation];
}

/**
 * @brief Allocates a stage verdict with empty reasons, warnings and metrics.
 *
 * @return The new verdict.
 */

struct training_stage_readiness *training_stage_readiness_new(void)
{
	struct training_stage_readiness *self = SP_NEW(struct training_stage_readiness);

	self->stage = "";
	self->state = "";
	self->level = "";
	self->reasons = sp_strv_new();
	self->warnings = sp_strv_new();
	self->metrics = spv_dict();

	return self;
}

/**
 * @brief Builds a stage verdict.
 *
 * @param stage     Stage name.
 * @param state     Readiness state value.
 * @param level     Readiness level value.
 * @param reasons   What blocks the stage.
 * @param warnings  What keeps it out of an experiment.
 * @param metrics   Figures the verdict rests on.
 * @return The verdict.
 */

static struct training_stage_readiness *make_stage(const char *stage, const char *state,
						   const char *level, struct sp_strv *reasons,
						   struct sp_strv *warnings, sp_val *metrics)
{
	struct training_stage_readiness *result = training_stage_readiness_new();

	result->stage = stage;
	result->state = state;
	result->level = level;
	result->reasons = reasons;
	result->warnings = warnings;
	result->metrics = metrics;

	return result;
}

/**
 * @brief Gives a stage verdict as a dict of its fields.
 *
 * @param self  Verdict to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *training_stage_readiness_to_val(const struct training_stage_readiness *self)
{
	return spv_dict_of("stage", spv_str(self->stage),
			   "state", spv_str(self->state),
			   "level", spv_str(self->level),
			   "reasons", spv_from_strv(self->reasons),
			   "warnings", spv_from_strv(self->warnings),
			   "metrics", spv_deepcopy(self->metrics), NULL);
}

/**
 * @brief Allocates an empty report.
 *
 * @return The new report, with no stage and empty dicts.
 */

struct training_readiness_report *training_readiness_report_new(void)
{
	struct training_readiness_report *self = SP_NEW(struct training_readiness_report);

	self->schema_version = TRAINING_READINESS_READINESS_SCHEMA_VERSION;
	self->policy_version = TRAINING_READINESS_READINESS_POLICY_VERSION;
	self->recommendation = "";
	self->governance = spv_dict();
	self->distribution = spv_dict();
	self->token_validation = spv_dict();

	return self;
}

/**
 * @brief Serialises a stage verdict that may be missing.
 *
 * @param stage  Verdict, or NULL.
 * @return Its dict, or None.
 */

static sp_val *stage_val(const struct training_stage_readiness *stage)
{
	return stage ? training_stage_readiness_to_val(stage) : NULL;
}

/**
 * @brief Gives the report as the dict stored in readiness.json.
 *
 * @param self  Report to serialise.
 * @return A dict holding every field under its own name, stages included.
 */

sp_val *training_readiness_report_to_val(const struct training_readiness_report *self)
{
	return spv_dict_of("schema_version", spv_int(self->schema_version),
			   "policy_version", spv_int(self->policy_version),
			   "sft", stage_val(self->sft),
			   "unpaired_preference", stage_val(self->unpaired_preference),
			   "paired_preference", stage_val(self->paired_preference),
			   "recommendation", spv_str(self->recommendation),
			   "governance", spv_deepcopy(self->governance),
			   "distribution", spv_deepcopy(self->distribution),
			   "token_validation", spv_deepcopy(self->token_validation), NULL);
}

/**
 * @brief Joins a list for the Markdown page, "none" when it is empty.
 *
 * @param items  Items to join.
 * @return The items separated by ", ", or "none".
 */

static char *joined_or_none(const struct sp_strv *items)
{
	char *text = sp_join(", ", items);

	return const_cast<char*>(text[0] ? text : "none");
}

/**
 * @brief Renders the report as the Markdown page shipped in a bundle.
 *
 * @param self  Report to render.
 * @return The Markdown text.
 */

char *training_readiness_report_to_markdown(const struct training_readiness_report *self)
{
	const struct training_stage_readiness *stages[3];
	struct sp_strv *lines = sp_strv_of("# Training readiness", "", NULL);
	size_t i;

	sp_strv_push(lines, sp_fmt("Recommendation: **%s**", self->recommendation));
	sp_strv_push(lines, "");

	stages[0] = self->sft;
	stages[1] = self->unpaired_preference;
	stages[2] = self->paired_preference;

	for (i = 0; i < 3; i++) {
		sp_strv_push(lines, sp_fmt("## %s", stages[i]->stage));
		sp_strv_push(lines, "");
		sp_strv_push(lines, sp_fmt("State: %s (%s)", stages[i]->state, stages[i]->level));
		sp_strv_push(lines, sp_fmt("Reasons: %s", joined_or_none(stages[i]->reasons)));
		sp_strv_push(lines, sp_fmt("Warnings: %s", joined_or_none(stages[i]->warnings)));
		sp_strv_push(lines, "");
	}

	return sp_join("\n", lines);
}

/**
 * @brief Allocates a policy with the default thresholds.
 *
 * @return The new policy.
 */

struct training_readiness_policy *training_readiness_policy_new(void)
{
	struct training_readiness_policy *self = SP_NEW(struct training_readiness_policy);

	self->sft_smoke_train_samples = 1;
	self->sft_experiment_samples = 100;
	self->sft_experiment_split_groups = 20;
	self->sft_experiment_projects = 2;
	self->minimum_validation_samples = 1;
	self->minimum_test_samples = 1;
	self->unpaired_smoke_per_class = 1;
	self->unpaired_experiment_per_class = 50;
	self->unpaired_experiment_groups = 20;
	self->paired_smoke_pairs = 1;
	self->paired_experiment_pairs = 50;
	self->paired_experiment_contexts = 20;
	self->maximum_quarantine_rate = .05;
	self->maximum_duplicate_rate = .30;
	self->minimum_strong_evidence_rate = .80;
	self->maximum_preference_class_ratio = 4.0;
	self->allow_preference_without_sft_baseline = false;
	self->policy_version = TRAINING_READINESS_READINESS_POLICY_VERSION;

	return self;
}

/**
 * @brief Applies the checks a policy must pass once its fields are set.
 *
 * Call it after changing a policy, before using it.
 *
 * @param self  Policy to check.
 * @return 0 when the thresholds are coherent, -1 with a pending error otherwise.
 * @exception ValueError when a count is negative, a rate is outside [0, 1] or
 *            the class ratio is below one.
 */

int training_readiness_policy_validate(const struct training_readiness_policy *self)
{
	sp_val *fields = training_readiness_policy_to_val(self);
	const char *name;
	sp_val *value;

	/*
	 * The count thresholds are recognised by name rather than listed, so a
	 * new one is validated the moment it is added to the policy.
	 */

	SPV_DICT_FOREACH(fields, name, value) {
		if ((sp_contains(name, "samples") || sp_contains(name, "groups") ||
		     sp_contains(name, "pairs") || sp_contains(name, "contexts") ||
		     sp_contains(name, "per_class")) &&
		    (spv_is_int(value) || spv_is_bool(value)) && spv_as_int(value, 0) < 0)
			return SP_RAISE_INT(&ValueError,
					    "readiness count thresholds cannot be negative");
	}

	if (!(self->maximum_quarantine_rate >= 0 && self->maximum_quarantine_rate <= 1))
		return SP_RAISE_INT(&ValueError, "quarantine rate must be between zero and one");

	if (!(self->maximum_duplicate_rate >= 0 && self->maximum_duplicate_rate <= 1))
		return SP_RAISE_INT(&ValueError, "duplicate rate must be between zero and one");

	if (!(self->minimum_strong_evidence_rate >= 0 && self->minimum_strong_evidence_rate <= 1))
		return SP_RAISE_INT(&ValueError, "evidence rate must be between zero and one");

	if (self->maximum_preference_class_ratio < 1)
		return SP_RAISE_INT(&ValueError, "class ratio must be at least one");

	return 0;
}

/**
 * @brief Gives the policy as a dict of its thresholds.
 *
 * @param self  Policy to serialise.
 * @return A dict holding every field under its own name.
 */

sp_val *training_readiness_policy_to_val(const struct training_readiness_policy *self)
{
	return spv_dict_of(
		"sft_smoke_train_samples", spv_int(self->sft_smoke_train_samples),
		"sft_experiment_samples", spv_int(self->sft_experiment_samples),
		"sft_experiment_split_groups", spv_int(self->sft_experiment_split_groups),
		"sft_experiment_projects", spv_int(self->sft_experiment_projects),
		"minimum_validation_samples", spv_int(self->minimum_validation_samples),
		"minimum_test_samples", spv_int(self->minimum_test_samples),
		"unpaired_smoke_per_class", spv_int(self->unpaired_smoke_per_class),
		"unpaired_experiment_per_class", spv_int(self->unpaired_experiment_per_class),
		"unpaired_experiment_groups", spv_int(self->unpaired_experiment_groups),
		"paired_smoke_pairs", spv_int(self->paired_smoke_pairs),
		"paired_experiment_pairs", spv_int(self->paired_experiment_pairs),
		"paired_experiment_contexts", spv_int(self->paired_experiment_contexts),
		"maximum_quarantine_rate", spv_float(self->maximum_quarantine_rate),
		"maximum_duplicate_rate", spv_float(self->maximum_duplicate_rate),
		"minimum_strong_evidence_rate", spv_float(self->minimum_strong_evidence_rate),
		"maximum_preference_class_ratio", spv_float(self->maximum_preference_class_ratio),
		"allow_preference_without_sft_baseline",
		spv_bool(self->allow_preference_without_sft_baseline),
		"policy_version", spv_int(self->policy_version), NULL);
}

/**
 * @brief Binds an evaluator to a store and to its policies.
 *
 * @param store       Store to read.
 * @param policy      Thresholds; NULL for the defaults.
 * @param governance  Governance policy; NULL for the production one.
 * @param split       Split percentages; NULL for the defaults.
 * @return The new evaluator.
 */

struct training_readiness_evaluator *
training_readiness_evaluator_new(struct training_store *store,
				 struct training_readiness_policy *policy,
				 struct training_data_governance_policy *governance,
				 struct split_configuration *split)
{
	struct training_readiness_evaluator *self = SP_NEW(struct training_readiness_evaluator);

	self->store = store;
	self->policy = policy ? policy : training_readiness_policy_new();
	self->governance = governance ? governance : training_data_governance_policy_new();
	self->split = split ? split : split_configuration_new();

	return self;
}

/**
 * @brief Adds one to a counter kept in a dict.
 *
 * @param counter  Dict of key to count.
 * @param key      Key counted; NULL counts under "null", as JSON writes it.
 */

static void count(sp_val *counter, const char *key)
{
	key = key ? key : "null";
	spv_set_int(counter, key, spv_get_int(counter, key, 0) + 1);
}

/**
 * @brief Gives a copy of a dict with its keys in code-point order.
 *
 * @param dict  Dict to sort.
 * @return The sorted copy.
 */

static sp_val *sorted_dict(const sp_val *dict)
{
	struct sp_strv *keys = sp_strv_sorted(spv_keys(dict));
	sp_val *result = spv_dict();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_set(result, keys->items[i], spv_get(dict, keys->items[i]));

	return result;
}

/**
 * @brief Orders manifest entries by the text of their episode identifier.
 *
 * @param a    First entry.
 * @param b    Second entry.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int by_episode_id(const void *a, const void *b, void *ctx)
{
	return strcmp(spv_to_str(spv_get(static_cast<const sp_val*>(a), "episode_id")), spv_to_str(spv_get(static_cast<const sp_val*>(b), "episode_id")));
}

/**
 * @brief Summarises a list of lengths.
 *
 * @param values  Lengths, in any order; sorted in place.
 * @param n       Number of lengths.
 * @return Dict with count, minimum, maximum and the upper median.
 */

static sp_val *lengths(int64_t *values, size_t n)
{
	size_t i;
	size_t j;
	int64_t swap;

	for (i = 1; i < n; i++) {
		for (j = i; j > 0 && values[j - 1] > values[j]; j--) {
			swap = values[j];
			values[j] = values[j - 1];
			values[j - 1] = swap;
		}
	}

	return spv_dict_of("count", spv_int((int64_t)n),
			   "minimum", spv_int(n ? values[0] : 0),
			   "maximum", spv_int(n ? values[n - 1] : 0),
			   "median", spv_int(n ? values[n / 2] : 0), NULL);
}

/**
 * @brief Tells whether both episodes of a pair are allowed.
 *
 * @param item     Pair candidate.
 * @param allowed  Allowed episode identifiers.
 * @return true when the chosen and the rejected episode are both allowed.
 */

static bool pair_allowed(const struct preference_candidate *item, const struct sp_set *allowed)
{
	return sp_set_has(allowed, item->chosen_episode_id) &&
	       sp_set_has(allowed, item->rejected_episode_id);
}

/**
 * @brief Counts the distinct completions of a context that carry a label.
 *
 * @param values  struct turn_observation * of one context.
 * @param label   Label wanted; NULL counts every completion.
 * @return Number of distinct completion hashes.
 */

static int64_t distinct_completions(const struct sp_vec *values, const char *label)
{
	struct sp_set *hashes = sp_set_new();
	const struct turn_observation *item;
	size_t i;

	for (i = 0; i < values->len; i++) {
		item = static_cast<const struct turn_observation*>(values->items[i]);

		if (!label || sp_streq(item->label, label))
			sp_set_add(hashes, item->completion_hash ? item->completion_hash : "");
	}

	return (int64_t)sp_set_len(hashes);
}

/**
 * @brief Recomputes the preference report over the governed subset only.
 *
 * The builder's own report covers everything it saw; readiness must judge
 * only the episodes governance allows, so the figures are derived again from
 * the filtered observations rather than reused.
 *
 * @param build    Preference build over the whole store.
 * @param allowed  Allowed episode identifiers.
 * @return The report dict.
 */

static sp_val *filtered_preference_report(const struct preference_build_result *build,
					  const struct sp_set *allowed)
{
	const char *desirable = outcome_label_str(OUTCOME_LABEL_DESIRABLE);
	const char *undesirable = outcome_label_str(OUTCOME_LABEL_UNDESIRABLE);
	const char *unknown = outcome_label_str(OUTCOME_LABEL_UNKNOWN);
	struct sp_vec *observations = sp_vec_new();
	struct sp_map *by_context = sp_map_new();
	const struct turn_observation *observation;
	const struct preference_candidate *pair;
	const struct outcome_preference_sample *sample;
	struct sp_vec *group;
	sp_val *labels = spv_dict();
	int64_t approved_pairs = 0;
	int64_t needs_review = 0;
	int64_t conflicts = 0;
	int64_t recoveries = 0;
	int64_t exact_relationships = 0;
	int64_t collisions = 0;
	int64_t positive = 0;
	int64_t negative = 0;
	int64_t grounded;
	const char *key;
	void *value;
	size_t i;

	for (i = 0; i < build->observations->len; i++) {
		observation = static_cast<const struct turn_observation*>(build->observations->items[i]);

		if (sp_set_has(allowed, observation->episode_id))
			sp_vec_push(observations, (void *)observation);
	}

	for (i = 0; i < build->all_paired->len; i++) {
		pair = static_cast<const struct preference_candidate*>(build->all_paired->items[i]);

		if (!pair_allowed(pair, allowed))
			continue;

		conflicts += sp_streq(pair->comparison_status, "CONFLICT");
		needs_review += sp_streq(pair->review_status, "NEEDS_REVIEW");
	}

	for (i = 0; i < build->paired->len; i++)
		approved_pairs += pair_allowed(static_cast<const struct preference_candidate*>(build->paired->items[i]), allowed);

	for (i = 0; i < build->unpaired->len; i++) {
		sample = static_cast<const struct outcome_preference_sample*>(build->unpaired->items[i]);

		if (!sp_set_has(allowed, sample->source_episode_id))
			continue;

		positive += sample->desirable;
		negative += !sample->desirable;
	}

	for (i = 0; i < observations->len; i++) {
		observation = static_cast<const struct turn_observation*>(observations->items[i]);
		count(labels, observation->label);
		recoveries += observation->recovery_turn_ids && observation->recovery_turn_ids->len;
		group = static_cast<struct sp_vec*>(sp_map_get(by_context, sp_or(observation->context_hash, "")));

		if (!group) {
			group = sp_vec_new();
			sp_map_set(by_context, sp_or(observation->context_hash, ""), group);
		}

		sp_vec_push(group, (void *)observation);
	}

	/*
	 * How many good/bad comparisons the data supports in principle: every
	 * distinct desirable answer against every distinct undesirable one for
	 * the same context. The pairability rate measures what was realised
	 * against that, plus the recoveries that could not be paired.
	 */

	SP_MAP_FOREACH(by_context, key, value) {
		(void)key;
		exact_relationships += distinct_completions(static_cast<const struct sp_vec*>(value), desirable) *
				       distinct_completions(static_cast<const struct sp_vec*>(value), undesirable);
		collisions += distinct_completions(static_cast<const struct sp_vec*>(value), NULL) > 1;
	}

	grounded = exact_relationships + recoveries;

	return spv_dict_of(
		"source_turns",
		spv_dict_of("considered", spv_int((int64_t)observations->len),
			    "desirable", spv_int(spv_get_int(labels, desirable, 0)),
			    "undesirable", spv_int(spv_get_int(labels, undesirable, 0)),
			    "unknown", spv_int(spv_get_int(labels, unknown, 0)), NULL),
		"paired_candidates",
		spv_dict_of("AUTO_APPROVED", spv_int(approved_pairs),
			    "NEEDS_REVIEW", spv_int(needs_review),
			    "conflicts", spv_int(conflicts),
			    "exact_context_collisions", spv_int(collisions), NULL),
		"unpaired",
		spv_dict_of("positive", spv_int(positive), "negative", spv_int(negative),
			    "unknown_excluded", spv_int(spv_get_int(labels, unknown, 0)), NULL),
		"recovery", spv_dict_of("relationships", spv_int(recoveries), NULL),
		"pairability_rate",
		spv_float(grounded ? (double)approved_pairs / (double)grounded : 0.0), NULL);
}

/**
 * @brief Tells whether a sample carries a label that marks a failed trajectory.
 *
 * @param labels  Source labels of the sample.
 * @return true when one of them is a failure label.
 */

static bool contaminated(const struct sp_strv *labels)
{
	return labels && (sp_strv_contains(labels, "failed_tool_action") ||
			  sp_strv_contains(labels, "repeated_action") ||
			  sp_strv_contains(labels, "stalled") ||
			  sp_strv_contains(labels, "stale_verification"));
}

/**
 * @brief Gives the SFT stage verdict: enough samples, spread widely enough, clean enough.
 *
 * @param self           Evaluator.
 * @param samples        struct sft_sample * approved and allowed.
 * @param all_samples    struct sft_sample * allowed, held-back ones included.
 * @param episode_count  Allowed source episodes.
 * @param project_count  Distinct allowed projects.
 * @param duplicate      Duplicates dropped from allowed episodes.
 * @return The verdict.
 */

static struct training_stage_readiness *sft_stage(struct training_readiness_evaluator *self,
						  const struct sp_vec *samples,
						  const struct sp_vec *all_samples,
						  int64_t episode_count, int64_t project_count,
						  int64_t duplicate)
{
	const char *approved = review_status_str(REVIEW_STATUS_AUTO_APPROVED);
	const struct training_readiness_policy *policy = self->policy;
	struct sp_strv *reasons = sp_strv_new();
	struct sp_strv *warnings = sp_strv_new();
	struct sp_set *groups = sp_set_new();
	const struct sft_sample *item;
	sp_val *splits = spv_dict();
	sp_val *verification_states = spv_dict();
	sp_val *target_types = spv_dict();
	sp_val *metrics;
	int64_t quarantine = 0;
	int64_t contamination = 0;
	int64_t overlong = 0;
	int64_t train;
	int64_t validation;
	int64_t test;
	double qrate;
	double drate;
	bool experiment;
	size_t i;

	for (i = 0; i < samples->len; i++) {
		item = static_cast<const struct sft_sample*>(samples->items[i]);
		count(splits, item->split);
		sp_set_add(groups, sp_or(item->split_group_id, ""));
		contamination += contaminated(item->source_labels);
		count(verification_states, item->verification_state);
		count(target_types, item->sample_type);
	}

	for (i = 0; i < all_samples->len; i++) {
		item = static_cast<const struct sft_sample*>(all_samples->items[i]);
		quarantine += !sp_streq(item->review_status, approved);
		overlong += sp_streq(item->length_status, "OVERLONG");
	}

	train = spv_get_int(splits, "train", 0);
	validation = spv_get_int(splits, "validation", 0);
	test = spv_get_int(splits, "test", 0);
	qrate = all_samples->len ? (double)quarantine / (double)all_samples->len : 0.0;
	drate = all_samples->len || duplicate
			? (double)duplicate / (double)((int64_t)all_samples->len + duplicate) : 0.0;
	metrics = spv_dict_of("auto_approved", spv_int((int64_t)samples->len),
			      "source_episodes", spv_int(episode_count),
			      "train", spv_int(train),
			      "validation", spv_int(validation),
			      "test", spv_int(test),
			      "split_groups", spv_int((int64_t)sp_set_len(groups)),
			      "projects", spv_int(project_count),
			      "quarantine_rate", spv_float(qrate),
			      "duplicate_rate", spv_float(drate),
			      "tool_integrity", spv_bool(true),
			      "failure_contamination", spv_int(contamination),
			      "verification_states", verification_states,
			      "overlong", spv_int(overlong),
			      "redacted_or_quarantined", spv_int(quarantine),
			      "target_types", target_types, NULL);

	/*
	 * No approved samples but some quarantined ones is a different problem
	 * from having no data at all, and the operator is told which.
	 */

	if (!samples->len) {
		bool quarantined = all_samples->len > 0;

		return make_stage("SFT",
				  training_readiness_state_str(
					  quarantined ? TRAINING_READINESS_STATE_NEEDS_REVIEW
						      : TRAINING_READINESS_STATE_COLLECTING),
				  readiness_level_str(READINESS_LEVEL_NOT_READY),
				  sp_strv_of(quarantined ? "too_many_quarantined_samples"
							 : "no_real_auto_approved_samples", NULL),
				  sp_strv_new(), metrics);
	}

	/* Reasons block the stage; warnings only keep it out of EXPERIMENT. */

	if (train < policy->sft_smoke_train_samples)
		sp_strv_push(reasons, "insufficient_train_samples");

	if (qrate > policy->maximum_quarantine_rate)
		sp_strv_push(reasons, "too_many_quarantined_samples");

	if (drate > policy->maximum_duplicate_rate)
		sp_strv_push(warnings, "excessive_duplicate_rate");

	/*
	 * A real experiment needs volume AND spread: a hundred samples from one
	 * task family would measure memorization, not capability.
	 */

	experiment = (int64_t)samples->len >= policy->sft_experiment_samples &&
		     (int64_t)sp_set_len(groups) >= policy->sft_experiment_split_groups &&
		     project_count >= policy->sft_experiment_projects &&
		     validation >= policy->minimum_validation_samples &&
		     test >= policy->minimum_test_samples;

	if (validation < policy->minimum_validation_samples)
		sp_strv_push(warnings, "no_validation_split");

	if (test < policy->minimum_test_samples)
		sp_strv_push(warnings, "no_test_split");

	if ((int64_t)sp_set_len(groups) < policy->sft_experiment_split_groups)
		sp_strv_push(warnings, "insufficient_task_diversity");

	return make_stage("SFT",
			  training_readiness_state_str(
				  reasons->len ? TRAINING_READINESS_STATE_NEEDS_REVIEW
					       : TRAINING_READINESS_STATE_READY),
			  readiness_level_str(reasons->len ? READINESS_LEVEL_NOT_READY
					      : experiment ? READINESS_LEVEL_READY_FOR_EXPERIMENT
							   : READINESS_LEVEL_READY_FOR_SMOKE),
			  reasons, sp_strv_unique(warnings), metrics);
}

/**
 * @brief Gives the unpaired stage verdict: both classes present, and not too lopsided.
 *
 * @param self         Evaluator.
 * @param samples      struct outcome_preference_sample * approved and allowed.
 * @param all_samples  struct outcome_preference_sample * allowed; unused by the verdict.
 * @param report       Filtered preference report.
 * @return The verdict.
 */

static struct training_stage_readiness *unpaired_stage(struct training_readiness_evaluator *self,
						       const struct sp_vec *samples,
						       const struct sp_vec *all_samples,
						       const sp_val *report)
{
	const struct training_readiness_policy *policy = self->policy;
	struct sp_strv *reasons = sp_strv_new();
	struct sp_strv *warnings = sp_strv_new();
	struct sp_set *groups = sp_set_new();
	const struct outcome_preference_sample *item;
	sp_val *splits = spv_dict();
	sp_val *metrics;
	int64_t positive = 0;
	int64_t negative;
	int64_t strong = 0;
	int64_t smaller;
	int64_t larger;
	double ratio;
	double strong_rate;
	bool experiment;
	size_t i;

	for (i = 0; i < samples->len; i++) {
		item = static_cast<const struct outcome_preference_sample*>(samples->items[i]);
		positive += item->desirable;
		strong += sp_streq(item->evidence_strength, "STRONG");
		sp_set_add(groups, sp_or(item->split_group_id, ""));
		count(splits, item->split);
	}

	negative = (int64_t)samples->len - positive;
	smaller = positive < negative ? positive : negative;
	larger = positive > negative ? positive : negative;
	ratio = (double)larger / (double)(smaller > 1 ? smaller : 1);
	strong_rate = samples->len ? (double)strong / (double)samples->len : 0.0;
	metrics = spv_dict_of("positive", spv_int(positive),
			      "negative", spv_int(negative),
			      "split_groups", spv_int((int64_t)sp_set_len(groups)),
			      "strong_evidence_rate", spv_float(strong_rate),
			      "class_ratio", spv_float(samples->len ? ratio : 0.0),
			      "split_sizes", splits,
			      "unknown_excluded",
			      spv_copy(spv_get(spv_get(report, "unpaired"), "unknown_excluded")),
			      NULL);

	if (!samples->len)
		return make_stage("UNPAIRED_PREFERENCE", "COLLECTING", "NOT_READY",
				  sp_strv_of("no_grounded_outcome_samples", NULL), sp_strv_new(),
				  metrics);

	/*
	 * One class alone teaches nothing about preference: the model would
	 * learn only what everything has in common.
	 */

	if (smaller < policy->unpaired_smoke_per_class)
		sp_strv_push(reasons, "missing_preference_class");

	if (ratio > policy->maximum_preference_class_ratio)
		sp_strv_push(warnings, "preference_class_imbalance");

	if (strong_rate < policy->minimum_strong_evidence_rate)
		sp_strv_push(warnings, "insufficient_strong_evidence");

	experiment = smaller >= policy->unpaired_experiment_per_class &&
		     (int64_t)sp_set_len(groups) >= policy->unpaired_experiment_groups &&
		     spv_get_int(splits, "validation", 0) >= policy->minimum_validation_samples &&
		     spv_get_int(splits, "test", 0) >= policy->minimum_test_samples &&
		     !warnings->len;

	return make_stage("UNPAIRED_PREFERENCE", reasons->len ? "NEEDS_REVIEW" : "READY",
			  reasons->len ? "NOT_READY"
			  : experiment ? "READY_FOR_EXPERIMENT" : "READY_FOR_SMOKE",
			  reasons, warnings, metrics);
}

/**
 * @brief Gives the paired stage verdict; any contradiction blocks it outright.
 *
 * @param self     Evaluator.
 * @param samples  struct preference_candidate * approved and allowed.
 * @param report   Filtered preference report.
 * @return The verdict.
 */

static struct training_stage_readiness *paired_stage(struct training_readiness_evaluator *self,
						     const struct sp_vec *samples,
						     const sp_val *report)
{
	const struct training_readiness_policy *policy = self->policy;
	struct sp_strv *reasons = sp_strv_new();
	struct sp_set *contexts = sp_set_new();
	const struct preference_candidate *item;
	sp_val *splits = spv_dict();
	sp_val *metrics;
	int64_t conflicts;
	bool experiment;
	size_t i;

	for (i = 0; i < samples->len; i++) {
		item = static_cast<const struct preference_candidate*>(samples->items[i]);
		sp_set_add(contexts, sp_or(item->decision_context_hash, ""));
		count(splits, item->split);
	}

	conflicts = spv_get_int(spv_get(report, "paired_candidates"), "conflicts", 0);
	metrics = spv_dict_of("auto_approved", spv_int((int64_t)samples->len),
			      "decision_contexts", spv_int((int64_t)sp_set_len(contexts)),
			      "conflicts", spv_int(conflicts),
			      "pairability_rate", spv_copy(spv_get(report, "pairability_rate")),
			      "split_sizes", splits, NULL);

	if (!samples->len)
		return make_stage("PAIRED_PREFERENCE", conflicts ? "NEEDS_REVIEW" : "COLLECTING",
				  "NOT_READY",
				  sp_strv_of(conflicts ? "preference_conflicts"
						       : "no_exact_context_pairs", NULL),
				  sp_strv_new(), metrics);

	if (conflicts)
		sp_strv_push(reasons, "preference_conflicts");

	if ((int64_t)samples->len < policy->paired_smoke_pairs)
		sp_strv_push(reasons, "insufficient_exact_context_pairs");

	experiment = (int64_t)samples->len >= policy->paired_experiment_pairs &&
		     (int64_t)sp_set_len(contexts) >= policy->paired_experiment_contexts &&
		     spv_get_int(splits, "validation", 0) >= policy->minimum_validation_samples &&
		     spv_get_int(splits, "test", 0) >= policy->minimum_test_samples && !conflicts;

	return make_stage("PAIRED_PREFERENCE", reasons->len ? "NEEDS_REVIEW" : "READY",
			  reasons->len ? "NOT_READY"
			  : experiment ? "READY_FOR_EXPERIMENT" : "READY_FOR_SMOKE",
			  reasons, sp_strv_new(), metrics);
}

/**
 * @brief Decides what to do next, in order: fix the data, get more, or train.
 *
 * @param self      Evaluator.
 * @param sft       SFT verdict.
 * @param unpaired  Unpaired preference verdict.
 * @param paired    Paired preference verdict.
 * @return The recommendation.
 */

static enum training_strategy_recommendation
recommend(struct training_readiness_evaluator *self, const struct training_stage_readiness *sft,
	  const struct training_stage_readiness *unpaired,
	  const struct training_stage_readiness *paired)
{
	const char *experiment = readiness_level_str(READINESS_LEVEL_READY_FOR_EXPERIMENT);

	/*
	 * Data a human has to look at comes first: no amount of collecting
	 * resolves a contradiction already in the corpus.
	 */

	if (sp_streq(sft->state, "NEEDS_REVIEW") ||
	    sp_strv_contains(paired->reasons, "preference_conflicts"))
		return TRAINING_STRATEGY_RECOMMENDATION_NEEDS_MANUAL_DATA_REVIEW;

	if (sp_streq(sft->level, readiness_level_str(READINESS_LEVEL_NOT_READY)))
		return TRAINING_STRATEGY_RECOMMENDATION_COLLECT_MORE_DATA;

	/*
	 * Preference training refines a model that already behaves; without an
	 * SFT baseline it is recommended only when the policy explicitly allows.
	 */

	if (!self->policy->allow_preference_without_sft_baseline) {
		if (sp_streq(paired->level, experiment))
			return TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_PAIRED_PREFERENCE;

		if (sp_streq(unpaired->level, experiment))
			return TRAINING_STRATEGY_RECOMMENDATION_SFT_THEN_UNPAIRED_PREFERENCE;
	}

	return TRAINING_STRATEGY_RECOMMENDATION_SFT_ONLY;
}

/**
 * @brief Builds the readiness report of the store.
 *
 * The dataset builders run over the whole store and their output is filtered
 * afterwards: split assignment must not depend on what governance allows.
 *
 * @param self              Evaluator.
 * @param token_validation  Result of an exact tokenizer check, a dict; NULL
 *                          when lengths were only estimated.
 * @return The report; NULL with a pending error on failure.
 * @exception TrainingStoreError when an indexed episode cannot be loaded.
 * @exception SFTDatasetError when the SFT builder fails.
 * @exception PreferenceDatasetError when the preference builder fails.
 */

struct training_readiness_report *
training_readiness_evaluator_evaluate(struct training_readiness_evaluator *self,
				      const sp_val *token_validation)
{
	struct training_readiness_report *report;
	struct sft_export_configuration *sft_configuration;
	struct preference_configuration *pref_configuration;
	struct sft_dataset_builder *sft_builder;
	struct preference_dataset_builder *pref_builder;
	struct sft_build_result *sft_build;
	struct preference_build_result *pref_build;
	struct training_stage_readiness *sft;
	struct training_stage_readiness *unpaired;
	struct training_stage_readiness *paired;
	struct governance_decision *decision;
	struct training_episode *episode;
	struct sp_vec *entries;
	struct sp_vec *sft_samples = sp_vec_new();
	struct sp_vec *all_sft = sp_vec_new();
	struct sp_vec *unpaired_samples = sp_vec_new();
	struct sp_vec *all_unpaired = sp_vec_new();
	struct sp_vec *paired_samples = sp_vec_new();
	struct sp_set *allowed_ids = sp_set_new();
	struct sp_strv *warnings;
	const struct sft_sample *sample;
	const struct outcome_preference_sample *outcome;
	const sp_val *metadata;
	sp_val *exclusions = spv_dict();
	sp_val *origins = spv_dict();
	sp_val *projects = spv_dict();
	sp_val *checksums = spv_dict();
	sp_val *sample_types = spv_dict();
	sp_val *preference_report;
	sp_val *validation;
	sp_val *distribution;
	sp_val *sources;
	sp_val *source;
	const char *key;
	int64_t *token_counts;
	int64_t episode_count = 0;
	int64_t duplicate_count = 0;
	size_t i;
	size_t j;

	entries = training_store_iterate_metadata(self->store, NULL);

	if (!entries)
		return NULL;

	entries = sp_vec_copy(entries);
	sp_vec_sort(entries, by_episode_id, NULL);

	for (i = 0; i < entries->len; i++) {
		metadata = static_cast<const sp_val*>(entries->items[i]);

		if (!spv_has(metadata, "episode_id"))
			return static_cast<struct training_readiness_report*>(sp_raise(&KeyError, "'episode_id'"));

		episode = training_store_load_episode(self->store,
						      spv_to_str(spv_get(metadata, "episode_id")));

		if (!episode)
			return NULL;

		decision = training_data_governance_policy_assess(self->governance, episode);

		if (!decision)
			return NULL;

		count(origins, decision->origin);

		if (!decision->allowed) {
			for (j = 0; j < decision->reasons->len; j++)
				count(exclusions, decision->reasons->items[j]);

			continue;
		}

		episode_count++;
		count(projects, decision->project);
		spv_set_str(checksums, episode->episode_id,
			    spv_has(metadata, "checksum")
				    ? spv_to_str(spv_get(metadata, "checksum")) : "");
	}

	/*
	 * The builders run over the whole store and are filtered afterwards:
	 * split assignment must not depend on what governance happens to allow.
	 */

	SPV_DICT_FOREACH(checksums, key, source) {
		(void)source;
		sp_set_add(allowed_ids, key);
	}

	sft_configuration = sft_export_configuration_new();
	sft_configuration->split = self->split;
	sft_builder = sft_dataset_builder_new(self->store, sft_configuration, NULL, NULL);

	if (!sft_builder)
		return NULL;

	sft_build = sft_dataset_builder_build(sft_builder);

	if (!sft_build)
		return NULL;

	pref_configuration = preference_configuration_new();
	pref_configuration->split = self->split;
	pref_builder = preference_dataset_builder_new(self->store, pref_configuration, NULL, NULL);

	if (!pref_builder)
		return NULL;

	pref_build = preference_dataset_builder_build(pref_builder);

	if (!pref_build)
		return NULL;

	for (i = 0; i < sft_build->samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(sft_build->samples->items[i]);

		if (sp_set_has(allowed_ids, sample->episode_id))
			sp_vec_push(sft_samples, (void *)sample);
	}

	for (i = 0; i < pref_build->unpaired->len; i++) {
		outcome = static_cast<const struct outcome_preference_sample*>(pref_build->unpaired->items[i]);

		if (sp_set_has(allowed_ids, outcome->source_episode_id))
			sp_vec_push(unpaired_samples, (void *)outcome);
	}

	for (i = 0; i < pref_build->paired->len; i++) {
		if (pair_allowed(static_cast<const struct preference_candidate*>(pref_build->paired->items[i]), allowed_ids))
			sp_vec_push(paired_samples, pref_build->paired->items[i]);
	}

	/*
	 * The all_* sets include what was held back for review, which is what
	 * the quarantine rate is measured against.
	 */

	for (i = 0; i < sft_build->all_samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(sft_build->all_samples->items[i]);

		if (sp_set_has(allowed_ids, sample->episode_id))
			sp_vec_push(all_sft, (void *)sample);
	}

	for (i = 0; i < pref_build->all_unpaired->len; i++) {
		outcome = static_cast<const struct outcome_preference_sample*>(pref_build->all_unpaired->items[i]);

		if (sp_set_has(allowed_ids, outcome->source_episode_id))
			sp_vec_push(all_unpaired, (void *)outcome);
	}

	SPV_DICT_FOREACH(sft_build->duplicate_sources, key, sources) {
		(void)key;

		SPV_LIST_FOREACH(sources, source) {
			if (spv_is_str(spv_get(source, "episode_id")) &&
			    sp_set_has(allowed_ids, spv_get_str(source, "episode_id")))
				duplicate_count++;
		}
	}

	preference_report = filtered_preference_report(pref_build, allowed_ids);
	sft = sft_stage(self, sft_samples, all_sft, episode_count,
			(int64_t)spv_len(projects), duplicate_count);
	unpaired = unpaired_stage(self, unpaired_samples, all_unpaired, preference_report);
	paired = paired_stage(self, paired_samples, preference_report);

	if (spv_truthy(token_validation))
		validation = spv_copy(token_validation);
	else
		validation = spv_dict_of("kind", spv_str("approximate"), "exact", spv_bool(false),
					 "requires_preprocessing_validation", spv_bool(true),
					 NULL);

	/*
	 * Without a real tokenizer the lengths are estimates, so the stage is
	 * warned rather than blocked: the bundle re-checks them exactly.
	 */

	if (!spv_truthy(spv_get(validation, "exact"))) {
		warnings = sp_strv_copy(sft->warnings);
		sp_strv_push(warnings, "token_lengths_unvalidated");
		sft = make_stage(sft->stage, sft->state, sft->level, sft->reasons,
				 sp_strv_unique(warnings), sft->metrics);
	}

	token_counts = SP_NEW_N(int64_t, sft_samples->len + 1);

	for (i = 0; i < sft_samples->len; i++) {
		sample = static_cast<const struct sft_sample*>(sft_samples->items[i]);
		count(sample_types, sample->sample_type);
		token_counts[i] = sample->token_count;
	}

	distribution = spv_dict_of("real_source_episodes", spv_int(episode_count),
				   "source_episode_checksums", checksums,
				   "projects", sorted_dict(projects),
				   "sft_sample_types", sorted_dict(sample_types),
				   "sft_context_lengths", lengths(token_counts, sft_samples->len),
				   "preference", preference_report, NULL);

	report = training_readiness_report_new();
	report->policy_version = self->policy->policy_version;
	report->sft = sft;
	report->unpaired_preference = unpaired;
	report->paired_preference = paired;
	report->recommendation =
		training_strategy_recommendation_str(recommend(self, sft, unpaired, paired));
	report->governance =
		spv_dict_of("policy", training_data_governance_policy_to_val(self->governance),
			    "origin_distribution", sorted_dict(origins),
			    "exclusions", sorted_dict(exclusions), NULL);
	report->distribution = distribution;
	report->token_validation = validation;

	return report;
}

/**
 * @brief Names the index of a training store; nothing is created yet.
 *
 * @param root  Root directory of the training store.
 * @return The new index.
 */

struct training_readiness_index *training_readiness_index_new(const char *root)
{
	struct training_readiness_index *self = SP_NEW(struct training_readiness_index);
	char *resolved = sp_path_resolve(root, false);

	self->directory = sp_path_div(resolved ? resolved : sp_path_abspath(root), "datasets",
				      "readiness", NULL);
	self->path = sp_path_div(self->directory, "summary.json", NULL);
	self->checksum_path = sp_path_div(self->directory, "summary.sha256", NULL);

	return self;
}

/**
 * @brief Replaces a file of the index atomically.
 *
 * @param path     Destination.
 * @param content  Text to write.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception OSError from any step.
 */

static int index_write(const char *path, const char *content)
{
	struct sp_atomic_opts opts = { .prefix = ".tmp-", .mode = 0600 };

	return sp_fs_write_atomic(path, content, strlen(content), &opts);
}

/**
 * @brief Records one episode in the index and rewrites it atomically.
 *
 * @param self     Index.
 * @param episode  Episode just sealed.
 * @return 0 on success, -1 with a pending error on failure.
 * @exception ValueError when the existing index is corrupt or unsupported.
 * @exception OSError on a filesystem failure.
 */

int training_readiness_index_update_episode(struct training_readiness_index *self,
					    const struct training_episode *episode)
{
	sp_val *value;
	sp_val *episodes;
	sp_val *project;
	char *group;
	char *encoded;

	if (sp_fs_mkdir(self->directory, 0700, true, true) < 0)
		return -1;

	value = training_readiness_index_load(self);

	if (!value)
		return -1;

	episodes = spv_get(value, "episodes");

	if (!spv_is_dict(episodes))
		return SP_RAISE_INT(&KeyError, "'episodes'");

	group = training_splits_split_group_for_episode(episode);

	if (!group)
		return -1;

	project = spv_get(episode->provenance, "project");
	spv_set(episodes, episode->episode_id,
		spv_dict_of("origin",
			    spv_str(training_data_governance_policy_origin_for(episode)),
			    "eligibility", spv_get(episode->training_metadata, "eligibility"),
			    "project", spv_truthy(project) ? project : spv_str("unknown"),
			    "split_group_id", spv_str(group),
			    "turn_count",
			    spv_int(episode->turns ? (int64_t)episode->turns->len : 0),
			    NULL));
	encoded = sp_cat(sp_json_dumps_ex(value, SP_JSON_SORT_KEYS | SP_JSON_COMPACT, -1), "\n",
			 NULL);

	if (index_write(self->path, encoded) < 0)
		return -1;

	return index_write(self->checksum_path, sp_cat(sp_sha256_hex(encoded), "\n", NULL));
}

/**
 * @brief Reads the index after verifying its checksum.
 *
 * @param self  Index.
 * @return The index dict (schema_version, episodes), empty when nothing was
 *         written yet; NULL with a pending error on failure.
 * @exception ValueError when the checksum disagrees or the schema is unsupported.
 * @exception OSError when one of the two files cannot be read.
 * @exception JSONDecodeError when the summary is not JSON.
 */

sp_val *training_readiness_index_load(struct training_readiness_index *self)
{
	struct sp_bytes *content;
	char *expected;
	sp_val *value;

	if (!sp_fs_exists(self->path) && !sp_fs_exists(self->checksum_path))
		return spv_dict_of("schema_version",
				   spv_int(TRAINING_READINESS_READINESS_SCHEMA_VERSION),
				   "episodes", spv_dict(), NULL);

	content = sp_fs_read_bytes(self->path);

	if (!content)
		return NULL;

	expected = sp_fs_read_text(self->checksum_path);

	if (!expected)
		return NULL;

	if (strcmp(sp_sha256_hex_bytes(content->data, content->len), sp_strip(expected)) != 0)
		return static_cast<sp_val*>(sp_raise(&ValueError, "training readiness index checksum mismatch"));

	value = sp_json_loads((const char *)content->data);

	if (sp_err())
		return NULL;

	/* A summary that is not an object is as unsupported as a foreign schema. */

	if (!spv_is_dict(value) ||
	    !spv_eq(spv_get(value, "schema_version"),
		    spv_int(TRAINING_READINESS_READINESS_SCHEMA_VERSION)))
		return static_cast<sp_val*>(sp_raise(&ValueError, "unsupported training readiness index"));

	return value;
}
