/* SPDX-License-Identifier: Apache-2.0 */
/* Shared origin, project and permanent-holdout governance for training data. */

#include <client/training/training_governance.h>

#include <client/training/training_data.h>
#include <client/training/training_splits.h>

static const char *const data_origin_values[] = {
	"NORMAL_USAGE", /* DATA_ORIGIN_NORMAL_USAGE */
	"BENCHMARK", /* DATA_ORIGIN_BENCHMARK */
	"TEST_FIXTURE", /* DATA_ORIGIN_TEST_FIXTURE */
	"SYNTHETIC", /* DATA_ORIGIN_SYNTHETIC */
	"MANUAL_IMPORT", /* DATA_ORIGIN_MANUAL_IMPORT */
	"LICENSED_STANDARD", /* DATA_ORIGIN_LICENSED_STANDARD */
};
static_assert(DATA_ORIGIN_NORMAL_USAGE == 0 && DATA_ORIGIN_BENCHMARK == 1 &&
	      DATA_ORIGIN_TEST_FIXTURE == 2 && DATA_ORIGIN_SYNTHETIC == 3 &&
	      DATA_ORIGIN_MANUAL_IMPORT == 4 && DATA_ORIGIN_LICENSED_STANDARD == 5,
	      "the table follows the order of its enum");

/**
 * @brief Gives the stored text of a data origin.
 *
 * @param origin  Origin to name.
 * @return The value written in episodes and reports, e.g. "NORMAL_USAGE".
 */

const char *data_origin_str(enum data_origin origin)
{
	return data_origin_values[origin];
}

/**
 * @brief Reads a data origin from its stored text.
 *
 * @param text    Candidate value; NULL matches nothing.
 * @param origin  Receives the origin on success; may be NULL.
 * @return true when text names a known origin.
 */

bool data_origin_parse(const char *text, enum data_origin *origin)
{
	size_t i;

	if (!text)
		return false;

	for (i = 0; i < SP_ARRAY_LEN(data_origin_values); i++) {
		if (strcmp(text, data_origin_values[i]) == 0) {
			if (origin)
				*origin = (enum data_origin)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Allocates a decision with no reason and every other field unset.
 *
 * @return The new decision.
 */

GovernanceDecision *GovernanceDecision::create()
{
	GovernanceDecision *self = SP_NEW(GovernanceDecision);

	self->reasons = Strv::create();

	return self;
}

/**
 * @brief Allocates the production policy.
 *
 * No project filter, no holdout group, and only normal usage and manual
 * imports allowed.
 *
 * @return The new policy.
 */

TrainingDataGovernancePolicy *TrainingDataGovernancePolicy::create()
{
	TrainingDataGovernancePolicy *self =
		SP_NEW(TrainingDataGovernancePolicy);

	self->include_projects = Strv::create();
	self->exclude_projects = Strv::create();
	self->permanent_holdout_groups = Strv::create();
	self->allowed_origins = Strv::of(data_origin_str(DATA_ORIGIN_NORMAL_USAGE),
					   data_origin_str(DATA_ORIGIN_MANUAL_IMPORT), NULL);
	self->policy_version = TRAINING_GOVERNANCE_GOVERNANCE_POLICY_VERSION;

	return self;
}

/**
 * @brief Applies the checks a policy must pass once its fields are set.
 *
 * Call it after filling or changing a policy, before using it.
 *
 * @return 0 when the policy is coherent, -1 with a pending error otherwise.
 * @exception ValueError when an allowed origin is unknown, or a project is
 *            both included and excluded.
 */

int TrainingDataGovernancePolicy::validate() const
{
	size_t i;

	for (i = 0; i < this->allowed_origins->len; i++) {
		if (!data_origin_parse(this->allowed_origins->items[i], NULL))
			return SP_RAISE_INT(&ValueError, "unknown allowed data origin");
	}

	for (i = 0; i < this->include_projects->len; i++) {
		if (this->exclude_projects->contains(this->include_projects->items[i]))
			return SP_RAISE_INT(&ValueError,
					    "project cannot be both included and excluded");
	}

	return 0;
}

/**
 * @brief Gives the text of a value, or a default when the value is empty or absent.
 *
 * @param value  Value read from a dict; may be NULL.
 * @param dflt   Text used when the value is falsy.
 * @return The text form of the value, or dflt.
 */

static const char *text_or(const sp_val *value, const char *dflt)
{
	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

/**
 * @brief Gives an episode's data origin.
 *
 * A licensed standard binding overrides what the episode claims, unless the
 * binding is public. An origin nobody can classify becomes "UNKNOWN", which
 * no profile allows.
 *
 * @param episode  Episode to classify.
 * @return A data origin value or "UNKNOWN".
 */

const char *TrainingDataGovernancePolicy::origin_for(const TrainingEpisode *episode)
{
	const sp_val *binding = spv_get(episode->provenance, "standard_binding");
	const char *value;

	/*
	 * A licensed standard overrides whatever the episode claims: work done
	 * against it is licensed data whatever produced it. A public one
	 * restricts nothing, so the episode keeps its own origin; a binding
	 * that does not say is taken as licensed.
	 */

	if (spv_is_dict(binding)) {
		value = sp_upper(text_or(spv_get(binding, "data_origin"),
					 data_origin_str(DATA_ORIGIN_LICENSED_STANDARD)));

		if (strcmp(value, "PUBLIC") != 0)
			return data_origin_parse(value, NULL) ? value : "UNKNOWN";
	}

	/*
	 * An unrecognised origin becomes UNKNOWN, which no profile allows: a
	 * value nobody can classify must not fall through as usable data.
	 */

	value = sp_upper(text_or(spv_get(episode->provenance, "data_origin"),
				 data_origin_str(DATA_ORIGIN_NORMAL_USAGE)));

	return data_origin_parse(value, NULL) ? value : "UNKNOWN";
}

/**
 * @brief Decides whether one episode may be used, and names every reason it may not.
 *
 * @param self     Policy to apply.
 * @param episode  Episode to assess.
 * @return The decision; NULL with a pending error when the split group cannot be derived.
 */

GovernanceDecision *
training_data_governance_policy_assess(const TrainingDataGovernancePolicy *self,
				       const TrainingEpisode *episode)
{
	GovernanceDecision *decision;
	Strv *reasons = Strv::create();
	const char *origin = TrainingDataGovernancePolicy::origin_for(episode);
	const char *project = text_or(spv_get(episode->provenance, "project"), "unknown");
	const char *group = training_splits_split_group_for_episode(episode);

	if (!group)
		return NULL;

	/*
	 * All four checks run: the report names every ground for exclusion, not
	 * just the first, so an operator sees the whole picture at once.
	 */

	if (!self->allowed_origins->contains(origin)) {
		if (strcmp(origin, data_origin_str(DATA_ORIGIN_BENCHMARK)) == 0)
			reasons->push("benchmark_excluded");
		else if (strcmp(origin, data_origin_str(DATA_ORIGIN_TEST_FIXTURE)) == 0)
			reasons->push("test_fixture_excluded");
		else if (strcmp(origin, data_origin_str(DATA_ORIGIN_SYNTHETIC)) == 0)
			reasons->push("synthetic_excluded");
		else if (strcmp(origin, data_origin_str(DATA_ORIGIN_LICENSED_STANDARD)) == 0)
			reasons->push("licensed_standard_review_required");
		else
			reasons->push("origin_not_allowed");
	}

	if (self->include_projects->len && !self->include_projects->contains(project))
		reasons->push("project_not_included");

	if (self->exclude_projects->contains(project))
		reasons->push("project_excluded");

	if (self->permanent_holdout_groups->contains(group))
		reasons->push("permanent_holdout");

	decision = SP_NEW(GovernanceDecision);
	decision->allowed = reasons->len == 0;
	decision->origin = origin;
	decision->project = project;
	decision->split_group_id = group;
	decision->reasons = Strv::unique(reasons);

	return decision;
}

/**
 * @brief Gives the policy as the dict written in readiness and governance reports.
 *
 * @return A dict with policy_version and the four lists.
 */

sp_val *TrainingDataGovernancePolicy::to_val() const
{
	return spv_dict_of("policy_version", spv_int(this->policy_version),
			   "include_projects", spv_from_strv(this->include_projects),
			   "exclude_projects", spv_from_strv(this->exclude_projects),
			   "permanent_holdout_groups",
			   spv_from_strv(this->permanent_holdout_groups),
			   "allowed_origins", spv_from_strv(this->allowed_origins), NULL);
}
