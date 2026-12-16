/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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
 * Call PreferenceConfiguration::validate() after changing a field.
 *
 * @return The configuration.
 */

PreferenceConfiguration *PreferenceConfiguration::create()
{
	PreferenceConfiguration *self = SP_NEW(PreferenceConfiguration);

	self->profile = preference_profile_str(PREFERENCE_PROFILE_PAIRED_DPO);
	self->split = SplitConfiguration::create();
	self->allow_external_web = false;
	self->max_approximate_tokens = 32768;
	self->project_filters = Strv::create();
	self->split_filters = Strv::create();
	self->superseded_memory_ids = Strv::create();

	return self;
}

/**
 * @brief Checks a preference configuration.
 *
 * @return 0; -1 with a pending error.
 * @exception ValueError when the profile is unknown, max_approximate_tokens
 *            is not positive or a split filter names no split.
 */

int PreferenceConfiguration::validate() const
{
	enum preference_profile profile;
	size_t i;

	if (!preference_profile_parse(this->profile, &profile))
		return SP_RAISE_INT(&ValueError, "unsupported preference profile: %s",
				    this->profile ? this->profile : "None");

	if (this->max_approximate_tokens <= 0)
		return SP_RAISE_INT(&ValueError, "max approximate tokens must be positive");

	for (i = 0; this->split_filters && i < this->split_filters->len; i++) {
		const char *item = this->split_filters->items[i];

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

PreferenceCandidate *PreferenceCandidate::create()
{
	PreferenceCandidate *self = SP_NEW(PreferenceCandidate);

	self->schema_version = PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION;
	self->prompt = spv_list();
	self->chosen = spv_list();
	self->rejected = spv_list();
	self->tools = spv_list();
	self->chosen_outcome_evidence = spv_dict();
	self->rejected_outcome_evidence = spv_dict();
	self->comparison_basis = Strv::create();
	self->review_flags = Strv::create();
	self->provenance = Strv::create();
	self->memory_provenance_ids = Strv::create();
	self->redaction_metadata = spv_dict();
	self->source_checksums = spv_dict();
	self->harness_commits = Strv::create();

	return self;
}

/**
 * @brief Gives a pair as a dict, the form that is stored.
 *
 * @return A fresh, deep dict with one key per field.
 */

sp_val *PreferenceCandidate::to_val() const
{
	return spv_dict_of(
		"preference_id", spv_str(this->preference_id),
		"schema_version", spv_int(this->schema_version),
		"decision_context_hash", spv_str(this->decision_context_hash),
		"split_group_id", spv_str(this->split_group_id),
		"chosen_episode_id", spv_str(this->chosen_episode_id),
		"chosen_turn_id", spv_str(this->chosen_turn_id),
		"rejected_episode_id", spv_str(this->rejected_episode_id),
		"rejected_turn_id", spv_str(this->rejected_turn_id),
		"prompt", spv_deepcopy(this->prompt),
		"chosen", spv_deepcopy(this->chosen),
		"rejected", spv_deepcopy(this->rejected),
		"tool_view_hash", spv_str(this->tool_view_hash),
		"tools", spv_deepcopy(this->tools),
		"chosen_outcome_evidence", spv_deepcopy(this->chosen_outcome_evidence),
		"rejected_outcome_evidence", spv_deepcopy(this->rejected_outcome_evidence),
		"comparison_basis", spv_from_strv(this->comparison_basis),
		"evidence_strength", spv_str(this->evidence_strength),
		"comparison_status", spv_str(this->comparison_status),
		"review_status", spv_str(this->review_status),
		"review_flags", spv_from_strv(this->review_flags),
		"provenance", spv_from_strv(this->provenance),
		"memory_provenance_ids", spv_from_strv(this->memory_provenance_ids),
		"redaction_metadata", spv_deepcopy(this->redaction_metadata),
		"source_checksums", spv_deepcopy(this->source_checksums),
		"harness_commits", spv_from_strv(this->harness_commits),
		"character_count", spv_int(this->character_count),
		"token_count", spv_int(this->token_count),
		"token_count_kind", spv_str(this->token_count_kind),
		"length_status", spv_str(this->length_status),
		"fingerprint", spv_str(this->fingerprint),
		"split", spv_str(this->split),
		NULL);
}

/**
 * @brief Gives the record a trainer reads for a pair.
 *
 * @return {"prompt", "chosen", "rejected"} with "tools" added when there are some.
 */

sp_val *PreferenceCandidate::trainer_record() const
{
	sp_val *value = spv_dict_of("prompt", spv_deepcopy(this->prompt),
				    "chosen", spv_deepcopy(this->chosen),
				    "rejected", spv_deepcopy(this->rejected),
				    NULL);

	if (spv_len(this->tools))
		spv_set(value, "tools", spv_deepcopy(this->tools));

	return value;
}

/**
 * @brief Allocates an empty outcome sample.
 *
 * @return The sample: empty lists and dicts, NULL texts, zero counts.
 */

OutcomePreferenceSample *OutcomePreferenceSample::create()
{
	OutcomePreferenceSample *self = SP_NEW(OutcomePreferenceSample);

	self->schema_version = PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION;
	self->prompt = spv_list();
	self->completion = spv_list();
	self->grounded_label_basis = Strv::create();
	self->tools = spv_list();
	self->action_ids = Strv::create();
	self->tool_outcomes = spv_list();
	self->recovery_turn_ids = Strv::create();
	self->provenance = Strv::create();
	self->memory_provenance_ids = Strv::create();
	self->review_flags = Strv::create();
	self->redaction_metadata = spv_dict();

	return self;
}

/**
 * @brief Gives an outcome sample as a dict, the form that is stored.
 *
 * @return A fresh, deep dict with one key per field.
 */

sp_val *OutcomePreferenceSample::to_val() const
{
	return spv_dict_of(
		"sample_id", spv_str(this->sample_id),
		"schema_version", spv_int(this->schema_version),
		"source_episode_id", spv_str(this->source_episode_id),
		"source_turn_id", spv_str(this->source_turn_id),
		"decision_context_hash", spv_str(this->decision_context_hash),
		"prompt", spv_deepcopy(this->prompt),
		"completion", spv_deepcopy(this->completion),
		"desirable", spv_bool(this->desirable),
		"grounded_label_basis", spv_from_strv(this->grounded_label_basis),
		"evidence_strength", spv_str(this->evidence_strength),
		"tool_view_hash", spv_str(this->tool_view_hash),
		"tools", spv_deepcopy(this->tools),
		"action_ids", spv_from_strv(this->action_ids),
		"tool_outcomes", spv_deepcopy(this->tool_outcomes),
		"recovery_turn_ids", spv_from_strv(this->recovery_turn_ids),
		"provenance", spv_from_strv(this->provenance),
		"memory_provenance_ids", spv_from_strv(this->memory_provenance_ids),
		"review_status", spv_str(this->review_status),
		"review_flags", spv_from_strv(this->review_flags),
		"redaction_metadata", spv_deepcopy(this->redaction_metadata),
		"source_checksum", spv_str(this->source_checksum),
		"harness_commit", str_or_none(this->harness_commit),
		"split_group_id", spv_str(this->split_group_id),
		"character_count", spv_int(this->character_count),
		"token_count", spv_int(this->token_count),
		"token_count_kind", spv_str(this->token_count_kind),
		"length_status", spv_str(this->length_status),
		"fingerprint", spv_str(this->fingerprint),
		"split", spv_str(this->split),
		NULL);
}

/**
 * @brief Gives the record a trainer reads for an outcome sample.
 *
 * @return {"prompt", "completion", "label"} with "tools" added when there are some.
 */

sp_val *OutcomePreferenceSample::trainer_record() const
{
	sp_val *value = spv_dict_of("prompt", spv_deepcopy(this->prompt),
				    "completion", spv_deepcopy(this->completion),
				    "label", spv_bool(this->desirable),
				    NULL);

	if (spv_len(this->tools))
		spv_set(value, "tools", spv_deepcopy(this->tools));

	return value;
}

/**
 * @brief Allocates an empty observation.
 *
 * @return The observation: empty lists and dicts, NULL texts, zero counts.
 */

TurnObservation *TurnObservation::create()
{
	TurnObservation *self = SP_NEW(TurnObservation);

	self->prompt = spv_list();
	self->completion = spv_dict();
	self->tools = spv_list();
	self->label_basis = Strv::create();
	self->review_flags = Strv::create();
	self->action_ids = Strv::create();
	self->tool_outcomes = spv_list();
	self->recovery_turn_ids = Strv::create();
	self->provenance = Strv::create();
	self->memory_ids = Strv::create();
	self->redaction = spv_dict();

	return self;
}

/**
 * @brief Copies an observation, as dataclass replacement does.
 *
 * @param item  The observation.
 * @return A shallow copy whose fields can be reassigned.
 */

static TurnObservation *observation_copy(const TurnObservation *item)
{
	TurnObservation *copy = SP_NEW(TurnObservation);

	*copy = *item;

	return copy;
}

/**
 * @brief Allocates an empty build result.
 *
 * @return The result: empty lists and dicts.
 */

PreferenceBuildResult *PreferenceBuildResult::create()
{
	PreferenceBuildResult *self = SP_NEW(PreferenceBuildResult);

	self->paired = Vec::create();
	self->unpaired = Vec::create();
	self->all_paired = Vec::create();
	self->all_unpaired = Vec::create();
	self->observations = Vec::create();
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

OutcomeLabelPolicy *OutcomeLabelPolicy::create(const Map *verdicts)
{
	OutcomeLabelPolicy *self = SP_NEW(OutcomeLabelPolicy);

	self->version = OUTCOME_LABEL_POLICY_VERSION;

	/* The operator's good and bad verdicts, by episode. */

	self->verdicts = verdicts ? verdicts->copy() : Map::create();

	return self;
}

/**
 * @brief Gives the turn labels that make a turn undesirable.
 *
 * @return The set; it must not be modified.
 */

const Set *OutcomeLabelPolicy::negative_labels()
{
	static Set *set;

	if (!set)
		set = Set::of("failed_tool_action", "repeated_action", "stalled",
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

const Set *OutcomeLabelPolicy::progress_labels()
{
	static Set *set;

	if (!set)
		set = Set::of("new_discovery", "useful_read", "useful_search",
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

static enum outcome_label give(enum outcome_label label, Strv **basis,
			       Strv *value, enum evidence_strength *strength,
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
 * @param episode   The episode the turn belongs to.
 * @param turn      The turn; it is the episode's answer only when it is the
 *                  very object that ends episode->turns.
 * @param basis     Receives what the label rests on.
 * @param strength  Receives how strong that evidence is.
 * @return The label.
 */

enum outcome_label OutcomeLabelPolicy::label(const TrainingEpisode *episode,
					     const TrainingTurn *turn,
					     Strv **basis,
					     enum evidence_strength *strength) const
{
	Set *labels = Set::from_strv(turn->labels);
	Strv *negative = Strv::create();
	Set *progress = Set::create();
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
		return give(OUTCOME_LABEL_UNKNOWN, basis, Strv::of("auxiliary_turn", NULL),
			    strength, EVIDENCE_STRENGTH_WEAK);

	/*
	 * The operator's verdict on the answer outranks every automatic label:
	 * it is the one judgement made by someone who read it.
	 */

	verdict = static_cast<const char*>(this->verdicts->get(episode->episode_id));

	if (verdict && verdict[0] && !calls && episode->turns->len &&
	    episode->turns->items[episode->turns->len - 1] == turn) {
		if (sp_streq(verdict, "bad"))
			return give(OUTCOME_LABEL_UNDESIRABLE, basis,
				    Strv::of("operator_rejected", NULL), strength,
				    EVIDENCE_STRENGTH_STRONG);

		return give(OUTCOME_LABEL_DESIRABLE, basis, Strv::of("operator_approved", NULL),
			    strength, EVIDENCE_STRENGTH_STRONG);
	}

	for (i = 0; i < calls; i++) {
		const char *status = ((const TrainingToolCall *)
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
		return give(OUTCOME_LABEL_UNKNOWN, basis, Strv::of("mixed_multi_tool_outcome", NULL),
			    strength, EVIDENCE_STRENGTH_WEAK);

	for (i = 0; i < turn->labels->len; i++) {
		const char *label = turn->labels->items[i];

		if (Set::has(OutcomeLabelPolicy::negative_labels(), label) &&
		    !negative->contains(label))
			negative->push(label);
	}

	negative = negative->sorted();

	if (failures || negative->len) {
		Strv *found = negative->copy();

		if (failures)
			found->push("grounded_tool_failure");

		if (policy_failure)
			found->push("policy_or_argument_failure");

		return give(OUTCOME_LABEL_UNDESIRABLE, basis, Strv::unique(found), strength,
			    EVIDENCE_STRENGTH_STRONG);
	}

	if (turn->error && turn->error[0])
		return give(OUTCOME_LABEL_UNDESIRABLE, basis, Strv::of("malformed_model_turn", NULL),
			    strength, EVIDENCE_STRENGTH_STRONG);

	positive_episode = sp_streq(spv_as_str(spv_get(episode->training_metadata, "eligibility")),
				    training_eligibility_str(
					    TRAINING_ELIGIBILITY_POSITIVE_CANDIDATE));

	/*
	 * A change is only desirable once the episode that contains it was
	 * verified and finalized; on its own, editing a file proves nothing.
	 */

	if (Set::has(labels, "grounded_mutation")) {
		if (positive_episode &&
		    sp_streq(spv_as_str(spv_get(episode->outcome, "verification_status")),
			     "verified") &&
		    sp_streq(spv_as_str(spv_get(episode->outcome, "checkpoint_status")),
			     "finalized"))
			return give(OUTCOME_LABEL_DESIRABLE, basis,
				    Strv::of("verified_grounded_mutation", NULL), strength,
				    EVIDENCE_STRENGTH_STRONG);

		return give(OUTCOME_LABEL_UNKNOWN, basis,
			    Strv::of("mutation_contribution_unclear", NULL), strength,
			    EVIDENCE_STRENGTH_WEAK);
	}

	/*
	 * A verification counts only if it covered the code as it then stood:
	 * a check of an older generation says nothing about this turn.
	 */

	if (Set::has(labels, "verification_action") ||
	    Set::has(labels, "meaningful_verification")) {
		bool current = !turn->verification_generation ||
			       spv_eq(turn->verification_generation,
				      spv_int(turn->mutation_generation_after));

		if (successes && current)
			return give(OUTCOME_LABEL_DESIRABLE, basis,
				    Strv::of("successful_current_verification", NULL), strength,
				    EVIDENCE_STRENGTH_STRONG);

		return give(OUTCOME_LABEL_UNKNOWN, basis,
			    Strv::of("verification_outcome_unclear", NULL), strength,
			    EVIDENCE_STRENGTH_WEAK);
	}

	for (i = 0; i < turn->labels->len; i++) {
		const char *label = turn->labels->items[i];

		if (strcmp(label, "recovery_after_failure") != 0 &&
		    Set::has(OutcomeLabelPolicy::progress_labels(), label))
			Set::add(progress, label);
	}

	if (Set::len(progress) && (!calls || successes == (int64_t)calls)) {
		if (Set::has(labels, "recovery_after_failure"))
			Set::add(progress, "recovery_after_failure");

		return give(OUTCOME_LABEL_DESIRABLE, basis, progress->sorted(), strength,
			    EVIDENCE_STRENGTH_STRONG);
	}

	/*
	 * Recovering from a failure is not itself progress: what matters is
	 * whether the recovery accomplished anything, which nothing here shows.
	 */

	if (Set::has(labels, "recovery_after_failure"))
		return give(OUTCOME_LABEL_UNKNOWN, basis, Strv::of("recovery_progress_unclear", NULL),
			    strength, EVIDENCE_STRENGTH_WEAK);

	if (Set::has(labels, "final_success") && positive_episode &&
	    sp_streq(spv_as_str(spv_get(episode->outcome, "terminal_task_status")), "completed"))
		return give(OUTCOME_LABEL_DESIRABLE, basis,
			    Strv::of("eligible_successful_final_response", NULL), strength,
			    EVIDENCE_STRENGTH_STRONG);

	return give(OUTCOME_LABEL_UNKNOWN, basis,
		    Strv::of("insufficient_attributable_outcome", NULL), strength,
		    EVIDENCE_STRENGTH_WEAK);
}

/**
 * @brief Names the index of a training store, without touching the disk.
 *
 * @param root  Root of the training store.
 * @return The index.
 */

DecisionContextIndex *DecisionContextIndex::create(const char *root)
{
	DecisionContextIndex *self = SP_NEW(DecisionContextIndex);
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
 * @return {"schema_version", "contexts"}; NULL with a pending error.
 * @exception PreferenceDatasetError when the index is unreadable, does not
 *            match its checksum or is of an unsupported schema.
 */

sp_val *DecisionContextIndex::load() const
{
	struct sp_bytes *content;
	char *expected;
	sp_val *value;

	/*
	 * Neither file present means the index has simply never been built.
	 * One present without the other is corruption, and is raised below.
	 */

	if (!sp_fs_exists(this->path) && !sp_fs_exists(this->checksum_path))
		return empty_index();

	content = sp_fs_read_bytes(this->path);
	expected = content ? sp_fs_read_text(this->checksum_path) : NULL;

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
 * @param observations  TurnObservation *
 * @param rebuild       Starts from an empty index.
 * @return 0; -1 with a pending error.
 */

static int index_write(DecisionContextIndex *self, const Vec *observations,
		       bool rebuild)
{
	sp_val *value = rebuild ? empty_index() : self->load();
	sp_val *contexts;
	char *encoded;
	size_t i;

	if (!value)
		return -1;

	contexts = spv_get(value, "contexts");

	for (i = 0; i < observations->len; i++) {
		const TurnObservation *observation = static_cast<const TurnObservation*>(observations->items[i]);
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
 * @param observations  TurnObservation *
 * @param rebuild       Starts from an empty index instead of the stored one.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when the stored index is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int DecisionContextIndex::update(const Vec *observations, bool rebuild)
{
	struct sp_err_state *state;
	int lock;
	int rc;

	if (sp_fs_mkdir(this->directory, 0700, true, true) < 0)
		return -1;

	lock = sp_fd_open(this->lock_path, O_RDWR | O_CREAT, 0600);

	if (lock < 0)
		return -1;

	rc = sp_fd_flock(lock, LOCK_EX);

	if (rc == 0)
		rc = index_write(this, observations, rebuild);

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

PreferenceDatasetBuilder *PreferenceDatasetBuilder::create(TrainingStore *store,
								    PreferenceConfiguration *configuration,
								    TrainingRedactionPolicy *redaction_policy,
								    OutcomeLabelPolicy *outcome_policy)
{
	PreferenceDatasetBuilder *self = SP_NEW(PreferenceDatasetBuilder);

	self->store = store;
	self->configuration = configuration ? configuration : PreferenceConfiguration::create();

	if (self->configuration->validate() < 0)
		return NULL;

	if (self->configuration->split->validate() < 0)
		return NULL;

	self->redaction_policy = redaction_policy
					 ? redaction_policy
					 : TrainingRedactionPolicy::from_environment(NULL);

	if (outcome_policy) {
		self->outcome_policy = outcome_policy;
	} else {
		Map *verdicts = store->operator_verdicts();

		if (!verdicts)
			return NULL;

		self->outcome_policy = OutcomeLabelPolicy::create(verdicts);
	}

	self->index = DecisionContextIndex::create(store->root);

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

static const char *source_checksum(PreferenceDatasetBuilder *self,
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

	if (!Re::fullmatch_p("[0-9a-f]{64}", 0, value))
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

static const char *completion_type(const TrainingEpisode *episode,
				   const TrainingTurn *turn)
{
	const char *final;

	if (turn->tool_calls->len) {
		if (turn->labels->contains("verification_action"))
			return "verification_action";

		return "tool_action";
	}

	final = spv_as_str(spv_get(episode->outcome, "final_response"));

	if (turn->labels->contains("final_success") ||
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

static bool has_tool_context(const TrainingTurn *turn)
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

static bool intersects(const Strv *a, const Strv *b)
{
	size_t i;

	for (i = 0; a && i < a->len; i++) {
		if (b->contains(a->items[i]))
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

static TurnObservation *observe_turn(PreferenceDatasetBuilder *self,
					     const TrainingEpisode *episode,
					     const TrainingTurn *turn,
					     const char *checksum)
{
	TurnObservation *observation;
	Strv *basis = NULL;
	Strv *flags = Strv::create();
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
		return static_cast<TurnObservation*>(sp_raise(&PreferenceDatasetError, "missing or corrupt captured tool view"));

	prompt = sft_dataset_openai_context(turn);

	if (!prompt)
		return static_cast<TurnObservation*>(as_preference_error());

	completion = sft_dataset_target_message(turn);
	tools = (turn->tools_enabled || has_tool_context(turn))
			? sft_dataset_openai_tools(snapshot) : spv_list();

	if (!tools)
		return static_cast<TurnObservation*>(as_preference_error());

	for (i = 0; i < turn->tool_calls->len; i++) {
		const TrainingToolCall *call = static_cast<const TrainingToolCall*>(turn->tool_calls->items[i]);

		if (sp_streq(call->status, "invalid_arguments"))
			allow_mismatch = true;
	}

	sequence = spv_copy(prompt);
	spv_append(sequence, completion);

	if (sft_dataset_validate_structure(sequence, tools, (int64_t)spv_len(prompt),
					   allow_mismatch) < 0)
		return static_cast<TurnObservation*>(as_preference_error());

	context_hash = decision_context_fingerprint_compute(prompt, tools, turn->role,
							    turn->purpose);
	label = self->outcome_policy->label(episode, turn, &basis, &strength);
	cleaned = self->redaction_policy->redact(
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
		flags->push("completion_redacted");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	} else if (spv_as_int(spv_get(redaction, "redaction_count"), 0)) {
		flags->push("prompt_redacted");
	}

	if (turn->provenance->contains(
			     training_provenance_str(TRAINING_PROVENANCE_EXTERNAL_WEB)) &&
	    !self->configuration->allow_external_web) {
		flags->push("external_content");
		review = REVIEW_STATUS_REJECTED;
	}

	/* A rejection stays a rejection: the later checks only make it stricter. */

	if (intersects(turn->memory_provenance_ids, self->configuration->superseded_memory_ids)) {
		flags->push("superseded_memory");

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
		flags->push("overlong");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	split_group = training_splits_split_group_for_episode(episode);
	observation = TurnObservation::create();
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
		const TrainingToolCall *call = static_cast<const TrainingToolCall*>(turn->tool_calls->items[i]);

		if (call->action_id && call->action_id[0])
			observation->action_ids->push(call->action_id);

		spv_append(observation->tool_outcomes, spv_dict_of(
				   "tool_call_id", spv_str(call->tool_call_id),
				   "name", spv_str(call->name),
				   "action_id", str_or_none(call->action_id),
				   "status", str_or_none(call->status),
				   "result_reference", str_or_none(call->result_reference),
				   NULL));
	}

	observation->recovery_turn_ids = turn->recovers_turn_ids->copy();
	observation->provenance = turn->provenance->copy();
	observation->memory_ids = turn->memory_provenance_ids->copy();
	observation->redaction = spv_copy(redaction);
	spv_set(observation->redaction, "completion_changed", spv_bool(completion_changed));
	observation->source_checksum = checksum;
	harness = spv_get(episode->provenance, "harness_git_commit");
	observation->harness_commit = spv_truthy(harness) ? text_of(harness) : NULL;
	observation->split_group_id = split_group;
	observation->split = self->configuration->split->assign(split_group);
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
	Strv *keys = spv_keys(d)->sorted();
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
 * @param observations  TurnObservation *, updated.
 * @param first         Index of the episode's first observation.
 * @param exclusions    Dict of exclusion counts, updated.
 * @return 0; -1 with a pending error.
 */

static int add_correction(PreferenceDatasetBuilder *self,
			  const TrainingEpisode *episode, const char *correction,
			  const char *checksum, Vec *observations, size_t first,
			  sp_val *exclusions)
{
	TrainingTurn *turn = training_data_answer_turn(episode);
	TrainingTurn *replaced;
	TurnObservation *corrected;
	TurnObservation *previous;
	size_t index;

	for (index = first; turn && index < observations->len; index++) {
		const TurnObservation *item = static_cast<const TurnObservation*>(observations->items[index]);

		if (sp_streq(item->turn_id, turn->turn_id))
			break;
	}

	if (!turn || index >= observations->len) {
		counter_add(exclusions, "correction_without_answer", 1);

		return 0;
	}

	replaced = SP_NEW(TrainingTurn);
	*replaced = *turn;
	replaced->turn_id = sp_cat(turn->turn_id, ":correction", NULL);
	replaced->assistant_output = correction;
	replaced->tool_calls = Vec::create();
	corrected = observe_turn(self, episode, replaced, checksum);

	if (!corrected) {
		if (!sp_err_is(&PreferenceDatasetError))
			return -1;

		sp_err_clear();
		counter_add(exclusions, "malformed_tool_structure", 1);

		return 0;
	}

	previous = observation_copy(static_cast<const TurnObservation*>(observations->items[index]));
	previous->label = outcome_label_str(OUTCOME_LABEL_UNDESIRABLE);
	previous->label_basis = Strv::of("operator_corrected", NULL);
	previous->evidence_strength = evidence_strength_str(EVIDENCE_STRENGTH_STRONG);
	observations->items[index] = previous;
	corrected->label = outcome_label_str(OUTCOME_LABEL_DESIRABLE);
	corrected->label_basis = Strv::of("operator_correction", NULL);
	corrected->evidence_strength = evidence_strength_str(EVIDENCE_STRENGTH_STRONG);
	observations->push(corrected);

	return 0;
}

/**
 * @brief Observes every turn of the stored episodes, in episode order.
 *
 * @param self          The builder.
 * @param observations  Receives TurnObservation *.
 * @param checksums     Receives the dict of episode id -> checksum.
 * @param schemas       Receives the dict of tool view hash -> snapshot.
 * @param exclusions    Receives the dict of exclusion counts.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when a source episode or its checksum is
 *            corrupt, or a tool view does not match its hash.
 */

static int load_observations(PreferenceDatasetBuilder *self,
			     Vec **observations, sp_val **checksums,
			     sp_val **schemas, sp_val **exclusions)
{
	Map *corrections = self->store->operator_corrections();
	Vec *metadata;
	size_t i;
	size_t j;

	*observations = Vec::create();
	*checksums = spv_dict();
	*schemas = spv_dict();
	*exclusions = spv_dict();

	if (!corrections)
		return -1;

	metadata = self->store->iterate_metadata(NULL);

	if (!metadata)
		return -1;

	metadata = metadata->copy();
	metadata->sort(by_episode_id, NULL);

	for (i = 0; i < metadata->len; i++) {
		const sp_val *item = static_cast<const sp_val*>(metadata->items[i]);
		const char *episode_id = spv_has(item, "episode_id")
						 ? text_of(spv_get(item, "episode_id")) : "";
		TrainingEpisode *episode;
		const char *checksum;
		const char *project;
		const char *view_hash;
		sp_val *project_value;
		sp_val *snapshot;
		size_t first;

		episode = self->store->load_episode(episode_id);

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
		    !self->configuration->project_filters->contains(project)) {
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
			TurnObservation *observation =
				observe_turn(self, episode, static_cast<const TrainingTurn*>(episode->turns->items[j]), checksum);

			if (!observation) {
				if (!sp_err_is(&PreferenceDatasetError))
					return -1;

				sp_err_clear();
				counter_add(*exclusions, "malformed_tool_structure", 1);
				continue;
			}

			if (self->configuration->split_filters->len &&
			    !self->configuration->split_filters->contains(
					      observation->split)) {
				counter_add(*exclusions, "split_filtered", 1);
				continue;
			}

			(*observations)->push(observation);
		}

		if (corrections->has(episode_id) &&
		    add_correction(self, episode, static_cast<const char*>(corrections->get(episode_id)), checksum,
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

static char *couple_key(const TurnObservation *item)
{
	return sp_cat(item->context_hash, "\n", item->completion_hash, NULL);
}

/**
 * @brief Flags identical completions that were observed with opposite outcomes.
 *
 * The same answer to the same question cannot be both good and bad. When it
 * appears as both, the labelling is not trustworthy for either.
 *
 * @param observations  TurnObservation *
 * @param conflicts     Receives how many (context, completion) couples conflict.
 * @return The observations, the conflicting ones replaced by flagged copies.
 */

static Vec *mark_completion_conflicts(const Vec *observations,
						int64_t *conflicts)
{
	Map *labels = Map::create();
	Set *conflicting = Set::create();
	Vec *result = Vec::create();
	const char *key;
	void *set;
	size_t i;

	for (i = 0; i < observations->len; i++) {
		const TurnObservation *item = static_cast<const TurnObservation*>(observations->items[i]);
		Set *found;

		if (sp_streq(item->label, outcome_label_str(OUTCOME_LABEL_UNKNOWN)))
			continue;

		found = static_cast<Set*>(labels->get(couple_key(item)));

		if (!found) {
			found = Set::create();
			labels->set(couple_key(item), found);
		}

		Set::add(found, item->label);
	}

	SP_MAP_FOREACH(labels, key, set) {
		if (Set::len(static_cast<const Set*>(set)) > 1)
			Set::add(conflicting, key);
	}

	for (i = 0; i < observations->len; i++) {
		TurnObservation *item = static_cast<TurnObservation*>(observations->items[i]);

		if (Set::has(conflicting, couple_key(item))) {
			TurnObservation *copy = observation_copy(item);
			Strv *flags = item->review_flags->copy();

			flags->push("contradictory_outcome");
			copy->review_status = review_status_str(REVIEW_STATUS_NEEDS_REVIEW);
			copy->review_flags = Strv::unique(flags);
			result->push(copy);
		} else {
			result->push(item);
		}
	}

	*conflicts = (int64_t)Set::len(conflicting);

	return result;
}

/**
 * @brief Builds the outcome sample of a labelled observation.
 *
 * @param observation  The observation; its label is not UNKNOWN.
 * @return The sample.
 */

static OutcomePreferenceSample *make_unpaired(const TurnObservation *observation)
{
	OutcomePreferenceSample *sample = OutcomePreferenceSample::create();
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

static Strv *sorted_union(const Strv *a, const Strv *b)
{
	Set *set = Set::from_strv(a);

	set->update(Set::from_strv(b));

	return set->sorted();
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

static PreferenceCandidate *make_pair(PreferenceDatasetBuilder *self,
					      const TurnObservation *chosen,
					      const TurnObservation *rejected)
{
	PreferenceCandidate *pair = PreferenceCandidate::create();
	Strv *flags = Strv::create();
	Set *commits = Set::create();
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
		flags->push("source_split_group_mismatch");
		review = REVIEW_STATUS_REJECTED;
		comparison = COMPARISON_STATUS_NOT_COMPARABLE;
	}

	if (!sp_streq(chosen->completion_type, rejected->completion_type)) {
		flags->push("mixed_completion_types");
		review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	if (!sp_streq(chosen->review_status, approved) ||
	    !sp_streq(rejected->review_status, approved)) {
		flags->push("source_requires_review");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	/* A pair is only as strong as its weaker half. */

	strength = sp_streq(chosen->evidence_strength, strong) &&
				   sp_streq(rejected->evidence_strength, strong)
			   ? EVIDENCE_STRENGTH_STRONG : EVIDENCE_STRENGTH_MODERATE;

	if (strength != EVIDENCE_STRENGTH_STRONG) {
		flags->push("non_strong_evidence");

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
		flags->push("overlong");

		if (review != REVIEW_STATUS_REJECTED)
			review = REVIEW_STATUS_NEEDS_REVIEW;
	}

	if (chosen->harness_commit && chosen->harness_commit[0])
		Set::add(commits, chosen->harness_commit);

	if (rejected->harness_commit && rejected->harness_commit[0])
		Set::add(commits, rejected->harness_commit);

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
	pair->comparison_basis = Strv::of("same_exact_model_input",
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
	pair->harness_commits = commits->sorted();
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
	const PreferenceCandidate *x = static_cast<const PreferenceCandidate*>(a);
	const PreferenceCandidate *y = static_cast<const PreferenceCandidate*>(b);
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

static char *direction_key(const PreferenceCandidate *pair, char **out)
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
 * @param map    Key -> Set * of splits.
 * @param key    The key.
 * @param split  The split.
 */

static void add_split(Map *map, const char *key, const char *split)
{
	Set *set = static_cast<Set*>(map->get(key));

	if (!set) {
		set = Set::create();
		map->set(key, set);
	}

	Set::add(set, split);
}

/**
 * @brief Tells whether any key of a leakage map has more than one split.
 *
 * @param map  Key -> Set * of splits.
 * @return True when some key spans splits.
 */

static bool leaks(const Map *map)
{
	const char *key;
	void *set;

	SP_MAP_FOREACH(map, key, set) {
		(void)key;

		if (Set::len(static_cast<const Set*>(set)) > 1)
			return true;
	}

	return false;
}

/**
 * @brief Refuses an export where a group or an episode spans more than one split.
 *
 * @param pairs     PreferenceCandidate *
 * @param unpaired  OutcomePreferenceSample *
 * @return 0; -1 with a pending PreferenceDatasetError.
 */

static int check_leakage(const Vec *pairs, const Vec *unpaired)
{
	Map *groups = Map::create();
	Map *episodes = Map::create();
	size_t i;

	for (i = 0; i < pairs->len; i++) {
		const PreferenceCandidate *item = static_cast<const PreferenceCandidate*>(pairs->items[i]);

		add_split(groups, item->split_group_id, item->split);
		add_split(episodes, item->chosen_episode_id, item->split);
		add_split(episodes, item->rejected_episode_id, item->split);
	}

	for (i = 0; i < unpaired->len; i++) {
		const OutcomePreferenceSample *item = static_cast<const OutcomePreferenceSample*>(unpaired->items[i]);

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
 * @param observations       TurnObservation *
 * @param pairs              PreferenceCandidate *: every pair.
 * @param approved_pairs     PreferenceCandidate *: the auto-approved ones.
 * @param unpaired           OutcomePreferenceSample *: every labelled one.
 * @param approved_unpaired  OutcomePreferenceSample *: the auto-approved ones.
 * @param exclusions         Dict of exclusion counts.
 * @param counts             The other counts.
 * @return The report dict.
 */

static sp_val *build_report(const Vec *observations, const Vec *pairs,
			    const Vec *approved_pairs, const Vec *unpaired,
			    const Vec *approved_unpaired, const sp_val *exclusions,
			    const struct report_counts *counts)
{
	sp_val *labels = spv_dict();
	sp_val *pair_review = spv_dict();
	sp_val *unpaired_labels = spv_dict();
	sp_val *paired_splits = spv_dict();
	sp_val *unpaired_splits = spv_dict();
	Map *contexts = Map::create();
	Map *groups = Map::create();
	const char *key;
	void *value;
	int64_t collisions = 0;
	int64_t potentially_pairable = 0;
	double pairability;
	size_t i;

	for (i = 0; i < observations->len; i++) {
		const TurnObservation *item = static_cast<const TurnObservation*>(observations->items[i]);
		Set *hashes = static_cast<Set*>(contexts->get(item->context_hash));
		Vec *group = static_cast<Vec*>(groups->get(item->context_hash));

		counter_add(labels, item->label, 1);

		if (!hashes) {
			hashes = Set::create();
			contexts->set(item->context_hash, hashes);
			group = Vec::create();
			groups->set(item->context_hash, group);
		}

		Set::add(hashes, item->completion_hash);
		group->push((void *)item);
	}

	for (i = 0; i < pairs->len; i++)
		counter_add(pair_review,
			    ((const PreferenceCandidate *)pairs->items[i])->review_status, 1);

	for (i = 0; i < approved_unpaired->len; i++) {
		const OutcomePreferenceSample *item = static_cast<const OutcomePreferenceSample*>(approved_unpaired->items[i]);

		counter_add(unpaired_labels, item->desirable ? "positive" : "negative", 1);
		counter_add(unpaired_splits, item->split, 1);
	}

	for (i = 0; i < approved_pairs->len; i++)
		counter_add(paired_splits,
			    ((const PreferenceCandidate *)approved_pairs->items[i])->split, 1);

	SP_MAP_FOREACH(contexts, key, value) {
		(void)key;

		if (Set::len(static_cast<const Set*>(value)) > 1)
			collisions++;
	}

	SP_MAP_FOREACH(groups, key, value) {
		const Vec *group = static_cast<const Vec*>(value);
		bool desirable = false;
		bool undesirable = false;
		size_t j;

		(void)key;

		for (j = 0; j < group->len; j++) {
			const char *label = ((const TurnObservation *)group->items[j])->label;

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
 * @param observations  TurnObservation *
 * @param exclusions    Dict of exclusion counts, updated.
 * @param counts        Receives the recovery counts.
 * @param grounded      Receives the number of grounded recovery relationships.
 * @return The observations, the changed-context recoveries replaced by flagged copies.
 */

static Vec *annotate_recoveries(const Vec *observations, sp_val *exclusions,
					  struct report_counts *counts, int64_t *grounded)
{
	Map *initial = Map::create();
	Vec *annotated = Vec::create();
	size_t i;
	size_t j;

	for (i = 0; i < observations->len; i++) {
		TurnObservation *item = static_cast<TurnObservation*>(observations->items[i]);

		initial->set(sp_cat(item->episode_id, "\n", item->turn_id, NULL), item);
	}

	for (i = 0; i < observations->len; i++) {
		TurnObservation *recovery = static_cast<TurnObservation*>(observations->items[i]);
		bool context_changed = false;

		for (j = 0; j < recovery->recovery_turn_ids->len; j++) {
			const TurnObservation *failed = static_cast<const TurnObservation*>(initial->get(sp_cat(recovery->episode_id, "\n",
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
			Strv *flags = recovery->review_flags->copy();

			recovery = observation_copy(recovery);
			flags->push(comparison_status_str(
					     COMPARISON_STATUS_NOT_PAIRABLE_CONTEXT_CHANGED));
			recovery->review_flags = Strv::unique(flags);
		}

		annotated->push(recovery);
	}

	return annotated;
}

/**
 * @brief Pairs every desirable answer against every undesirable one of its context.
 *
 * @param self          The builder.
 * @param observations  TurnObservation *
 * @param candidates    Receives how many exact-context candidates were formed.
 * @return PreferenceCandidate *, in context order.
 */

static Vec *pair_contexts(PreferenceDatasetBuilder *self,
				    const Vec *observations, int64_t *candidates)
{
	Map *by_context = Map::create();
	Vec *raw_pairs = Vec::create();
	const char *key;
	void *value;
	size_t i;

	for (i = 0; i < observations->len; i++) {
		const TurnObservation *item = static_cast<const TurnObservation*>(observations->items[i]);
		Vec *group = static_cast<Vec*>(by_context->get(item->context_hash));

		if (!group) {
			group = Vec::create();
			by_context->set(item->context_hash, group);
		}

		group->push((void *)item);
	}

	SP_MAP_FOREACH(by_context, key, value) {
		const Vec *items = static_cast<const Vec*>(value);
		size_t c;
		size_t r;

		(void)key;

		for (c = 0; c < items->len; c++) {
			const TurnObservation *chosen = static_cast<const TurnObservation*>(items->items[c]);

			if (!sp_streq(chosen->label, "DESIRABLE"))
				continue;

			for (r = 0; r < items->len; r++) {
				const TurnObservation *rejected = static_cast<const TurnObservation*>(items->items[r]);

				if (!sp_streq(rejected->label, "UNDESIRABLE"))
					continue;

				/*
				 * Identical text labelled both ways: already flagged as a
				 * conflict, and useless as a preference either way.
				 */

				if (sp_streq(chosen->completion_hash, rejected->completion_hash))
					continue;

				(*candidates)++;
				raw_pairs->push(make_pair(self, chosen, rejected));
			}
		}
	}

	return raw_pairs;
}

/**
 * @brief Marks the pairs whose two completions are preferred both ways somewhere.
 *
 * @param pairs      PreferenceCandidate *, updated in place.
 * @param conflicts  Receives how many contradictory couples there are.
 */

static void mark_direction_conflicts(Vec *pairs, int64_t *conflicts)
{
	Map *directions = Map::create();
	Set *contradictory = Set::create();
	const char *key;
	void *set;
	size_t i;

	for (i = 0; i < pairs->len; i++) {
		char *direction;
		char *k = direction_key(static_cast<const PreferenceCandidate*>(pairs->items[i]), &direction);
		Set *found = static_cast<Set*>(directions->get(k));

		if (!found) {
			found = Set::create();
			directions->set(k, found);
		}

		Set::add(found, direction);
	}

	SP_MAP_FOREACH(directions, key, set) {
		if (Set::len(static_cast<const Set*>(set)) > 1)
			Set::add(contradictory, key);
	}

	*conflicts = (int64_t)Set::len(contradictory);

	if (!*conflicts)
		return;

	for (i = 0; i < pairs->len; i++) {
		PreferenceCandidate *pair = static_cast<PreferenceCandidate*>(pairs->items[i]);
		char *direction;

		if (Set::has(contradictory, direction_key(pair, &direction))) {
			PreferenceCandidate *copy = SP_NEW(PreferenceCandidate);
			Strv *flags = pair->review_flags->copy();

			*copy = *pair;
			flags->push("conflict");
			copy->comparison_status = comparison_status_str(COMPARISON_STATUS_CONFLICT);
			copy->review_status = review_status_str(REVIEW_STATUS_NEEDS_REVIEW);
			copy->review_flags = Strv::unique(flags);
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
 * @return The result; NULL with a pending error.
 * @exception PreferenceDatasetError when a source episode or its checksum is
 *            corrupt, a tool view does not match its hash, or a split group
 *            or an episode spans more than one split.
 */

PreferenceBuildResult *PreferenceDatasetBuilder::build()
{
	static const char *const flag_reasons[][2] = {
		{ "external_content", "external_content" },
		{ "completion_redacted", "redaction" },
		{ "superseded_memory", "superseded_memory" },
		{ "overlong", "overlong" },
	};
	PreferenceBuildResult *result = PreferenceBuildResult::create();
	struct report_counts counts = { 0 };
	Vec *observations;
	Vec *raw_pairs;
	Vec *pairs = Vec::create();
	Vec *unpaired = Vec::create();
	Vec *approved_pairs = Vec::create();
	Vec *approved_unpaired = Vec::create();
	Set *fingerprints = Set::create();
	const char *approved = review_status_str(REVIEW_STATUS_AUTO_APPROVED);
	sp_val *checksums;
	sp_val *schemas;
	sp_val *exclusions;
	int64_t recovery_grounded = 0;
	size_t i;
	size_t j;

	if (load_observations(this, &observations, &checksums, &schemas, &exclusions) < 0)
		return NULL;

	observations = mark_completion_conflicts(observations, &counts.completion_conflicts);
	observations = annotate_recoveries(observations, exclusions, &counts, &recovery_grounded);

	/*
	 * Every desirable answer is paired against every undesirable one for
	 * the same decision context. That is the whole pairing rule.
	 */

	raw_pairs = pair_contexts(this, observations, &counts.exact_context_candidates);
	raw_pairs = raw_pairs->copy();
	raw_pairs->sort(by_pair_key, NULL);

	for (i = 0; i < raw_pairs->len; i++) {
		PreferenceCandidate *pair = static_cast<PreferenceCandidate*>(raw_pairs->items[i]);

		if (Set::has(fingerprints, pair->fingerprint)) {
			counter_add(exclusions, "duplicate", 1);
		} else {
			Set::add(fingerprints, pair->fingerprint);
			pairs->push(pair);
		}
	}

	/*
	 * The same two completions preferred in both directions somewhere in the
	 * corpus, keyed on the sorted couple so the two orderings collide.
	 */

	mark_direction_conflicts(pairs, &counts.direction_conflicts);
	fingerprints = Set::create();

	for (i = 0; i < observations->len; i++) {
		const TurnObservation *observation = static_cast<const TurnObservation*>(observations->items[i]);
		OutcomePreferenceSample *sample;

		if (sp_streq(observation->label, "UNKNOWN")) {
			counts.unknown++;
			continue;
		}

		sample = make_unpaired(observation);

		if (Set::has(fingerprints, sample->fingerprint)) {
			counter_add(exclusions, "duplicate", 1);
		} else {
			Set::add(fingerprints, sample->fingerprint);
			unpaired->push(sample);
		}
	}

	counts.grounded_relationships = (int64_t)pairs->len + recovery_grounded;

	for (i = 0; i < pairs->len; i++) {
		const PreferenceCandidate *item = static_cast<const PreferenceCandidate*>(pairs->items[i]);

		if (sp_streq(item->review_status, approved))
			approved_pairs->push((void *)item);
	}

	for (i = 0; i < unpaired->len; i++) {
		const OutcomePreferenceSample *item = static_cast<const OutcomePreferenceSample*>(unpaired->items[i]);

		if (sp_streq(item->review_status, approved))
			approved_unpaired->push((void *)item);
	}

	for (i = 0; i < observations->len; i++) {
		const TurnObservation *observation = static_cast<const TurnObservation*>(observations->items[i]);

		if (observation->label_basis->contains("mixed_multi_tool_outcome"))
			counter_add(exclusions, "mixed_multi_tool_outcome", 1);

		if (sp_streq(observation->label, "UNKNOWN"))
			counter_add(exclusions, "weak_evidence", 1);

		for (j = 0; j < SP_ARRAY_LEN(flag_reasons); j++) {
			if (observation->review_flags->contains(flag_reasons[j][0]))
				counter_add(exclusions, flag_reasons[j][1], 1);
		}
	}

	for (i = 0; i < pairs->len; i++) {
		const PreferenceCandidate *pair = static_cast<const PreferenceCandidate*>(pairs->items[i]);

		if (pair->review_flags->contains("conflict"))
			counter_add(exclusions, "conflict", 1);

		if (pair->review_flags->contains("non_strong_evidence"))
			counter_add(exclusions, "weak_evidence", 1);

		if (pair->review_flags->contains("source_split_group_mismatch"))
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
 * @param episode  The stored episode.
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when the source checksum is missing or
 *            malformed, or the stored index is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int PreferenceDatasetBuilder::index_episode(const TrainingEpisode *episode)
{
	const char *checksum = source_checksum(this, episode->episode_id);
	Vec *observations = Vec::create();
	size_t i;

	if (!checksum)
		return -1;

	/*
	 * A turn that cannot be observed is skipped rather than fatal: indexing
	 * is an optimisation, and a build derives everything again.
	 */

	for (i = 0; i < episode->turns->len; i++) {
		TurnObservation *observation =
			observe_turn(this, episode, static_cast<const TrainingTurn*>(episode->turns->items[i]), checksum);

		if (!observation) {
			if (!sp_err_is(&PreferenceDatasetError))
				return -1;

			sp_err_clear();
			continue;
		}

		observations->push(observation);
	}

	return this->index->update(observations, false);
}

/**
 * @brief Rebuilds the decision context index from every stored episode.
 *
 * @return 0; -1 with a pending error.
 * @exception PreferenceDatasetError when a source episode is corrupt.
 * @exception OSError when the index cannot be locked or written.
 */

int PreferenceDatasetBuilder::rebuild_index()
{
	Vec *observations;
	sp_val *checksums;
	sp_val *schemas;
	sp_val *exclusions;

	if (load_observations(this, &observations, &checksums, &schemas, &exclusions) < 0)
		return -1;

	return this->index->update(observations, true);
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

static int persist_artifacts(PreferenceDatasetBuilder *self,
			     const PreferenceBuildResult *result, const char *dataset_id)
{
	char *root = sp_path_div(self->store->root, "datasets", "preferences", NULL);
	Strv *paired_ids = Strv::create();
	Strv *unpaired_ids = Strv::create();
	size_t i;

	for (i = 0; i < result->all_paired->len; i++) {
		const PreferenceCandidate *item = static_cast<const PreferenceCandidate*>(result->all_paired->items[i]);
		char *path = sp_path_div(root, "paired", sp_cat(item->preference_id, ".json", NULL),
					 NULL);

		if (write_file(path, sp_cat(sft_dataset_canonical_bytes(
						    item->to_val()), "\n",
					    NULL)) < 0)
			return -1;

		paired_ids->push(item->preference_id);
	}

	for (i = 0; i < result->all_unpaired->len; i++) {
		const OutcomePreferenceSample *item = static_cast<const OutcomePreferenceSample*>(result->all_unpaired->items[i]);
		char *path = sp_path_div(root, "unpaired", sp_cat(item->sample_id, ".json", NULL),
					 NULL);

		if (write_file(path, sp_cat(sft_dataset_canonical_bytes(
						    item->to_val()), "\n",
					    NULL)) < 0)
			return -1;

		unpaired_ids->push(item->sample_id);
	}

	return write_file(sp_path_div(root, "manifests", sp_cat(dataset_id, ".json", NULL), NULL),
			  sp_cat(sft_dataset_canonical_bytes(spv_dict_of(
					 "schema_version",
					 spv_int(PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION),
					 "dataset_id", spv_str(dataset_id),
					 "paired", spv_from_strv(paired_ids->sorted()),
					 "unpaired", spv_from_strv(unpaired_ids->sorted()),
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
 * @param output_directory  Directory below which the dataset directory goes.
 * @param dry_run           Builds and validates without writing anything.
 * @param report_only       Same: nothing is written.
 * @param dataset_dir       Receives the dataset directory, NULL when nothing
 *                          was written; may be NULL.
 * @return The build result; NULL with a pending error.
 * @exception PreferenceDatasetError as PreferenceDatasetBuilder::build().
 * @exception OSError when a file cannot be written.
 */

PreferenceBuildResult *PreferenceDatasetBuilder::materialize(const char *output_directory,
								      bool dry_run,
								      bool report_only,
								      const char **dataset_dir)
{
	static const char *const splits[] = { "train", "validation", "test" };
	PreferenceBuildResult *result = this->build();
	PreferenceConfiguration *config = this->configuration;
	sp_val *logical;
	sp_val *checksums = spv_dict();
	sp_val *side_items = spv_list();
	sp_val *manifest;
	sp_val *item;
	Buf *side;
	const Vec *selected;
	const Vec *all_items;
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
			      "split", config->split->to_val(),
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
		Buf *content = Buf::create();
		char *name = sp_cat(splits[i], ".jsonl", NULL);
		char *text;

		for (j = 0; j < selected->len; j++) {
			const char *split;
			sp_val *record;

			if (paired) {
				split = ((const PreferenceCandidate *)selected->items[j])->split;
				record = (static_cast<const PreferenceCandidate*>(selected->items[j]))->trainer_record();
			} else {
				split = ((const OutcomePreferenceSample *)
					 selected->items[j])->split;
				record = (static_cast<const OutcomePreferenceSample*>(selected->items[j]))->trainer_record();
			}

			if (!sp_streq(split, splits[i]))
				continue;

			content->add(sft_dataset_canonical_bytes(record));
			content->addc('\n');
		}

		text = content->str();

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
			id = ((const PreferenceCandidate *)all_items->items[i])->preference_id;
			value = (static_cast<const PreferenceCandidate*>(all_items->items[i]))->to_val();
		} else {
			id = ((const OutcomePreferenceSample *)all_items->items[i])->sample_id;
			value = (static_cast<const OutcomePreferenceSample*>(all_items->items[i]))->to_val();
		}

		spv_append(side_items, spv_dict_of("id", spv_str(id), "value", value, NULL));
	}

	spv_sort(side_items, by_id, NULL);
	side = Buf::create();

	SPV_LIST_FOREACH(side_items, item) {
		side->add(sft_dataset_canonical_bytes(spv_get(item, "value")));
		side->addc('\n');
	}

	if (write_file(sp_path_div(directory, "sample-manifest.jsonl", NULL), side->str()) < 0)
		return NULL;

	spv_set_str(checksums, "sample-manifest.jsonl", sp_sha256_hex(side->str()));
	manifest = spv_dict_of(
		"dataset_id", spv_str(dataset_id),
		"schema_version", spv_int(PREFERENCE_DATASET_PREFERENCE_SCHEMA_VERSION),
		"profile", spv_str(config->profile),
		"source_training_store", spv_str(this->store->root),
		"source_episode_count", spv_int((int64_t)spv_len(result->source_checksums)),
		"outcome_policy_version", spv_int(this->outcome_policy->version),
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

	if (persist_artifacts(this, result, dataset_id) < 0)
		return NULL;

	if (dataset_dir)
		*dataset_dir = directory;

	return result;
}
