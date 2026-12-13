/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Grounded paired and unpaired preference mining from canonical episodes.
 *
 * Pairing is intentionally stricter than recovery linkage: an automatically
 * approved pair must contain two observed completions for the exact same
 * model-visible decision context. Changed-context recoveries remain
 * independent outcome-labelled observations.
 */

#include <client/training/preference_dataset.h>

#include <fcntl.h>
#include <math.h>
#include <string.h>
#include <sys/file.h>

#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/training/training_store.h>

SP_EXC_DEFINE(PreferenceDatasetError, RuntimeError);

/**
 * @brief Gives the stored text of an outcome label.
 *
 * @param value  The label.
 * @return Its text.
 */

const char *outcome_label_str(enum outcome_label value)
{
	switch (value) {
	case OUTCOME_LABEL_DESIRABLE:
		return "DESIRABLE";
	case OUTCOME_LABEL_UNDESIRABLE:
		return "UNDESIRABLE";
	case OUTCOME_LABEL_UNKNOWN:
		return "UNKNOWN";
	}

	return "UNKNOWN";
}

/**
 * @brief Gives the stored text of an evidence strength.
 *
 * @param value  The strength.
 * @return Its text.
 */

const char *evidence_strength_str(enum evidence_strength value)
{
	switch (value) {
	case EVIDENCE_STRENGTH_STRONG:
		return "STRONG";
	case EVIDENCE_STRENGTH_MODERATE:
		return "MODERATE";
	case EVIDENCE_STRENGTH_WEAK:
		return "WEAK";
	}

	return "WEAK";
}

/**
 * @brief Gives the text of a preference profile, as the command line names it.
 *
 * @param value  The profile.
 * @return Its text.
 */

const char *preference_profile_str(enum preference_profile value)
{
	switch (value) {
	case PREFERENCE_PROFILE_PAIRED_DPO:
		return "paired_dpo";
	case PREFERENCE_PROFILE_UNPAIRED_OUTCOME:
		return "unpaired_outcome";
	}

	return "paired_dpo";
}

/**
 * @brief Reads a preference profile from its text.
 *
 * @param text   The text.
 * @param value  Receives the profile.
 * @return False when the text names no profile.
 */

bool preference_profile_parse(const char *text, enum preference_profile *value)
{
	if (sp_streq(text, "paired_dpo")) {
		*value = PREFERENCE_PROFILE_PAIRED_DPO;

		return true;
	}

	if (sp_streq(text, "unpaired_outcome")) {
		*value = PREFERENCE_PROFILE_UNPAIRED_OUTCOME;

		return true;
	}

	return false;
}

/**
 * @brief Gives the stored text of a comparison status.
 *
 * @param value  The status.
 * @return Its text.
 */

const char *comparison_status_str(enum comparison_status value)
{
	switch (value) {
	case COMPARISON_STATUS_EXACT_CONTEXT:
		return "EXACT_CONTEXT";
	case COMPARISON_STATUS_NOT_PAIRABLE_CONTEXT_CHANGED:
		return "NOT_PAIRABLE_CONTEXT_CHANGED";
	case COMPARISON_STATUS_NOT_COMPARABLE:
		return "NOT_COMPARABLE";
	case COMPARISON_STATUS_CONFLICT:
		return "CONFLICT";
	}

	return "NOT_COMPARABLE";
}

/**
 * @brief Allocates a preference configuration with the default field values.
 *
 * Call preference_configuration_validate() after changing a field.
 *
 * @return The configuration.
 */

struct preference_configuration *preference_configuration_new(void)
{
	struct preference_configuration *self = SP_NEW(struct preference_configuration);

	self->profile = preference_profile_str(PREFERENCE_PROFILE_PAIRED_DPO);
	self->split = split_configuration_new();
	self->allow_external_web = false;
	self->max_approximate_tokens = 32768;
	self->project_filters = sp_strv_new();
	self->split_filters = sp_strv_new();
	self->superseded_memory_ids = sp_strv_new();

	return self;
}

/**
 * @brief Checks a preference configuration.
 *
 * @param self  The configuration.
 * @return 0; -1 with a pending error.
 * @exception ValueError when the profile is unknown, max_approximate_tokens
 *            is not positive or a split filter names no split.
 */

int preference_configuration_validate(const struct preference_configuration *self)
{
	enum preference_profile profile;
	size_t i;

	if (!preference_profile_parse(self->profile, &profile))
		return SP_RAISE_INT(&ValueError, "unsupported preference profile: %s",
				    self->profile ? self->profile : "None");

	if (self->max_approximate_tokens <= 0)
		return SP_RAISE_INT(&ValueError, "max approximate tokens must be positive");

	for (i = 0; self->split_filters && i < self->split_filters->len; i++) {
		const char *item = self->split_filters->items[i];

		if (!sp_streq(item, "train") && !sp_streq(item, "validation") &&
		    !sp_streq(item, "test"))
			return SP_RAISE_INT(&ValueError, "invalid split filter");
	}

	return 0;
}

/**
 * @brief Identifies the decision the model faced, and nothing else.
 *
 * Two completions are only comparable if the model saw exactly the same
 * thing before producing them: prompt, tools, role and purpose. Anything
 * from outside the model boundary would make a pair claim more than the
 * evidence supports.
 *
 * @param prompt   List of OpenAI-form messages the model was sent.
 * @param tools    List of OpenAI-form tool definitions it was offered.
 * @param role     Agent role.
 * @param purpose  Purpose of the call.
 * @return "context_" followed by 64 hex digits.
 */

char *decision_context_fingerprint_compute(const sp_val *prompt, const sp_val *tools,
					   const char *role, const char *purpose)
{
	sp_val *value = spv_dict_of("version", spv_int(DECISION_CONTEXT_FINGERPRINT_VERSION),
				    "prompt", (sp_val *)prompt,
				    "tools", (sp_val *)tools,
				    "role", spv_str(role),
				    "purpose", spv_str(purpose),
				    NULL);

	return sp_cat("context_", sft_dataset_hash(value), NULL);
}

/**
 * @brief Gives an optional text as a value.
 *
 * @param s  The text; NULL for None.
 * @return The value.
 */

static sp_val *str_or_none(const char *s)
{
	return s ? spv_str(s) : NULL;
}

/**
 * @brief Allocates an empty pair.
 *
 * @return The pair: empty lists and dicts, NULL texts, zero counts.
 */

struct preference_candidate *preference_candidate_new(void)
{
	struct preference_candidate *self = SP_NEW(struct preference_candidate);

	self->schema_version = PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION;
	self->prompt = spv_list();
	self->chosen = spv_list();
	self->rejected = spv_list();
	self->tools = spv_list();
	self->chosen_outcome_evidence = spv_dict();
	self->rejected_outcome_evidence = spv_dict();
	self->comparison_basis = sp_strv_new();
	self->review_flags = sp_strv_new();
	self->provenance = sp_strv_new();
	self->memory_provenance_ids = sp_strv_new();
	self->redaction_metadata = spv_dict();
	self->source_checksums = spv_dict();
	self->harness_commits = sp_strv_new();

	return self;
}

/**
 * @brief Gives a pair as a dict, the form that is stored.
 *
 * @param self  The pair.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *preference_candidate_to_val(const struct preference_candidate *self)
{
	return spv_dict_of(
		"preference_id", spv_str(self->preference_id),
		"schema_version", spv_int(self->schema_version),
		"decision_context_hash", spv_str(self->decision_context_hash),
		"split_group_id", spv_str(self->split_group_id),
		"chosen_episode_id", spv_str(self->chosen_episode_id),
		"chosen_turn_id", spv_str(self->chosen_turn_id),
		"rejected_episode_id", spv_str(self->rejected_episode_id),
		"rejected_turn_id", spv_str(self->rejected_turn_id),
		"prompt", spv_deepcopy(self->prompt),
		"chosen", spv_deepcopy(self->chosen),
		"rejected", spv_deepcopy(self->rejected),
		"tool_view_hash", spv_str(self->tool_view_hash),
		"tools", spv_deepcopy(self->tools),
		"chosen_outcome_evidence", spv_deepcopy(self->chosen_outcome_evidence),
		"rejected_outcome_evidence", spv_deepcopy(self->rejected_outcome_evidence),
		"comparison_basis", spv_from_strv(self->comparison_basis),
		"evidence_strength", spv_str(self->evidence_strength),
		"comparison_status", spv_str(self->comparison_status),
		"review_status", spv_str(self->review_status),
		"review_flags", spv_from_strv(self->review_flags),
		"provenance", spv_from_strv(self->provenance),
		"memory_provenance_ids", spv_from_strv(self->memory_provenance_ids),
		"redaction_metadata", spv_deepcopy(self->redaction_metadata),
		"source_checksums", spv_deepcopy(self->source_checksums),
		"harness_commits", spv_from_strv(self->harness_commits),
		"character_count", spv_int(self->character_count),
		"token_count", spv_int(self->token_count),
		"token_count_kind", spv_str(self->token_count_kind),
		"length_status", spv_str(self->length_status),
		"fingerprint", spv_str(self->fingerprint),
		"split", spv_str(self->split),
		NULL);
}

/**
 * @brief Gives the record a trainer reads for a pair.
 *
 * @param self  The pair.
 * @return {"prompt", "chosen", "rejected"} with "tools" added when there are some.
 */

sp_val *preference_candidate_trainer_record(const struct preference_candidate *self)
{
	sp_val *value = spv_dict_of("prompt", spv_deepcopy(self->prompt),
				    "chosen", spv_deepcopy(self->chosen),
				    "rejected", spv_deepcopy(self->rejected),
				    NULL);

	if (spv_len(self->tools))
		spv_set(value, "tools", spv_deepcopy(self->tools));

	return value;
}

/**
 * @brief Allocates an empty outcome sample.
 *
 * @return The sample: empty lists and dicts, NULL texts, zero counts.
 */

struct outcome_preference_sample *outcome_preference_sample_new(void)
{
	struct outcome_preference_sample *self = SP_NEW(struct outcome_preference_sample);

	self->schema_version = PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION;
	self->prompt = spv_list();
	self->completion = spv_list();
	self->grounded_label_basis = sp_strv_new();
	self->tools = spv_list();
	self->action_ids = sp_strv_new();
	self->tool_outcomes = spv_list();
	self->recovery_turn_ids = sp_strv_new();
	self->provenance = sp_strv_new();
	self->memory_provenance_ids = sp_strv_new();
	self->review_flags = sp_strv_new();
	self->redaction_metadata = spv_dict();

	return self;
}

/**
 * @brief Gives an outcome sample as a dict, the form that is stored.
 *
 * @param self  The sample.
 * @return A fresh, deep dict with one key per field.
 */

sp_val *outcome_preference_sample_to_val(const struct outcome_preference_sample *self)
{
	return spv_dict_of(
		"sample_id", spv_str(self->sample_id),
		"schema_version", spv_int(self->schema_version),
		"source_episode_id", spv_str(self->source_episode_id),
		"source_turn_id", spv_str(self->source_turn_id),
		"decision_context_hash", spv_str(self->decision_context_hash),
		"prompt", spv_deepcopy(self->prompt),
		"completion", spv_deepcopy(self->completion),
		"desirable", spv_bool(self->desirable),
		"grounded_label_basis", spv_from_strv(self->grounded_label_basis),
		"evidence_strength", spv_str(self->evidence_strength),
		"tool_view_hash", spv_str(self->tool_view_hash),
		"tools", spv_deepcopy(self->tools),
		"action_ids", spv_from_strv(self->action_ids),
		"tool_outcomes", spv_deepcopy(self->tool_outcomes),
		"recovery_turn_ids", spv_from_strv(self->recovery_turn_ids),
		"provenance", spv_from_strv(self->provenance),
		"memory_provenance_ids", spv_from_strv(self->memory_provenance_ids),
		"review_status", spv_str(self->review_status),
		"review_flags", spv_from_strv(self->review_flags),
		"redaction_metadata", spv_deepcopy(self->redaction_metadata),
		"source_checksum", spv_str(self->source_checksum),
		"harness_commit", str_or_none(self->harness_commit),
		"split_group_id", spv_str(self->split_group_id),
		"character_count", spv_int(self->character_count),
		"token_count", spv_int(self->token_count),
		"token_count_kind", spv_str(self->token_count_kind),
		"length_status", spv_str(self->length_status),
		"fingerprint", spv_str(self->fingerprint),
		"split", spv_str(self->split),
		NULL);
}

/**
 * @brief Gives the record a trainer reads for an outcome sample.
 *
 * @param self  The sample.
 * @return {"prompt", "completion", "label"} with "tools" added when there are some.
 */

sp_val *outcome_preference_sample_trainer_record(const struct outcome_preference_sample *self)
{
	sp_val *value = spv_dict_of("prompt", spv_deepcopy(self->prompt),
				    "completion", spv_deepcopy(self->completion),
				    "label", spv_bool(self->desirable),
				    NULL);

	if (spv_len(self->tools))
		spv_set(value, "tools", spv_deepcopy(self->tools));

	return value;
}

/**
 * @brief Allocates an empty observation.
 *
 * @return The observation: empty lists and dicts, NULL texts, zero counts.
 */

struct turn_observation *turn_observation_new(void)
{
	struct turn_observation *self = SP_NEW(struct turn_observation);

	self->prompt = spv_list();
	self->completion = spv_dict();
	self->tools = spv_list();
	self->label_basis = sp_strv_new();
	self->review_flags = sp_strv_new();
	self->action_ids = sp_strv_new();
	self->tool_outcomes = spv_list();
	self->recovery_turn_ids = sp_strv_new();
	self->provenance = sp_strv_new();
	self->memory_ids = sp_strv_new();
	self->redaction = spv_dict();

	return self;
}

/**
 * @brief Copies an observation, as dataclass replacement does.
 *
 * @param item  The observation.
 * @return A shallow copy whose fields can be reassigned.
 */

static struct turn_observation *observation_copy(const struct turn_observation *item)
{
	struct turn_observation *copy = SP_NEW(struct turn_observation);

	*copy = *item;

	return copy;
}

/**
 * @brief Allocates an empty build result.
 *
 * @return The result: empty lists and dicts.
 */

struct preference_build_result *preference_build_result_new(void)
{
	struct preference_build_result *self = SP_NEW(struct preference_build_result);

	self->paired = sp_vec_new();
	self->unpaired = sp_vec_new();
	self->all_paired = sp_vec_new();
	self->all_unpaired = sp_vec_new();
	self->observations = sp_vec_new();
	self->report = spv_dict();
	self->source_checksums = spv_dict();
	self->tool_schemas = spv_dict();

	return self;
}

/**
 * @brief Creates a labelling policy.
 *
 * @param verdicts  The operator's verdicts, episode id -> const char * "good"
 *                  or "bad", as the training store gives them; NULL for
 *                  none. The map is copied.
 * @return The policy.
 */

struct outcome_label_policy *outcome_label_policy_new(const struct sp_map *verdicts)
{
	struct outcome_label_policy *self = SP_NEW(struct outcome_label_policy);

	self->version = OUTCOME_LABEL_POLICY_VERSION;

	/* The operator's good and bad verdicts, by episode. */

	self->verdicts = verdicts ? sp_map_copy(verdicts) : sp_map_new();

	return self;
}

/**
 * @brief Gives the turn labels that make a turn undesirable.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *outcome_label_policy_negative_labels(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("failed_tool_action", "repeated_action", "stalled",
				"invalid_model_turn", "failed_model_call", "policy_failure",
				"security_failure", "stale_verification", "budget_exhausted",
				"ungrounded_completion_claim", "cancelled", "cancelled_action", NULL);

	return set;
}

/**
 * @brief Gives the turn labels that show a turn made progress.
 *
 * @return The set; it must not be modified.
 */

const struct sp_set *outcome_label_policy_progress_labels(void)
{
	static struct sp_set *set;

	if (!set)
		set = sp_set_of("new_discovery", "useful_read", "useful_search",
				"meaningful_progress", "plan_progress", "recovery_after_failure",
				NULL);

	return set;
}

/**
 * @brief Sets the basis and strength of a label and returns the label.
 *
 * @param label     The label.
 * @param basis     Receives the basis.
 * @param value     The basis.
 * @param strength  Receives the strength.
 * @param level     The strength.
 * @return label.
 */

static enum outcome_label give(enum outcome_label label, struct sp_strv **basis,
			       struct sp_strv *value, enum evidence_strength *strength,
			       enum evidence_strength level)
{
	*basis = value;
	*strength = level;

	return label;
}

/**
 * @brief Labels one turn from observed outcomes, or refuses to.
 *
 * Unknown is the honest default and is used freely: a turn is only called
 * desirable or undesirable when something actually observed says so. The
 * basis is always given, so a label can be audited afterwards.
 *
 * @param self      The policy.
 * @param episode   The episode the turn belongs to.
 * @param turn      The turn; it is the episode's answer only when it is the
 *                  very object that ends episode->turns.
 * @param basis     Receives what the label rests on.
 * @param strength  Receives how strong that evidence is.
 * @return The label.
 */

enum outcome_label outcome_label_policy_label(const struct outcome_label_policy *self,
					      const struct training_episode *episode,
					      const struct training_turn *turn,
					      struct sp_strv **basis,
					      enum evidence_strength *strength)
{
	struct sp_set *labels = sp_set_from_strv(turn->labels);
	struct sp_strv *negative = sp_strv_new();
	struct sp_set *progress = sp_set_new();
	const char *role = sp_lower(turn->role ? turn->role : "");
	const char *verdict;
	int64_t successes = 0;
	int64_t failures = 0;
	bool policy_failure = false;
	bool positive_episode;
	size_t calls = turn->tool_calls->len;
	size_t i;

	/*
	 * A delegated turn's outcome belongs to its own child task, not to the
	 * decision the main agent was making.
	 */

	if (!turn->primary_candidate || sp_streq(role, "explorer") || sp_streq(role, "reviewer"))
		return give(OUTCOME_LABEL_UNKNOWN, basis, sp_strv_of("auxiliary_turn", NULL),
			    strength, EVIDENCE_STRENGTH_WEAK);

	/*
	 * The operator's verdict on the answer outranks every automatic label:
	 * it is the one judgement made by someone who read it.
	 */

	verdict = static_cast<const char*>(sp_map_get(self->verdicts, episode->episode_id));

	if (verdict && verdict[0] && !calls && episode->turns->len &&
	    episode->turns->items[episode->turns->len - 1] == turn) {
		if (sp_streq(verdict, "bad"))
			return give(OUTCOME_LABEL_UNDESIRABLE, basis,
				    sp_strv_of("operator_rejected", NULL), strength,
				    EVIDENCE_STRENGTH_STRONG);

		return give(OUTCOME_LABEL_DESIRABLE, basis, sp_strv_of("operator_approved", NULL),
			    strength, EVIDENCE_STRENGTH_STRONG);
	}

	for (i = 0; i < calls; i++) {
		const char *status = ((const struct training_tool_call *)
				      turn->tool_calls->items[i])->status;

		if (sp_streq(status, "ok") || sp_streq(status, "success"))
			successes++;
		else if (status)
			failures++;

		if (sp_streq(status, "denied") || sp_streq(status, "invalid_arguments") ||
		    sp_streq(status, "unknown_tool"))
			policy_failure = true;
	}

	/*
	 * Some worked and some did not, so the turn as a whole cannot be
	 * attributed either way.
	 */

	if (calls && successes && failures)
		return give(OUTCOME_LABEL_UNKNOWN, basis, sp_strv_of("mixed_multi_tool_outcome", NULL),
			    strength, EVIDENCE_STRENGTH_WEAK);

	for (i = 0; i < turn->labels->len; i++) {
		const char *label = turn->labels->items[i];

		if (sp_set_has(outcome_label_policy_negative_labels(), label) &&
		    !sp_strv_contains(negative, label))
			sp_strv_push(negative, label);
	}

	negative = sp_strv_sorted(negative);

	if (failures || negative->len) {
		struct sp_strv *found = sp_strv_copy(negative);

		if (failures)
			sp_strv_push(found, "grounded_tool_failure");

		if (policy_failure)
			sp_strv_push(found, "policy_or_argument_failure");

		return give(OUTCOME_LABEL_UNDESIRABLE, basis, sp_strv_unique(found), strength,
			    EVIDENCE_STRENGTH_STRONG);
	}

	if (turn->error && turn->error[0])
		return give(OUTCOME_LABEL_UNDESIRABLE, basis, sp_strv_of("malformed_model_turn", NULL),
			    strength, EVIDENCE_STRENGTH_STRONG);

	positive_episode = sp_streq(spv_as_str(spv_get(episode->training_metadata, "eligibility")),
				    training_eligibility_str(
					    TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE));

	/*
	 * A change is only desirable once the episode that contains it was
	 * verified and finalized; on its own, editing a file proves nothing.
	 */

	if (sp_set_has(labels, "grounded_mutation")) {
		if (positive_episode &&
		    sp_streq(spv_as_str(spv_get(episode->outcome, "verification_status")),
			     "verified") &&
		    sp_streq(spv_as_str(spv_get(episode->outcome, "checkpoint_status")),
			     "finalized"))
			return give(OUTCOME_LABEL_DESIRABLE, basis,
				    sp_strv_of("verified_grounded_mutation", NULL), strength,
				    EVIDENCE_STRENGTH_STRONG);

		return give(OUTCOME_LABEL_UNKNOWN, basis,
			    sp_strv_of("mutation_contribution_unclear", NULL), strength,
			    EVIDENCE_STRENGTH_WEAK);
	}

	/*
	 * A verification counts only if it covered the code as it then stood:
	 * a check of an older generation says nothing about this turn.
	 */

	if (sp_set_has(labels, "verification_action") ||
	    sp_set_has(labels, "meaningful_verification")) {
		bool current = !turn->verification_generation ||
			       spv_eq(turn->verification_generation,
				      spv_int(turn->mutation_generation_after));

		if (successes && current)
			return give(OUTCOME_LABEL_DESIRABLE, basis,
				    sp_strv_of("successful_current_verification", NULL), strength,
				    EVIDENCE_STRENGTH_STRONG);

		return give(OUTCOME_LABEL_UNKNOWN, basis,
			    sp_strv_of("verification_outcome_unclear", NULL), strength,
			    EVIDENCE_STRENGTH_WEAK);
	}

	for (i = 0; i < turn->labels->len; i++) {
		const char *label = turn->labels->items[i];

		if (strcmp(label, "recovery_after_failure") != 0 &&
		    sp_set_has(outcome_label_policy_progress_labels(), label))
			sp_set_add(progress, label);
	}

	if (sp_set_len(progress) && (!calls || successes == (int64_t)calls)) {
		if (sp_set_has(labels, "recovery_after_failure"))
			sp_set_add(progress, "recovery_after_failure");

		return give(OUTCOME_LABEL_DESIRABLE, basis, sp_set_sorted(progress), strength,
			    EVIDENCE_STRENGTH_STRONG);
	}

	/*
	 * Recovering from a failure is not itself progress: what matters is
	 * whether the recovery accomplished anything, which nothing here shows.
	 */

	if (sp_set_has(labels, "recovery_after_failure"))
		return give(OUTCOME_LABEL_UNKNOWN, basis, sp_strv_of("recovery_progress_unclear", NULL),
			    strength, EVIDENCE_STRENGTH_WEAK);

	if (sp_set_has(labels, "final_success") && positive_episode &&
	    sp_streq(spv_as_str(spv_get(episode->outcome, "terminal_task_status")), "completed"))
		return give(OUTCOME_LABEL_DESIRABLE, basis,
			    sp_strv_of("eligible_successful_final_response", NULL), strength,
			    EVIDENCE_STRENGTH_STRONG);

	return give(OUTCOME_LABEL_UNKNOWN, basis,
		    sp_strv_of("insufficient_attributable_outcome", NULL), strength,
		    EVIDENCE_STRENGTH_WEAK);
}

/**
 * @brief Names the index of a training store, without touching the disk.
 *
 * @param root  Root of the training store.
 * @return The index.
 */

struct decision_context_index *decision_context_index_new(const char *root)
{
	struct decision_context_index *self = SP_NEW(struct decision_context_index);
	char *resolved = sp_path_resolve(root, false);

	if (!resolved) {
		sp_err_clear();
		resolved = sp_path_abspath(root);
	}

	self->root = resolved;
	self->directory = sp_path_div(self->root, "datasets", "preferences", "index", NULL);
	self->path = sp_path_div(self->directory, "decision-contexts.json", NULL);
	self->checksum_path = sp_path_div(self->directory, "decision-contexts.sha256", NULL);
	self->lock_path = sp_path_div(self->directory, ".index.lock", NULL);

	return self;
}

/**
 * @brief Gives an empty index document.
 *
 * @return {"schema_version": 1, "contexts": {}}.
 */

static sp_val *empty_index(void)
{
	return spv_dict_of("schema_version", spv_int(PREFERENCE_DATASET_CONTEXT_INDEX_SCHEMA_VERSION),
			   "contexts", spv_dict(), NULL);
}

/**
 * @brief Reads the index after verifying its checksum.
 *
 * Neither file present means the index was never built, and gives an empty
 * one; one present without the other is corruption.
 *
 * @param self  The index.
 * @return {"schema_version", "contexts"}; NULL with a pending error.
 * @exception PreferenceDatasetError when the index is unreadable, does not
 *            match its checksum or is of an unsupported schema.
 */

sp_val *decision_context_index_load(const struct decision_context_index *self)
{
	struct sp_bytes *content;
	char *expected;
	sp_val *value;

	/*
	 * Neither file present means the index has simply never been built.
	 * One present without the other is corruption, and is raised below.
	 */

	if (!sp_fs_exists(self->path) && !sp_fs_exists(self->checksum_path))
		return empty_index();

	content = sp_fs_read_bytes(self->path);
	expected = content ? sp_fs_read_text(self->checksum_path) : NULL;

	if (!content || !expected) {
		if (!sp_err_is(&OSError))
			return NULL;

		return static_cast<sp_val*>(sp_raise(&PreferenceDatasetError, "corrupt preference context index: %s",
				sp_err_msg()));
	}

	if (!sp_streq(sp_sha256_hex_bytes(content->data, content->len), sp_strip(expected)))
		return static_cast<sp_val*>(sp_raise(&PreferenceDatasetError, "preference context index checksum mismatch"));

	value = sp_json_loads((const char *)content->data);

	if (!value && sp_err()) {
		if (!sp_err_is(&JSONDecodeError))
			return NULL;

		return static_cast<sp_val*>(sp_raise(&PreferenceDatasetError, "corrupt preference context index: %s",
				sp_err_msg()));
	}

	if (!spv_is_dict(value) ||
	    !spv_eq(spv_get(value, "schema_version"),
		    spv_int(PREFERENCE_DATASET_CONTEXT_INDEX_SCHEMA_VERSION)) ||
	    !spv_is_dict(spv_get(value, "contexts")))
		return static_cast<sp_val*>(sp_raise(&PreferenceDatasetError, "unsupported preference context index"));

	return value;
}

/**
 * @brief Replaces a file through a private temporary file in its directory.
 *
 * @param path     The file.
 * @param content  The content.
 * @param len      Its length in bytes.
 * @param prefix   Start of the temporary file's name.
 * @return 0; -1 with a pending OSError.
 */

static int replace_file(const char *path, const char *content, size_t len, const char *prefix)
{
	char *temporary = NULL;
	struct sp_err_state *state;
	int fd = sp_fs_mkstemp(prefix, NULL, sp_path_parent(path), &temporary);
	int rc;

	if (fd < 0)
		return -1;

	rc = sp_fd_chmod(fd, 0600);

	if (rc == 0)
		rc = sp_fd_write_all(fd, content, len);

	if (rc == 0)
		rc = sp_fd_fsync(fd);

	if (rc < 0) {
		state = sp_err_fetch();
		sp_fd_close(fd);
		sp_err_restore(state);
	} else {
		rc = sp_fd_close(fd);
	}

	if (rc == 0)
		rc = sp_fs_replace(temporary, path);

	/* The temporary file never outlives a failed step. */

	if (sp_fs_lexists(temporary)) {
		state = rc < 0 ? sp_err_fetch() : NULL;

		if (sp_fs_unlink(temporary, true) < 0 && !state)
			return -1;

		if (state)
			sp_err_restore(state);
	}

	return rc;
}

/**
 * @brief Gives the text of a value as the str() constructor does.
 *
 * @param v  The value.
 * @return The string itself, or the text form of any other value.
 */

static const char *text_of(const sp_val *v)
{
	return spv_is_str(v) ? spv_as_str(v) : spv_to_str(v);
}

/**
 * @brief Orders index rows by episode then turn.
 *
 * @param a    First row, a dict.
 * @param b    Second row, a dict.
 * @param ctx  Unused.
 * @return The comparison of (episode_id, turn_id).
 */

static int by_row_key(const void *a, const void *b, void *ctx)
{
	int c = strcmp(text_of(spv_get(static_cast<const sp_val*>(a), "episode_id")), text_of(spv_get(static_cast<const sp_val*>(b), "episode_id")));

	if (c)
		return c;

	return strcmp(text_of(spv_get(static_cast<const sp_val*>(a), "turn_id")), text_of(spv_get(static_cast<const sp_val*>(b), "turn_id")));
}

/**
 * @brief Merges observations into the index document and writes it, lock held.
 *
 * Each observation replaces any earlier row for the same turn, so indexing
 * an episode again updates rather than duplicates it. The rows are then
 * sorted, which keeps the file byte-stable.
 *
 * @param self          The index.
 * @param observations  struct turn_observation *
 * @param rebuild       Starts from an empty index.
 * @return 0; -1 with a pending error.
 */

static int index_write(struct decision_context_index *self, const struct sp_vec *observations,
		       bool rebuild)
{
	sp_val *value = rebuild ? empty_index() : decision_context_index_load(self);
	sp_val *contexts;
	char *encoded;
	size_t i;

	if (!value)
		return -1;

	contexts = spv_get(value, "contexts");

	for (i = 0; i < observations->len; i++) {
		const struct turn_observation *observation = static_cast<const struct turn_observation*>(observations->items[i]);
		sp_val *rows = spv_setdefault(contexts, observation->context_hash, spv_list());
		sp_val *kept = spv_list();
		sp_val *row;

		SPV_LIST_FOREACH(rows, row) {
			if (!spv_eq(spv_get(row, "episode_id"), spv_str(observation->episode_id)) ||
			    !spv_eq(spv_get(row, "turn_id"), spv_str(observation->turn_id)))
				spv_append(kept, row);
		}

		spv_append(kept, spv_dict_of(
				   "episode_id", spv_str(observation->episode_id),
				   "turn_id", spv_str(observation->turn_id),
				   "completion_hash", spv_str(observation->completion_hash),
				   "label", spv_str(observation->label),
				   "source_checksum", spv_str(observation->source_checksum),
				   NULL));
		spv_sort(kept, by_row_key, NULL);
		spv_set(contexts, observation->context_hash, kept);
	}

	encoded = sp_cat(sft_dataset_canonical_bytes(value), "\n", NULL);

	if (replace_file(self->path, encoded, strlen(encoded), ".tmp-") < 0)
		return -1;

	encoded = sp_cat(sp_sha256_hex(encoded), "\n", NULL);

	return replace_file(self->checksum_path, encoded, strlen(encoded), ".tmp-");
}

/**
 * @brief Adds observations to the index, under its exclusive lock.
 *
 * Each observation replaces any earlier row for the same turn, and the rows
 * are kept sorted, so the file is byte-stable.
 *
 * @param self          The index.
 * @param observations  struct turn_observation *
 * @param rebuild       Starts from an empty index instead of the stored one.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when the stored index is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int decision_context_index_update(struct decision_context_index *self,
				  const struct sp_vec *observations, bool rebuild)
{
	struct sp_err_state *state;
	int lock;
	int rc;

	if (sp_fs_mkdir(self->directory, 0700, true, true) < 0)
		return -1;

	lock = sp_fd_open(self->lock_path, O_RDWR | O_CREAT, 0600);

	if (lock < 0)
		return -1;

	rc = sp_fd_flock(lock, LOCK_EX);

	if (rc == 0)
		rc = index_write(self, observations, rebuild);

	state = rc < 0 ? sp_err_fetch() : NULL;
	sp_fd_flock(lock, LOCK_UN);
	sp_fd_close(lock);

	if (state)
		sp_err_restore(state);
	else
		sp_err_clear();

	return rc;
}

/**
 * @brief Creates a builder over a training store.
 *
 * @param store             The store; open one first to build from a path.
 * @param configuration     NULL for the default configuration.
 * @param redaction_policy  NULL for the policy of the process environment.
 * @param outcome_policy    NULL for a policy over the store's operator verdicts.
 * @return The builder; NULL with a pending error.
 * @exception ValueError when the configuration is invalid.
 * @exception OSError when the store's verdict journal cannot be read.
 */

struct preference_dataset_builder *preference_dataset_builder_new(
	struct training_store *store, struct preference_configuration *configuration,
	struct training_redaction_policy *redaction_policy,
	struct outcome_label_policy *outcome_policy)
{
	struct preference_dataset_builder *self = SP_NEW(struct preference_dataset_builder);

	self->store = store;
	self->configuration = configuration ? configuration : preference_configuration_new();

	if (preference_configuration_validate(self->configuration) < 0)
		return NULL;

	if (split_configuration_validate(self->configuration->split) < 0)
		return NULL;

	self->redaction_policy = redaction_policy
					 ? redaction_policy
					 : training_redaction_policy_from_environment(NULL);

	if (outcome_policy) {
		self->outcome_policy = outcome_policy;
	} else {
		struct sp_map *verdicts = training_store_operator_verdicts(store);

		if (!verdicts)
			return NULL;

		self->outcome_policy = outcome_label_policy_new(verdicts);
	}

	self->index = decision_context_index_new(store->root);

	return self;
}

/**
 * @brief Reads the checksum sidecar of a stored episode.
 *
 * @param self        The builder.
 * @param episode_id  The episode.
 * @return The 64 hex digit checksum; NULL with a pending error.
 * @exception PreferenceDatasetError when the sidecar is missing or malformed.
 */

static const char *source_checksum(struct preference_dataset_builder *self,
				   const char *episode_id)
{
	char *path = sp_path_div(self->store->episodes, sp_cat(episode_id, ".sha256", NULL), NULL);
	char *value = sp_fs_read_text(path);

	if (!value) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return static_cast<const char*>(sp_raise(&PreferenceDatasetError, "missing source checksum: %s", episode_id));
	}

	value = sp_strip(value);

	if (!sp_re_fullmatch_p("[0-9a-f]{64}", 0, value))
		return static_cast<const char*>(sp_raise(&PreferenceDatasetError, "malformed source checksum: %s", episode_id));

	return value;
}

/**
 * @brief Says what kind of thing a turn produced; pairs across kinds need review.
 *
 * @param episode  The episode.
 * @param turn     The turn.
 * @return "verification_action", "tool_action", "final_response" or "assistant_text".
 */

static const char *completion_type(const struct training_episode *episode,
				   const struct training_turn *turn)
{
	const char *final;

	if (turn->tool_calls->len) {
		if (sp_strv_contains(turn->labels, "verification_action"))
			return "verification_action";

		return "tool_action";
	}

	final = spv_as_str(spv_get(episode->outcome, "final_response"));

	if (sp_strv_contains(turn->labels, "final_success") ||
	    (final && sp_streq(turn->assistant_output, final)))
		return "final_response";

	return "assistant_text";
}

/**
 * @brief Tells whether a turn's context holds tool calls or tool results.
 *
 * @param turn  The turn.
 * @return True when the turn called a tool or saw a tool block.
 */

static bool has_tool_context(const struct training_turn *turn)
{
	sp_val *message;

	if (turn->tool_calls->len)
		return true;

	SPV_LIST_FOREACH(turn->messages, message) {
		sp_val *block;

		SPV_LIST_FOREACH(spv_get(message, "content"), block) {
			const char *type = spv_as_str(spv_get(block, "type"));

			if (spv_is_dict(block) &&
			    (sp_streq(type, "tool_use") || sp_streq(type, "tool_result")))
				return true;
		}
	}

	return false;
}

/**
 * @brief Re-raises a malformed-structure error of the SFT helpers as a preference error.
 *
 * @return NULL, with PreferenceDatasetError pending when the pending error
 *         was an SFTDatasetError; the pending error is kept otherwise.
 */

static void *as_preference_error(void)
{
	if (sp_err_is(&SFTDatasetError))
		return sp_raise(&PreferenceDatasetError, "%s", sp_err_msg());

	return NULL;
}

/**
 * @brief Tells whether two lists of texts share an item.
 *
 * @param a  First list.
 * @param b  Second list.
 * @return True when some item of a is in b.
 */

static bool intersects(const struct sp_strv *a, const struct sp_strv *b)
{
	size_t i;

	for (i = 0; a && i < a->len; i++) {
		if (sp_strv_contains(b, a->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Turns one captured turn into a labelled, redacted observation.
 *
 * @param self      The builder.
 * @param episode   The episode.
 * @param turn      The turn.
 * @param checksum  Checksum of the source episode.
 * @return The observation; NULL with a pending error.
 * @exception PreferenceDatasetError when the tool view is missing or corrupt,
 *            or the turn's context or completion is malformed.
 */

static struct turn_observation *observe_turn(struct preference_dataset_builder *self,
					     const struct training_episode *episode,
					     const struct training_turn *turn,
					     const char *checksum)
{
	struct turn_observation *observation;
	struct sp_strv *basis = NULL;
	struct sp_strv *flags = sp_strv_new();
	enum evidence_strength strength = EVIDENCE_STRENGTH_WEAK;
	enum outcome_label label;
	enum review_status review = REVIEW_STATUS_AUTO_APPROVED;
	enum length_status length_status;
	sp_val *snapshot;
	sp_val *prompt;
	sp_val *completion;
	sp_val *tools;
	sp_val *sequence;
	sp_val *cleaned;
	sp_val *redaction = NULL;
	sp_val *payload;
	sp_val *harness;
	char *context_hash;
	char *split_group;
	bool allow_mismatch = false;
	bool completion_changed;
	int64_t characters;
	int64_t tokens;
	size_t i;

	/*
	 * The tool schemas are part of what the model saw, so they are verified
	 * against the hash the turn recorded before anything is built on them.
	 */

	snapshot = spv_get(episode->tool_views, turn->tool_view_hash);

	if (!spv_is_dict(snapshot) || !sp_streq(sft_dataset_hash(snapshot), turn->tool_view_hash))
		return static_cast<struct turn_observation*>(sp_raise(&PreferenceDatasetError, "missing or corrupt captured tool view"));

	prompt = sft_dataset_openai_context(turn);

	if (!prompt)
		return static_cast<struct turn_observation*>(as_preference_error());

	completion = sft_dataset_target_message(turn);
	tools = (turn->tools_enabled || has_tool_context(turn))
			? sft_dataset_openai_tools(snapshot) : spv_list();

	if (!tools)
		return static_cast<struct turn_observation*>(as_preference_error());

	for (i = 0; i < turn->tool_calls->len; i++) {
		const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[i]);

		if (sp_streq(call->status, "invalid_arguments"))
			allow_mismatch = true;
	}

	sequence = spv_copy(prompt);
	spv_append(sequence, completion);

	if (sft_dataset_validate_structure(sequence, tools, (int64_t)spv_len(prompt),
					   allow_mismatch) < 0)
		return static_cast<struct turn_observation*>(as_preference_error());

	context_hash = decision_context_fingerprint_compute(prompt, tools, turn->role,
							    turn->purpose);
	label = outcome_label_policy_label(self->outcome_policy, episode, turn, &basis, &strength);
	cleaned = training_redaction_policy_redact(
		self->redaction_policy,
		spv_dict_of("prompt", prompt, "completion", completion, "tools", tools, NULL),
		&redaction);

	/*
	 * Redacting the prompt is harmless; redacting the completion changes
	 * what would be trained on, so it is flagged for a human to look at.
	 */

	completion_changed = strcmp(sft_dataset_canonical_bytes(spv_get(cleaned, "completion")),
				    sft_dataset_canonical_bytes(completion)) != 0;
	prompt = spv_get(cleaned, "prompt");
	completion = spv_get(cleaned, "completion");
	tools = spv_get(cleaned, "tools");

	if (completion_changed) {
		sp_strv_push(flags, "completion_redacted");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	} else if (spv_as_int(spv_get(redaction, "redaction_count"), 0)) {
		sp_strv_push(flags, "prompt_redacted");
	}

	if (sp_strv_contains(turn->provenance,
			     training_provenance_str(TRAINING_PROVENANCE_EXTERNAL_WEB)) &&
	    !self->configuration->allow_external_web) {
		sp_strv_push(flags, "external_content");
		review = REVIEW_STATUS_REJECTED;
	}

	/* A rejection stays a rejection: the later checks only make it stricter. */

	if (intersects(turn->memory_provenance_ids, self->configuration->superseded_memory_ids)) {
		sp_strv_push(flags, "superseded_memory");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	payload = spv_dict_of("prompt", prompt, "completion", completion, "tools", tools, NULL);
	characters = (int64_t)sp_cplen(sft_dataset_canonical_bytes(payload));
	tokens = (int64_t)ceil((double)characters / 3.5);
	tokens = tokens > 1 ? tokens : 1;
	length_status = tokens > self->configuration->max_approximate_tokens
				? LENGTH_STATUS_OVERLONG : LENGTH_STATUS_EXPORTABLE;

	if (length_status == LENGTH_STATUS_OVERLONG) {
		sp_strv_push(flags, "overlong");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	split_group = training_splits_split_group_for_episode(episode);
	observation = turn_observation_new();
	observation->episode_id = episode->episode_id;
	observation->turn_id = turn->turn_id;
	observation->task_id = episode->task_id;
	observation->prompt = prompt;
	observation->completion = completion;
	observation->tools = tools;
	observation->context_hash = context_hash;
	observation->completion_hash = sft_dataset_hash(completion);
	observation->completion_type = completion_type(episode, turn);
	observation->label = outcome_label_str(label);
	observation->label_basis = basis;
	observation->evidence_strength = evidence_strength_str(strength);
	observation->review_status = review_status_str(review);
	observation->review_flags = flags;
	observation->tool_view_hash = turn->tool_view_hash;

	for (i = 0; i < turn->tool_calls->len; i++) {
		const struct training_tool_call *call = static_cast<const struct training_tool_call*>(turn->tool_calls->items[i]);

		if (call->action_id && call->action_id[0])
			sp_strv_push(observation->action_ids, call->action_id);

		spv_append(observation->tool_outcomes, spv_dict_of(
				   "tool_call_id", spv_str(call->tool_call_id),
				   "name", spv_str(call->name),
				   "action_id", str_or_none(call->action_id),
				   "status", str_or_none(call->status),
				   "result_reference", str_or_none(call->result_reference),
				   NULL));
	}

	observation->recovery_turn_ids = sp_strv_copy(turn->recovers_turn_ids);
	observation->provenance = sp_strv_copy(turn->provenance);
	observation->memory_ids = sp_strv_copy(turn->memory_provenance_ids);
	observation->redaction = spv_copy(redaction);
	spv_set(observation->redaction, "completion_changed", spv_bool(completion_changed));
	observation->source_checksum = checksum;
	harness = spv_get(episode->provenance, "harness_git_commit");
	observation->harness_commit = spv_truthy(harness) ? text_of(harness) : NULL;
	observation->split_group_id = split_group;
	observation->split = split_configuration_assign(self->configuration->split, split_group);
	observation->character_count = characters;
	observation->token_count = tokens;
	observation->length_status = length_status_str(length_status);

	return observation;
}

/**
 * @brief Adds to one count of a counter dict; the key exists afterwards even for 0.
 *
 * @param counter  Dict of key -> int.
 * @param key      The key.
 * @param n        How much to add.
 */

static void counter_add(sp_val *counter, const char *key, int64_t n)
{
	spv_set(counter, key, spv_int(spv_get_int(counter, key, 0) + n));
}

/**
 * @brief Copies a dict with its keys in code-point order.
 *
 * @param d  The dict.
 * @return The sorted copy.
 */

static sp_val *sorted_dict(const sp_val *d)
{
	struct sp_strv *keys = sp_strv_sorted(spv_keys(d));
	sp_val *out = spv_dict();
	size_t i;

	for (i = 0; i < keys->len; i++)
		spv_set(out, keys->items[i], spv_get(d, keys->items[i]));

	return out;
}

/**
 * @brief Orders manifest entries by episode identifier.
 *
 * @param a    First entry, a dict.
 * @param b    Second entry, a dict.
 * @param ctx  Unused.
 * @return The comparison of the str() of their "episode_id".
 */

static int by_episode_id(const void *a, const void *b, void *ctx)
{
	return strcmp(text_of(spv_get(static_cast<const sp_val*>(a), "episode_id")), text_of(spv_get(static_cast<const sp_val*>(b), "episode_id")));
}

/**
 * @brief Pairs the operator's corrected answer against the model's, over one context.
 *
 * The two answer the same conversation, so they are an exact-context pair:
 * the correction desirable, the answer it replaces undesirable, both on the
 * strongest evidence there is, since someone read them.
 *
 * @param self          The builder.
 * @param episode       The corrected episode.
 * @param correction    The corrected answer.
 * @param checksum      Checksum of the source episode.
 * @param observations  struct turn_observation *, updated.
 * @param first         Index of the episode's first observation.
 * @param exclusions    Dict of exclusion counts, updated.
 * @return 0; -1 with a pending error.
 */

static int add_correction(struct preference_dataset_builder *self,
			  const struct training_episode *episode, const char *correction,
			  const char *checksum, struct sp_vec *observations, size_t first,
			  sp_val *exclusions)
{
	struct training_turn *turn = training_data_answer_turn(episode);
	struct training_turn *replaced;
	struct turn_observation *corrected;
	struct turn_observation *previous;
	size_t index;

	for (index = first; turn && index < observations->len; index++) {
		const struct turn_observation *item = static_cast<const struct turn_observation*>(observations->items[index]);

		if (sp_streq(item->turn_id, turn->turn_id))
			break;
	}

	if (!turn || index >= observations->len) {
		counter_add(exclusions, "correction_without_answer", 1);

		return 0;
	}

	replaced = SP_NEW(struct training_turn);
	*replaced = *turn;
	replaced->turn_id = sp_cat(turn->turn_id, ":correction", NULL);
	replaced->assistant_output = correction;
	replaced->tool_calls = sp_vec_new();
	corrected = observe_turn(self, episode, replaced, checksum);

	if (!corrected) {
		if (!sp_err_is(&PreferenceDatasetError))
			return -1;

		sp_err_clear();
		counter_add(exclusions, "malformed_tool_structure", 1);

		return 0;
	}

	previous = observation_copy(static_cast<const struct turn_observation*>(observations->items[index]));
	previous->label = outcome_label_str(OUTCOME_LABEL_UNDESIRABLE);
	previous->label_basis = sp_strv_of("operator_corrected", NULL);
	previous->evidence_strength = evidence_strength_str(EVIDENCE_STRENGTH_STRONG);
	observations->items[index] = previous;
	corrected->label = outcome_label_str(OUTCOME_LABEL_DESIRABLE);
	corrected->label_basis = sp_strv_of("operator_correction", NULL);
	corrected->evidence_strength = evidence_strength_str(EVIDENCE_STRENGTH_STRONG);
	sp_vec_push(observations, corrected);

	return 0;
}

/**
 * @brief Observes every turn of the stored episodes, in episode order.
 *
 * @param self          The builder.
 * @param observations  Receives struct turn_observation *.
 * @param checksums     Receives the dict of episode id -> checksum.
 * @param schemas       Receives the dict of tool view hash -> snapshot.
 * @param exclusions    Receives the dict of exclusion counts.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when a source episode or its checksum is
 *            corrupt, or a tool view does not match its hash.
 */

static int load_observations(struct preference_dataset_builder *self,
			     struct sp_vec **observations, sp_val **checksums,
			     sp_val **schemas, sp_val **exclusions)
{
	struct sp_map *corrections = training_store_operator_corrections(self->store);
	struct sp_vec *metadata;
	size_t i;
	size_t j;

	*observations = sp_vec_new();
	*checksums = spv_dict();
	*schemas = spv_dict();
	*exclusions = spv_dict();

	if (!corrections)
		return -1;

	metadata = training_store_iterate_metadata(self->store, NULL);

	if (!metadata)
		return -1;

	metadata = sp_vec_copy(metadata);
	sp_vec_sort(metadata, by_episode_id, NULL);

	for (i = 0; i < metadata->len; i++) {
		const sp_val *item = static_cast<const sp_val*>(metadata->items[i]);
		const char *episode_id = spv_has(item, "episode_id")
						 ? text_of(spv_get(item, "episode_id")) : "";
		struct training_episode *episode;
		const char *checksum;
		const char *project;
		const char *view_hash;
		sp_val *project_value;
		sp_val *snapshot;
		size_t first;

		episode = training_store_load_episode(self->store, episode_id);

		if (!episode) {
			if (sp_err_is(&TrainingStoreError))
				return SP_RAISE_INT(&PreferenceDatasetError,
						    "corrupt source episode %s: %s", episode_id,
						    sp_err_msg());

			return -1;
		}

		checksum = source_checksum(self, episode_id);

		if (!checksum)
			return -1;

		if (!spv_eq(spv_str(checksum), spv_get(item, "checksum")))
			return SP_RAISE_INT(&PreferenceDatasetError,
					    "source manifest checksum mismatch: %s", episode_id);

		spv_set_str(*checksums, episode_id, checksum);
		project_value = spv_get(episode->provenance, "project");
		project = spv_truthy(project_value) ? text_of(project_value) : "unknown";

		if (self->configuration->project_filters->len &&
		    !sp_strv_contains(self->configuration->project_filters, project)) {
			counter_add(*exclusions, "project_filtered", (int64_t)episode->turns->len);
			continue;
		}

		SPV_DICT_FOREACH(episode->tool_views, view_hash, snapshot) {
			if (!sp_streq(sft_dataset_hash(snapshot), view_hash))
				return SP_RAISE_INT(&PreferenceDatasetError,
						    "captured tool-view hash mismatch");

			spv_setdefault(*schemas, view_hash, snapshot);
		}

		first = (*observations)->len;

		for (j = 0; j < episode->turns->len; j++) {
			struct turn_observation *observation =
				observe_turn(self, episode, static_cast<const struct training_turn*>(episode->turns->items[j]), checksum);

			if (!observation) {
				if (!sp_err_is(&PreferenceDatasetError))
					return -1;

				sp_err_clear();
				counter_add(*exclusions, "malformed_tool_structure", 1);
				continue;
			}

			if (self->configuration->split_filters->len &&
			    !sp_strv_contains(self->configuration->split_filters,
					      observation->split)) {
				counter_add(*exclusions, "split_filtered", 1);
				continue;
			}

			sp_vec_push(*observations, observation);
		}

		if (sp_map_has(corrections, episode_id) &&
		    add_correction(self, episode, static_cast<const char*>(sp_map_get(corrections, episode_id)), checksum,
				   *observations, first, *exclusions) < 0)
			return -1;
	}

	return 0;
}

/**
 * @brief Gives the key of an observation's (context, completion) couple.
 *
 * @param item  The observation.
 * @return The two hashes joined by a newline.
 */

static char *couple_key(const struct turn_observation *item)
{
	return sp_cat(item->context_hash, "\n", item->completion_hash, NULL);
}

/**
 * @brief Flags identical completions that were observed with opposite outcomes.
 *
 * The same answer to the same question cannot be both good and bad. When it
 * appears as both, the labelling is not trustworthy for either.
 *
 * @param observations  struct turn_observation *
 * @param conflicts     Receives how many (context, completion) couples conflict.
 * @return The observations, the conflicting ones replaced by flagged copies.
 */

static struct sp_vec *mark_completion_conflicts(const struct sp_vec *observations,
						int64_t *conflicts)
{
	struct sp_map *labels = sp_map_new();
	struct sp_set *conflicting = sp_set_new();
	struct sp_vec *result = sp_vec_new();
	const char *key;
	void *set;
	size_t i;

	for (i = 0; i < observations->len; i++) {
		const struct turn_observation *item = static_cast<const struct turn_observation*>(observations->items[i]);
		struct sp_set *found;

		if (sp_streq(item->label, outcome_label_str(OUTCOME_LABEL_UNKNOWN)))
			continue;

		found = static_cast<struct sp_set*>(sp_map_get(labels, couple_key(item)));

		if (!found) {
			found = sp_set_new();
			sp_map_set(labels, couple_key(item), found);
		}

		sp_set_add(found, item->label);
	}

	SP_MAP_FOREACH(labels, key, set) {
		if (sp_set_len(static_cast<const struct sp_set*>(set)) > 1)
			sp_set_add(conflicting, key);
	}

	for (i = 0; i < observations->len; i++) {
		struct turn_observation *item = static_cast<struct turn_observation*>(observations->items[i]);

		if (sp_set_has(conflicting, couple_key(item))) {
			struct turn_observation *copy = observation_copy(item);
			struct sp_strv *flags = sp_strv_copy(item->review_flags);

			sp_strv_push(flags, "contradictory_outcome");
			copy->review_status = review_status_str(REVIEW_STATUS_NEEDS_REVIEW);
			copy->review_flags = sp_strv_unique(flags);
			sp_vec_push(result, copy);
		} else {
			sp_vec_push(result, item);
		}
	}

	*conflicts = (int64_t)sp_set_len(conflicting);

	return result;
}

/**
 * @brief Builds the outcome sample of a labelled observation.
 *
 * @param observation  The observation; its label is not UNKNOWN.
 * @return The sample.
 */

static struct outcome_preference_sample *make_unpaired(const struct turn_observation *observation)
{
	struct outcome_preference_sample *sample = outcome_preference_sample_new();
	bool desirable = sp_streq(observation->label, outcome_label_str(OUTCOME_LABEL_DESIRABLE));
	sp_val *logical = spv_dict_of("context", spv_str(observation->context_hash),
				      "completion", observation->completion,
				      "label", spv_bool(desirable),
				      "tools", observation->tools,
				      "source_episode", spv_str(observation->episode_id),
				      "source_turn", spv_str(observation->turn_id),
				      NULL);
	char *fingerprint = sft_dataset_hash(logical);

	sample->sample_id = sp_cat("outcome_", sp_slice(fingerprint, 0, 32), NULL);
	sample->schema_version = PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION;
	sample->source_episode_id = observation->episode_id;
	sample->source_turn_id = observation->turn_id;
	sample->decision_context_hash = observation->context_hash;
	sample->prompt = observation->prompt;
	sample->completion = spv_list_of(1, observation->completion);
	sample->desirable = desirable;
	sample->grounded_label_basis = observation->label_basis;
	sample->evidence_strength = observation->evidence_strength;
	sample->tool_view_hash = observation->tool_view_hash;
	sample->tools = observation->tools;
	sample->action_ids = observation->action_ids;
	sample->tool_outcomes = observation->tool_outcomes;
	sample->recovery_turn_ids = observation->recovery_turn_ids;
	sample->provenance = observation->provenance;
	sample->memory_provenance_ids = observation->memory_ids;
	sample->review_status = observation->review_status;
	sample->review_flags = observation->review_flags;
	sample->redaction_metadata = observation->redaction;
	sample->source_checksum = observation->source_checksum;
	sample->harness_commit = observation->harness_commit;
	sample->split_group_id = observation->split_group_id;
	sample->character_count = observation->character_count;
	sample->token_count = observation->token_count;
	sample->token_count_kind = "approximate";
	sample->length_status = observation->length_status;
	sample->fingerprint = fingerprint;
	sample->split = observation->split;

	return sample;
}

/**
 * @brief Gives the sorted union of two lists of texts.
 *
 * @param a  First list.
 * @param b  Second list.
 * @return The distinct texts of both, sorted.
 */

static struct sp_strv *sorted_union(const struct sp_strv *a, const struct sp_strv *b)
{
	struct sp_set *set = sp_set_from_strv(a);

	sp_set_update(set, sp_set_from_strv(b));

	return sp_set_sorted(set);
}

/**
 * @brief Builds one pair, downgrading it for every doubt it carries.
 *
 * The flags accumulate; the review status only ever gets stricter, never
 * relaxed by a later check.
 *
 * @param self      The builder.
 * @param chosen    The desirable observation.
 * @param rejected  The undesirable observation.
 * @return The pair.
 */

static struct preference_candidate *make_pair(struct preference_dataset_builder *self,
					      const struct turn_observation *chosen,
					      const struct turn_observation *rejected)
{
	struct preference_candidate *pair = preference_candidate_new();
	struct sp_strv *flags = sp_strv_new();
	struct sp_set *commits = sp_set_new();
	enum review_status review = REVIEW_STATUS_AUTO_APPROVED;
	enum comparison_status comparison = COMPARISON_STATUS_EXACT_CONTEXT;
	enum evidence_strength strength;
	enum length_status length_status;
	const char *strong = evidence_strength_str(EVIDENCE_STRENGTH_STRONG);
	const char *approved = review_status_str(REVIEW_STATUS_AUTO_APPROVED);
	const char *overlong = length_status_str(LENGTH_STATUS_OVERLONG);
	sp_val *logical;
	char *fingerprint;
	int64_t chars;
	int64_t tokens;

	/*
	 * Two halves from different splits would put the same comparison on
	 * both sides of the train/test boundary.
	 */

	if (!sp_streq(chosen->split_group_id, rejected->split_group_id) ||
	    !sp_streq(chosen->split, rejected->split)) {
		sp_strv_push(flags, "source_split_group_mismatch");
		review = REVIEW_STATUS_REJECTED;
		comparison = COMPARISON_STATUS_NOT_COMPARABLE;
	}

	if (!sp_streq(chosen->completion_type, rejected->completion_type)) {
		sp_strv_push(flags, "mixed_completion_types");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	if (!sp_streq(chosen->review_status, approved) ||
	    !sp_streq(rejected->review_status, approved)) {
		sp_strv_push(flags, "source_requires_review");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	/* A pair is only as strong as its weaker half. */

	strength = sp_streq(chosen->evidence_strength, strong) &&
				   sp_streq(rejected->evidence_strength, strong)
			   ? EVIDENCE_STRENGTH_STRONG : EVIDENCE_STRENGTH_MODERATE;

	if (strength != EVIDENCE_STRENGTH_STRONG) {
		sp_strv_push(flags, "non_strong_evidence");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	logical = spv_dict_of("context", spv_str(chosen->context_hash),
			      "chosen", chosen->completion,
			      "rejected", rejected->completion,
			      "tools", chosen->tools,
			      NULL);
	fingerprint = sft_dataset_hash(logical);
	chars = (int64_t)sp_cplen(sft_dataset_canonical_bytes(logical));
	tokens = (int64_t)ceil((double)chars / 3.5);
	tokens = tokens > 1 ? tokens : 1;
	length_status = (tokens > self->configuration->max_approximate_tokens ||
			 sp_streq(chosen->length_status, overlong) ||
			 sp_streq(rejected->length_status, overlong))
				? LENGTH_STATUS_OVERLONG : LENGTH_STATUS_EXPORTABLE;

	if (length_status == LENGTH_STATUS_OVERLONG) {
		sp_strv_push(flags, "overlong");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	if (chosen->harness_commit && chosen->harness_commit[0])
		sp_set_add(commits, chosen->harness_commit);

	if (rejected->harness_commit && rejected->harness_commit[0])
		sp_set_add(commits, rejected->harness_commit);

	pair->preference_id = sp_cat("preference_", sp_slice(fingerprint, 0, 32), NULL);
	pair->schema_version = PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION;
	pair->decision_context_hash = chosen->context_hash;
	pair->split_group_id = chosen->split_group_id;
	pair->chosen_episode_id = chosen->episode_id;
	pair->chosen_turn_id = chosen->turn_id;
	pair->rejected_episode_id = rejected->episode_id;
	pair->rejected_turn_id = rejected->turn_id;
	pair->prompt = chosen->prompt;
	pair->chosen = spv_list_of(1, chosen->completion);
	pair->rejected = spv_list_of(1, rejected->completion);
	pair->tool_view_hash = chosen->tool_view_hash;
	pair->tools = chosen->tools;
	pair->chosen_outcome_evidence = spv_dict_of(
		"label_basis", spv_from_strv(chosen->label_basis),
		"action_ids", spv_from_strv(chosen->action_ids),
		"tool_outcomes", chosen->tool_outcomes, NULL);
	pair->rejected_outcome_evidence = spv_dict_of(
		"label_basis", spv_from_strv(rejected->label_basis),
		"action_ids", spv_from_strv(rejected->action_ids),
		"tool_outcomes", rejected->tool_outcomes, NULL);
	pair->comparison_basis = sp_strv_of("same_exact_model_input",
					    "grounded_desirable_vs_undesirable", NULL);
	pair->evidence_strength = evidence_strength_str(strength);
	pair->comparison_status = comparison_status_str(comparison);
	pair->review_status = review_status_str(review);
	pair->review_flags = flags;
	pair->provenance = sorted_union(chosen->provenance, rejected->provenance);
	pair->memory_provenance_ids = sorted_union(chosen->memory_ids, rejected->memory_ids);
	pair->redaction_metadata = spv_dict_of("chosen", chosen->redaction,
					       "rejected", rejected->redaction, NULL);
	pair->source_checksums = spv_dict_of(chosen->episode_id, spv_str(chosen->source_checksum),
					     NULL);
	spv_set_str(pair->source_checksums, rejected->episode_id, rejected->source_checksum);
	pair->harness_commits = sp_set_sorted(commits);
	pair->character_count = chars;
	pair->token_count = tokens;
	pair->token_count_kind = "approximate";
	pair->length_status = length_status_str(length_status);
	pair->fingerprint = fingerprint;
	pair->split = chosen->split;

	return pair;
}

/**
 * @brief Orders raw pairs by identifier, then chosen and rejected episode.
 *
 * @param a    First pair.
 * @param b    Second pair.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int by_pair_key(const void *a, const void *b, void *ctx)
{
	const struct preference_candidate *x = static_cast<const struct preference_candidate*>(a);
	const struct preference_candidate *y = static_cast<const struct preference_candidate*>(b);
	int c = strcmp(x->preference_id, y->preference_id);

	if (c)
		return c;

	c = strcmp(x->chosen_episode_id, y->chosen_episode_id);

	return c ? c : strcmp(x->rejected_episode_id, y->rejected_episode_id);
}

/**
 * @brief Gives the key under which both orderings of a pair collide.
 *
 * @param pair  The pair.
 * @param out   Receives the "chosen\nrejected" hash couple of the pair.
 * @return The decision context with the two completion hashes in sorted order.
 */

static char *direction_key(const struct preference_candidate *pair, char **out)
{
	char *chosen_hash = sft_dataset_hash(spv_at(pair->chosen, 0));
	char *rejected_hash = sft_dataset_hash(spv_at(pair->rejected, 0));
	bool ordered = strcmp(chosen_hash, rejected_hash) <= 0;

	*out = sp_cat(chosen_hash, "\n", rejected_hash, NULL);

	return sp_cat(pair->decision_context_hash, "\n", ordered ? chosen_hash : rejected_hash,
		      "\n", ordered ? rejected_hash : chosen_hash, NULL);
}

/**
 * @brief Adds a split to the set kept for one key of a leakage map.
 *
 * @param map    Key -> struct sp_set * of splits.
 * @param key    The key.
 * @param split  The split.
 */

static void add_split(struct sp_map *map, const char *key, const char *split)
{
	struct sp_set *set = static_cast<struct sp_set*>(sp_map_get(map, key));

	if (!set) {
		set = sp_set_new();
		sp_map_set(map, key, set);
	}

	sp_set_add(set, split);
}

/**
 * @brief Tells whether any key of a leakage map has more than one split.
 *
 * @param map  Key -> struct sp_set * of splits.
 * @return True when some key spans splits.
 */

static bool leaks(const struct sp_map *map)
{
	const char *key;
	void *set;

	SP_MAP_FOREACH(map, key, set) {
		(void)key;

		if (sp_set_len(static_cast<const struct sp_set*>(set)) > 1)
			return true;
	}

	return false;
}

/**
 * @brief Refuses an export where a group or an episode spans more than one split.
 *
 * @param pairs     struct preference_candidate *
 * @param unpaired  struct outcome_preference_sample *
 * @return 0; -1 with a pending PreferenceDatasetError.
 */

static int check_leakage(const struct sp_vec *pairs, const struct sp_vec *unpaired)
{
	struct sp_map *groups = sp_map_new();
	struct sp_map *episodes = sp_map_new();
	size_t i;

	for (i = 0; i < pairs->len; i++) {
		const struct preference_candidate *item = static_cast<const struct preference_candidate*>(pairs->items[i]);

		add_split(groups, item->split_group_id, item->split);
		add_split(episodes, item->chosen_episode_id, item->split);
		add_split(episodes, item->rejected_episode_id, item->split);
	}

	for (i = 0; i < unpaired->len; i++) {
		const struct outcome_preference_sample *item = static_cast<const struct outcome_preference_sample*>(unpaired->items[i]);

		add_split(groups, item->split_group_id, item->split);
		add_split(episodes, item->source_episode_id, item->split);
	}

	if (leaks(groups))
		return SP_RAISE_INT(&PreferenceDatasetError, "training split-group leakage");

	if (leaks(episodes))
		return SP_RAISE_INT(&PreferenceDatasetError, "source episode leakage");

	return 0;
}

/**
 * @brief What a build counted, for the quality report.
 */

struct report_counts {
	int64_t exact_context_candidates;
	int64_t completion_conflicts;
	int64_t direction_conflicts;
	int64_t recoveries;
	int64_t recovery_not_pairable;
	int64_t unknown;
	int64_t grounded_relationships;
};

/**
 * @brief Builds the quality report of a build.
 *
 * @param observations       struct turn_observation *
 * @param pairs              struct preference_candidate *: every pair.
 * @param approved_pairs     struct preference_candidate *: the auto-approved ones.
 * @param unpaired           struct outcome_preference_sample *: every labelled one.
 * @param approved_unpaired  struct outcome_preference_sample *: the auto-approved ones.
 * @param exclusions         Dict of exclusion counts.
 * @param counts             The other counts.
 * @return The report dict.
 */

static sp_val *build_report(const struct sp_vec *observations, const struct sp_vec *pairs,
			    const struct sp_vec *approved_pairs, const struct sp_vec *unpaired,
			    const struct sp_vec *approved_unpaired, const sp_val *exclusions,
			    const struct report_counts *counts)
{
	sp_val *labels = spv_dict();
	sp_val *pair_review = spv_dict();
	sp_val *unpaired_labels = spv_dict();
	sp_val *paired_splits = spv_dict();
	sp_val *unpaired_splits = spv_dict();
	struct sp_map *contexts = sp_map_new();
	struct sp_map *groups = sp_map_new();
	const char *key;
	void *value;
	int64_t collisions = 0;
	int64_t potentially_pairable = 0;
	double pairability;
	size_t i;

	for (i = 0; i < observations->len; i++) {
		const struct turn_observation *item = static_cast<const struct turn_observation*>(observations->items[i]);
		struct sp_set *hashes = static_cast<struct sp_set*>(sp_map_get(contexts, item->context_hash));
		struct sp_vec *group = static_cast<struct sp_vec*>(sp_map_get(groups, item->context_hash));

		counter_add(labels, item->label, 1);

		if (!hashes) {
			hashes = sp_set_new();
			sp_map_set(contexts, item->context_hash, hashes);
			group = sp_vec_new();
			sp_map_set(groups, item->context_hash, group);
		}

		sp_set_add(hashes, item->completion_hash);
		sp_vec_push(group, (void *)item);
	}

	for (i = 0; i < pairs->len; i++)
		counter_add(pair_review,
			    ((const struct preference_candidate *)pairs->items[i])->review_status, 1);

	for (i = 0; i < approved_unpaired->len; i++) {
		const struct outcome_preference_sample *item = static_cast<const struct outcome_preference_sample*>(approved_unpaired->items[i]);

		counter_add(unpaired_labels, item->desirable ? "positive" : "negative", 1);
		counter_add(unpaired_splits, item->split, 1);
	}

	for (i = 0; i < approved_pairs->len; i++)
		counter_add(paired_splits,
			    ((const struct preference_candidate *)approved_pairs->items[i])->split, 1);

	SP_MAP_FOREACH(contexts, key, value) {
		(void)key;

		if (sp_set_len(static_cast<const struct sp_set*>(value)) > 1)
			collisions++;
	}

	SP_MAP_FOREACH(groups, key, value) {
		const struct sp_vec *group = static_cast<const struct sp_vec*>(value);
		bool desirable = false;
		bool undesirable = false;
		size_t j;

		(void)key;

		for (j = 0; j < group->len; j++) {
			const char *label = ((const struct turn_observation *)group->items[j])->label;

			desirable = desirable || sp_streq(label, "DESIRABLE");
			undesirable = undesirable || sp_streq(label, "UNDESIRABLE");
		}

		if (desirable && undesirable)
			potentially_pairable++;
	}

	pairability = counts->grounded_relationships
			      ? (double)approved_pairs->len / (double)counts->grounded_relationships
			      : 0.0;

	return spv_dict_of(
		"source_turns", spv_dict_of(
			"considered", spv_int((int64_t)observations->len +
					      spv_get_int(exclusions, "malformed_tool_structure", 0)),
			"desirable", spv_int(spv_get_int(labels, "DESIRABLE", 0)),
			"undesirable", spv_int(spv_get_int(labels, "UNDESIRABLE", 0)),
			"unknown", spv_int(spv_get_int(labels, "UNKNOWN", 0)), NULL),
		"paired_candidates", spv_dict_of(
			"exact_context_candidates", spv_int(counts->exact_context_candidates),
			"AUTO_APPROVED", spv_int((int64_t)approved_pairs->len),
			"NEEDS_REVIEW", spv_int(spv_get_int(pair_review, "NEEDS_REVIEW", 0)),
			"REJECTED", spv_int(spv_get_int(pair_review, "REJECTED", 0)),
			"conflicts", spv_int(counts->completion_conflicts +
					     counts->direction_conflicts),
			"not_pairable", spv_int(counts->recovery_not_pairable),
			"exact_context_collisions", spv_int(collisions),
			"potentially_pairable_contexts", spv_int(potentially_pairable), NULL),
		"recovery", spv_dict_of(
			"relationships", spv_int(counts->recoveries),
			"not_pairable_context_changed", spv_int(counts->recovery_not_pairable), NULL),
		"unpaired", spv_dict_of(
			"positive", spv_int(spv_get_int(unpaired_labels, "positive", 0)),
			"negative", spv_int(spv_get_int(unpaired_labels, "negative", 0)),
			"unknown_excluded", spv_int(counts->unknown),
			"all_labeled_candidates", spv_int((int64_t)unpaired->len), NULL),
		"exclusion_reasons", sorted_dict(exclusions),
		"pairability_rate", spv_float(pairability),
		"grounded_good_bad_relationships", spv_int(counts->grounded_relationships),
		"split_sizes", spv_dict_of("paired", paired_splits, "unpaired", unpaired_splits,
					   NULL),
		NULL);
}

/**
 * @brief Links each recovery to the failures it recovered from, and counts the links.
 *
 * Recovery links are counted as grounded good and bad relationships even
 * when they cannot be paired, which is what the pairability rate is
 * measured against.
 *
 * @param observations  struct turn_observation *
 * @param exclusions    Dict of exclusion counts, updated.
 * @param counts        Receives the recovery counts.
 * @param grounded      Receives the number of grounded recovery relationships.
 * @return The observations, the changed-context recoveries replaced by flagged copies.
 */

static struct sp_vec *annotate_recoveries(const struct sp_vec *observations, sp_val *exclusions,
					  struct report_counts *counts, int64_t *grounded)
{
	struct sp_map *initial = sp_map_new();
	struct sp_vec *annotated = sp_vec_new();
	size_t i;
	size_t j;

	for (i = 0; i < observations->len; i++) {
		struct turn_observation *item = static_cast<struct turn_observation*>(observations->items[i]);

		sp_map_set(initial, sp_cat(item->episode_id, "\n", item->turn_id, NULL), item);
	}

	for (i = 0; i < observations->len; i++) {
		struct turn_observation *recovery = static_cast<struct turn_observation*>(observations->items[i]);
		bool context_changed = false;

		for (j = 0; j < recovery->recovery_turn_ids->len; j++) {
			const struct turn_observation *failed = static_cast<const struct turn_observation*>(sp_map_get(
				initial, sp_cat(recovery->episode_id, "\n",
						recovery->recovery_turn_ids->items[j], NULL)));

			if (!failed)
				continue;

			counts->recoveries++;

			if (sp_streq(recovery->label, "DESIRABLE") &&
			    sp_streq(failed->label, "UNDESIRABLE"))
				(*grounded)++;

			/*
			 * The retry saw something the first attempt did not, so the
			 * two answers are not answers to the same question.
			 */

			if (!sp_streq(recovery->context_hash, failed->context_hash)) {
				context_changed = true;
				counts->recovery_not_pairable++;
				counter_add(exclusions, "context_mismatch", 1);
			}
		}

		if (context_changed) {
			struct sp_strv *flags = sp_strv_copy(recovery->review_flags);

			recovery = observation_copy(recovery);
			sp_strv_push(flags, comparison_status_str(
					     COMPARISON_STATUS_NOT_PAIRABLE_CONTEXT_CHANGED));
			recovery->review_flags = sp_strv_unique(flags);
		}

		sp_vec_push(annotated, recovery);
	}

	return annotated;
}

/**
 * @brief Pairs every desirable answer against every undesirable one of its context.
 *
 * @param self          The builder.
 * @param observations  struct turn_observation *
 * @param candidates    Receives how many exact-context candidates were formed.
 * @return struct preference_candidate *, in context order.
 */

static struct sp_vec *pair_contexts(struct preference_dataset_builder *self,
				    const struct sp_vec *observations, int64_t *candidates)
{
	struct sp_map *by_context = sp_map_new();
	struct sp_vec *raw_pairs = sp_vec_new();
	const char *key;
	void *value;
	size_t i;

	for (i = 0; i < observations->len; i++) {
		const struct turn_observation *item = static_cast<const struct turn_observation*>(observations->items[i]);
		struct sp_vec *group = static_cast<struct sp_vec*>(sp_map_get(by_context, item->context_hash));

		if (!group) {
			group = sp_vec_new();
			sp_map_set(by_context, item->context_hash, group);
		}

		sp_vec_push(group, (void *)item);
	}

	SP_MAP_FOREACH(by_context, key, value) {
		const struct sp_vec *items = static_cast<const struct sp_vec*>(value);
		size_t c;
		size_t r;

		(void)key;

		for (c = 0; c < items->len; c++) {
			const struct turn_observation *chosen = static_cast<const struct turn_observation*>(items->items[c]);

			if (!sp_streq(chosen->label, "DESIRABLE"))
				continue;

			for (r = 0; r < items->len; r++) {
				const struct turn_observation *rejected = static_cast<const struct turn_observation*>(items->items[r]);

				if (!sp_streq(rejected->label, "UNDESIRABLE"))
					continue;

				/*
				 * Identical text labelled both ways: already flagged as a
				 * conflict, and useless as a preference either way.
				 */

				if (sp_streq(chosen->completion_hash, rejected->completion_hash))
					continue;

				(*candidates)++;
				sp_vec_push(raw_pairs, make_pair(self, chosen, rejected));
			}
		}
	}

	return raw_pairs;
}

/**
 * @brief Marks the pairs whose two completions are preferred both ways somewhere.
 *
 * @param pairs      struct preference_candidate *, updated in place.
 * @param conflicts  Receives how many contradictory couples there are.
 */

static void mark_direction_conflicts(struct sp_vec *pairs, int64_t *conflicts)
{
	struct sp_map *directions = sp_map_new();
	struct sp_set *contradictory = sp_set_new();
	const char *key;
	void *set;
	size_t i;

	for (i = 0; i < pairs->len; i++) {
		char *direction;
		char *k = direction_key(static_cast<const struct preference_candidate*>(pairs->items[i]), &direction);
		struct sp_set *found = static_cast<struct sp_set*>(sp_map_get(directions, k));

		if (!found) {
			found = sp_set_new();
			sp_map_set(directions, k, found);
		}

		sp_set_add(found, direction);
	}

	SP_MAP_FOREACH(directions, key, set) {
		if (sp_set_len(static_cast<const struct sp_set*>(set)) > 1)
			sp_set_add(contradictory, key);
	}

	*conflicts = (int64_t)sp_set_len(contradictory);

	if (!*conflicts)
		return;

	for (i = 0; i < pairs->len; i++) {
		struct preference_candidate *pair = static_cast<struct preference_candidate*>(pairs->items[i]);
		char *direction;

		if (sp_set_has(contradictory, direction_key(pair, &direction))) {
			struct preference_candidate *copy = SP_NEW(struct preference_candidate);
			struct sp_strv *flags = sp_strv_copy(pair->review_flags);

			*copy = *pair;
			sp_strv_push(flags, "conflict");
			copy->comparison_status = comparison_status_str(COMPARISON_STATUS_CONFLICT);
			copy->review_status = review_status_str(REVIEW_STATUS_NEEDS_REVIEW);
			copy->review_flags = sp_strv_unique(flags);
			pairs->items[i] = copy;
		}
	}
}

/**
 * @brief Mines every pair and outcome sample the stored episodes support.
 *
 * Every desirable answer is paired against every undesirable one for the
 * same decision context; that is the whole pairing rule.
 *
 * @param self  The builder.
 * @return The result; NULL with a pending error.
 * @exception PreferenceDatasetError when a source episode or its checksum is
 *            corrupt, a tool view does not match its hash, or a split group
 *            or an episode spans more than one split.
 */

struct preference_build_result *preference_dataset_builder_build(
	struct preference_dataset_builder *self)
{
	static const char *const flag_reasons[][2] = {
		{ "external_content", "external_content" },
		{ "completion_redacted", "redaction" },
		{ "superseded_memory", "superseded_memory" },
		{ "overlong", "overlong" },
	};
	struct preference_build_result *result = preference_build_result_new();
	struct report_counts counts = { 0 };
	struct sp_vec *observations;
	struct sp_vec *raw_pairs;
	struct sp_vec *pairs = sp_vec_new();
	struct sp_vec *unpaired = sp_vec_new();
	struct sp_vec *approved_pairs = sp_vec_new();
	struct sp_vec *approved_unpaired = sp_vec_new();
	struct sp_set *fingerprints = sp_set_new();
	const char *approved = review_status_str(REVIEW_STATUS_AUTO_APPROVED);
	sp_val *checksums;
	sp_val *schemas;
	sp_val *exclusions;
	int64_t recovery_grounded = 0;
	size_t i;
	size_t j;

	if (load_observations(self, &observations, &checksums, &schemas, &exclusions) < 0)
		return NULL;

	observations = mark_completion_conflicts(observations, &counts.completion_conflicts);
	observations = annotate_recoveries(observations, exclusions, &counts, &recovery_grounded);

	/*
	 * Every desirable answer is paired against every undesirable one for
	 * the same decision context. That is the whole pairing rule.
	 */

	raw_pairs = pair_contexts(self, observations, &counts.exact_context_candidates);
	raw_pairs = sp_vec_copy(raw_pairs);
	sp_vec_sort(raw_pairs, by_pair_key, NULL);

	for (i = 0; i < raw_pairs->len; i++) {
		struct preference_candidate *pair = static_cast<struct preference_candidate*>(raw_pairs->items[i]);

		if (sp_set_has(fingerprints, pair->fingerprint)) {
			counter_add(exclusions, "duplicate", 1);
		} else {
			sp_set_add(fingerprints, pair->fingerprint);
			sp_vec_push(pairs, pair);
		}
	}

	/*
	 * The same two completions preferred in both directions somewhere in the
	 * corpus, keyed on the sorted couple so the two orderings collide.
	 */

	mark_direction_conflicts(pairs, &counts.direction_conflicts);
	fingerprints = sp_set_new();

	for (i = 0; i < observations->len; i++) {
		const struct turn_observation *observation = static_cast<const struct turn_observation*>(observations->items[i]);
		struct outcome_preference_sample *sample;

		if (sp_streq(observation->label, "UNKNOWN")) {
			counts.unknown++;
			continue;
		}

		sample = make_unpaired(observation);

		if (sp_set_has(fingerprints, sample->fingerprint)) {
			counter_add(exclusions, "duplicate", 1);
		} else {
			sp_set_add(fingerprints, sample->fingerprint);
			sp_vec_push(unpaired, sample);
		}
	}

	counts.grounded_relationships = (int64_t)pairs->len + recovery_grounded;

	for (i = 0; i < pairs->len; i++) {
		const struct preference_candidate *item = static_cast<const struct preference_candidate*>(pairs->items[i]);

		if (sp_streq(item->review_status, approved))
			sp_vec_push(approved_pairs, (void *)item);
	}

	for (i = 0; i < unpaired->len; i++) {
		const struct outcome_preference_sample *item = static_cast<const struct outcome_preference_sample*>(unpaired->items[i]);

		if (sp_streq(item->review_status, approved))
			sp_vec_push(approved_unpaired, (void *)item);
	}

	for (i = 0; i < observations->len; i++) {
		const struct turn_observation *observation = static_cast<const struct turn_observation*>(observations->items[i]);

		if (sp_strv_contains(observation->label_basis, "mixed_multi_tool_outcome"))
			counter_add(exclusions, "mixed_multi_tool_outcome", 1);

		if (sp_streq(observation->label, "UNKNOWN"))
			counter_add(exclusions, "weak_evidence", 1);

		for (j = 0; j < SP_ARRAY_LEN(flag_reasons); j++) {
			if (sp_strv_contains(observation->review_flags, flag_reasons[j][0]))
				counter_add(exclusions, flag_reasons[j][1], 1);
		}
	}

	for (i = 0; i < pairs->len; i++) {
		const struct preference_candidate *pair = static_cast<const struct preference_candidate*>(pairs->items[i]);

		if (sp_strv_contains(pair->review_flags, "conflict"))
			counter_add(exclusions, "conflict", 1);

		if (sp_strv_contains(pair->review_flags, "non_strong_evidence"))
			counter_add(exclusions, "weak_evidence", 1);

		if (sp_strv_contains(pair->review_flags, "source_split_group_mismatch"))
			counter_add(exclusions, "source_split_group_mismatch", 1);
	}

	if (check_leakage(approved_pairs, approved_unpaired) < 0)
		return NULL;

	result->paired = approved_pairs;
	result->unpaired = approved_unpaired;
	result->all_paired = pairs;
	result->all_unpaired = unpaired;
	result->observations = observations;
	result->report = build_report(observations, pairs, approved_pairs, unpaired,
				      approved_unpaired, exclusions, &counts);
	result->source_checksums = checksums;
	result->tool_schemas = schemas;

	return result;
}

/**
 * @brief Adds one episode's decision contexts to the index as it is captured.
 *
 * A turn that cannot be observed is skipped: indexing is an optimisation,
 * and a build derives everything again from the episodes.
 *
 * @param self     The builder.
 * @param episode  The stored episode.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when the source checksum is missing or
 *            malformed, or the stored index is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int preference_dataset_builder_index_episode(struct preference_dataset_builder *self,
					     const struct training_episode *episode)
{
	const char *checksum = source_checksum(self, episode->episode_id);
	struct sp_vec *observations = sp_vec_new();
	size_t i;

	if (!checksum)
		return -1;

	/*
	 * A turn that cannot be observed is skipped rather than fatal: indexing
	 * is an optimisation, and a build derives everything again.
	 */

	for (i = 0; i < episode->turns->len; i++) {
		struct turn_observation *observation =
			observe_turn(self, episode, static_cast<const struct training_turn*>(episode->turns->items[i]), checksum);

		if (!observation) {
			if (!sp_err_is(&PreferenceDatasetError))
				return -1;

			sp_err_clear();
			continue;
		}

		sp_vec_push(observations, observation);
	}

	return decision_context_index_update(self->index, observations, false);
}

/**
 * @brief Rebuilds the decision context index from every stored episode.
 *
 * @param self  The builder.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when a source episode is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int preference_dataset_builder_rebuild_index(struct preference_dataset_builder *self)
{
	struct sp_vec *observations;
	sp_val *checksums;
	sp_val *schemas;
	sp_val *exclusions;

	if (load_observations(self, &observations, &checksums, &schemas, &exclusions) < 0)
		return -1;

	return decision_context_index_update(self->index, observations, true);
}

/**
 * @brief Writes a file through a temporary file, unless it already holds exactly that.
 *
 * Identical content is left alone, so materializing an unchanged dataset
 * again does not churn modification times.
 *
 * @param path     The file; its directory is created when missing.
 * @param content  The content.
 * @return 0; -1 with a pending OSError.
 */

static int write_file(const char *path, const char *content)
{
	size_t len = strlen(content);

	if (sp_fs_mkdir(sp_path_parent(path), 0700, true, true) < 0)
		return -1;

	if (sp_fs_exists(path)) {
		struct sp_bytes *existing = sp_fs_read_bytes(path);

		if (!existing)
			return -1;

		if (existing->len == len && memcmp(existing->data, content, len) == 0)
			return 0;
	}

	return replace_file(path, content, len, sp_fmt(".%s.", sp_path_name(path)));
}

/**
 * @brief Writes the quality report for a reader.
 *
 * @param report  The quality report.
 * @return The Markdown text.
 */

static char *human_report(const sp_val *report)
{
	sp_val *turns = spv_get(report, "source_turns");
	sp_val *paired = spv_get(report, "paired_candidates");
	sp_val *unpaired = spv_get(report, "unpaired");

	return sp_fmt("# Preference quality report\n\n"
		      "Source turns considered: %s\n"
		      "Desirable / undesirable / unknown: %s / %s / %s\n"
		      "AUTO_APPROVED pairs: %s\n"
		      "Pair conflicts: %s\n"
		      "Unpaired positive / negative: %s / %s\n"
		      "Pairability rate: %.6f\n",
		      spv_to_str(spv_get(turns, "considered")),
		      spv_to_str(spv_get(turns, "desirable")),
		      spv_to_str(spv_get(turns, "undesirable")),
		      spv_to_str(spv_get(turns, "unknown")),
		      spv_to_str(spv_get(paired, "AUTO_APPROVED")),
		      spv_to_str(spv_get(paired, "conflicts")),
		      spv_to_str(spv_get(unpaired, "positive")),
		      spv_to_str(spv_get(unpaired, "negative")),
		      spv_as_float(spv_get(report, "pairability_rate"), 0.0));
}

/**
 * @brief Orders stored candidates by their identifier.
 *
 * @param a    First item, a {"id", "value"} dict.
 * @param b    Second item, a {"id", "value"} dict.
 * @param ctx  Unused.
 * @return The comparison of their identifiers.
 */

static int by_id(const void *a, const void *b, void *ctx)
{
	return strcmp(spv_as_str(spv_get(static_cast<const sp_val*>(a), "id")), spv_as_str(spv_get(static_cast<const sp_val*>(b), "id")));
}

/**
 * @brief Writes the stored form of every pair and outcome sample, and the dataset index.
 *
 * @param self        The builder.
 * @param result      The build.
 * @param dataset_id  The dataset identifier.
 * @return 0; -1 with a pending OSError.
 */

static int persist_artifacts(struct preference_dataset_builder *self,
			     const struct preference_build_result *result, const char *dataset_id)
{
	char *root = sp_path_div(self->store->root, "datasets", "preferences", NULL);
	struct sp_strv *paired_ids = sp_strv_new();
	struct sp_strv *unpaired_ids = sp_strv_new();
	size_t i;

	for (i = 0; i < result->all_paired->len; i++) {
		const struct preference_candidate *item = static_cast<const struct preference_candidate*>(result->all_paired->items[i]);
		char *path = sp_path_div(root, "paired", sp_cat(item->preference_id, ".json", NULL),
					 NULL);

		if (write_file(path, sp_cat(sft_dataset_canonical_bytes(
						    preference_candidate_to_val(item)), "\n",
					    NULL)) < 0)
			return -1;

		sp_strv_push(paired_ids, item->preference_id);
	}

	for (i = 0; i < result->all_unpaired->len; i++) {
		const struct outcome_preference_sample *item = static_cast<const struct outcome_preference_sample*>(result->all_unpaired->items[i]);
		char *path = sp_path_div(root, "unpaired", sp_cat(item->sample_id, ".json", NULL),
					 NULL);

		if (write_file(path, sp_cat(sft_dataset_canonical_bytes(
						    outcome_preference_sample_to_val(item)), "\n",
					    NULL)) < 0)
			return -1;

		sp_strv_push(unpaired_ids, item->sample_id);
	}

	return write_file(sp_path_div(root, "manifests", sp_cat(dataset_id, ".json", NULL), NULL),
			  sp_cat(sft_dataset_canonical_bytes(spv_dict_of(
					 "schema_version",
					 spv_int(PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION),
					 "dataset_id", spv_str(dataset_id),
					 "paired", spv_from_strv(sp_strv_sorted(paired_ids)),
					 "unpaired", spv_from_strv(sp_strv_sorted(unpaired_ids)),
					 NULL)), "\n", NULL));
}

/**
 * @brief Builds, then writes the dataset below an output directory.
 *
 * The dataset directory is named after the inputs and the configuration, so
 * the same build always lands in the same place. The splits hold only what
 * was auto-approved; the sample manifest beside them lists every candidate,
 * so a reviewer can see what was held back and why.
 *
 * @param self              The builder.
 * @param output_directory  Directory below which the dataset directory goes.
 * @param dry_run           Builds and validates without writing anything.
 * @param report_only       Same: nothing is written.
 * @param dataset_dir       Receives the dataset directory, NULL when nothing
 *                          was written; may be NULL.
 * @return The build result; NULL with a pending error.
 * @exception PreferenceDatasetError as preference_dataset_builder_build().
 * @exception OSError when a file cannot be written.
 */

struct preference_build_result *preference_dataset_builder_materialize(
	struct preference_dataset_builder *self, const char *output_directory, bool dry_run,
	bool report_only, const char **dataset_dir)
{
	static const char *const splits[] = { "train", "validation", "test" };
	struct preference_build_result *result = preference_dataset_builder_build(self);
	struct preference_configuration *config = self->configuration;
	sp_val *logical;
	sp_val *checksums = spv_dict();
	sp_val *side_items = spv_list();
	sp_val *manifest;
	sp_val *item;
	struct sp_buf *side;
	const struct sp_vec *selected;
	const struct sp_vec *all_items;
	char *dataset_id;
	char *output_root;
	char *directory;
	bool paired;
	size_t i;
	size_t j;

	if (dataset_dir)
		*dataset_dir = NULL;

	if (!result)
		return NULL;

	if (dry_run || report_only)
		return result;

	logical = spv_dict_of("sources", result->source_checksums,
			      "profile", spv_str(config->profile),
			      "split", split_configuration_to_val(config->split),
			      "external", spv_bool(config->allow_external_web),
			      "projects", spv_from_strv(config->project_filters),
			      "split_filters", spv_from_strv(config->split_filters),
			      NULL);

	/*
	 * Derived from the inputs and the configuration, so the same build
	 * always lands in the same directory.
	 */

	dataset_id = sp_cat("preference_", sp_slice(sft_dataset_hash(logical), 0, 20), NULL);
	output_root = sp_path_resolve(output_directory, false);

	if (!output_root)
		return NULL;

	directory = sp_path_div(output_root, dataset_id, NULL);

	if (sp_fs_mkdir(directory, 0700, true, true) < 0)
		return NULL;

	paired = sp_streq(config->profile, preference_profile_str(PREFERENCE_PROFILE_PAIRED_DPO));
	selected = paired ? result->paired : result->unpaired;

	for (i = 0; i < SP_ARRAY_LEN(splits); i++) {
		struct sp_buf *content = sp_buf_new();
		char *name = sp_cat(splits[i], ".jsonl", NULL);
		char *text;

		for (j = 0; j < selected->len; j++) {
			const char *split;
			sp_val *record;

			if (paired) {
				split = ((const struct preference_candidate *)selected->items[j])->split;
				record = preference_candidate_trainer_record(static_cast<const struct preference_candidate*>(selected->items[j]));
			} else {
				split = ((const struct outcome_preference_sample *)
					 selected->items[j])->split;
				record = outcome_preference_sample_trainer_record(static_cast<const struct outcome_preference_sample*>(selected->items[j]));
			}

			if (!sp_streq(split, splits[i]))
				continue;

			sp_buf_add(content, sft_dataset_canonical_bytes(record));
			sp_buf_addc(content, '\n');
		}

		text = sp_buf_str(content);

		if (write_file(sp_path_div(directory, name, NULL), text) < 0)
			return NULL;

		spv_set_str(checksums, name, sp_sha256_hex(text));
	}

	/*
	 * The splits hold only what was auto-approved; the manifest beside them
	 * lists every candidate, including those held back, so a reviewer can
	 * see what was excluded and why.
	 */

	all_items = paired ? result->all_paired : result->all_unpaired;

	for (i = 0; i < all_items->len; i++) {
		const char *id;
		sp_val *value;

		if (paired) {
			id = ((const struct preference_candidate *)all_items->items[i])->preference_id;
			value = preference_candidate_to_val(static_cast<const struct preference_candidate*>(all_items->items[i]));
		} else {
			id = ((const struct outcome_preference_sample *)all_items->items[i])->sample_id;
			value = outcome_preference_sample_to_val(static_cast<const struct outcome_preference_sample*>(all_items->items[i]));
		}

		spv_append(side_items, spv_dict_of("id", spv_str(id), "value", value, NULL));
	}

	spv_sort(side_items, by_id, NULL);
	side = sp_buf_new();

	SPV_LIST_FOREACH(side_items, item) {
		sp_buf_add(side, sft_dataset_canonical_bytes(spv_get(item, "value")));
		sp_buf_addc(side, '\n');
	}

	if (write_file(sp_path_div(directory, "sample-manifest.jsonl", NULL), sp_buf_str(side)) < 0)
		return NULL;

	spv_set_str(checksums, "sample-manifest.jsonl", sp_sha256_hex(sp_buf_str(side)));
	manifest = spv_dict_of(
		"dataset_id", spv_str(dataset_id),
		"schema_version", spv_int(PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION),
		"profile", spv_str(config->profile),
		"source_training_store", spv_str(self->store->root),
		"source_episode_count", spv_int((int64_t)spv_len(result->source_checksums)),
		"outcome_policy_version", spv_int(self->outcome_policy->version),
		"exporter_version", spv_int(PREFERENCE_DATASET_PREFERENCE_EXPORTER_VERSION),
		"decision_context_fingerprint_version", spv_int(DECISION_CONTEXT_FINGERPRINT_VERSION),
		"split_policy", spv_dict_of(
			"method", spv_str("shared_sha256_split_group"),
			"train", spv_int(config->split->train),
			"validation", spv_int(config->split->validation),
			"test", spv_int(config->split->test), NULL),
		"output_checksums", checksums,
		"source_episode_checksums", result->source_checksums,
		"sample_count", spv_int((int64_t)selected->len),
		"quality", result->report,
		NULL);

	if (write_file(sp_path_div(directory, "dataset-manifest.json", NULL),
		       sp_cat(sft_dataset_canonical_bytes(manifest), "\n", NULL)) < 0)
		return NULL;

	if (write_file(sp_path_div(directory, "quality-report.json", NULL),
		       sp_cat(sft_dataset_canonical_bytes(result->report), "\n", NULL)) < 0)
		return NULL;

	if (write_file(sp_path_div(directory, "quality-report.md", NULL),
		       human_report(result->report)) < 0)
		return NULL;

	if (persist_artifacts(self, result, dataset_id) < 0)
		return NULL;

	if (dataset_dir)
		*dataset_dir = directory;

	return result;
}
