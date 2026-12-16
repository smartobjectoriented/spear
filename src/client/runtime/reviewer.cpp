/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Independent, context-isolated read-only code review orchestration.
 */

#include <time.h>

#include <client/runtime/reviewer.h>
#include <client/agent/integration/agent_context.h>
#include <client/agent/integration/agent_roles.h>
#include <client/agent/integration/agent_runtime.h>
#include <client/context/context_engine.h>
#include <client/evidence/agent_recording.h>
#include <client/evidence/diff_evidence.h>
#include <client/evidence/verification.h>
#include <client/exploration/progress_monitor.h>
#include <client/models/model_backend.h>
#include <client/runtime/budgets.h>
#include <client/runtime/cancellation.h>
#include <client/runtime/compaction.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <client/state/session_store.h>
#include <client/state/tracing.h>
#include <client/task/working_state.h>

static const char *const review_verdict_names[] = {
	"accept", /* REVIEW_VERDICT_ACCEPT */
	"repair_required", /* REVIEW_VERDICT_REPAIR_REQUIRED */
	"blocked", /* REVIEW_VERDICT_BLOCKED */
};
static_assert(REVIEW_VERDICT_ACCEPT == 0 && REVIEW_VERDICT_REPAIR_REQUIRED == 1 &&
	      REVIEW_VERDICT_BLOCKED == 2,
	      "the table follows the order of its enum");

static const char *const review_execution_status_names[] = {
	"completed", /* REVIEW_EXECUTION_STATUS_COMPLETED */
	"failed", /* REVIEW_EXECUTION_STATUS_FAILED */
	"cancelled", /* REVIEW_EXECUTION_STATUS_CANCELLED */
	"stalled", /* REVIEW_EXECUTION_STATUS_STALLED */
	"budget_exhausted", /* REVIEW_EXECUTION_STATUS_BUDGET_EXHAUSTED */
};
static_assert(REVIEW_EXECUTION_STATUS_COMPLETED == 0 &&
	      REVIEW_EXECUTION_STATUS_FAILED == 1 && REVIEW_EXECUTION_STATUS_CANCELLED == 2 &&
	      REVIEW_EXECUTION_STATUS_STALLED == 3 &&
	      REVIEW_EXECUTION_STATUS_BUDGET_EXHAUSTED == 4,
	      "the table follows the order of its enum");

static const char *const finding_severity_names[] = {
	"critical", /* FINDING_SEVERITY_CRITICAL */
	"high", /* FINDING_SEVERITY_HIGH */
	"medium", /* FINDING_SEVERITY_MEDIUM */
	"low", /* FINDING_SEVERITY_LOW */
};
static_assert(FINDING_SEVERITY_CRITICAL == 0 && FINDING_SEVERITY_HIGH == 1 &&
	      FINDING_SEVERITY_MEDIUM == 2 && FINDING_SEVERITY_LOW == 3,
	      "the table follows the order of its enum");

static const char *const finding_category_names[] = {
	"requirement_missing", /* FINDING_CATEGORY_REQUIREMENT_MISSING */
	"functional_regression", /* FINDING_CATEGORY_FUNCTIONAL_REGRESSION */
	"verification_gap", /* FINDING_CATEGORY_VERIFICATION_GAP */
	"test_gap", /* FINDING_CATEGORY_TEST_GAP */
	"unsafe_change", /* FINDING_CATEGORY_UNSAFE_CHANGE */
	"unrelated_change", /* FINDING_CATEGORY_UNRELATED_CHANGE */
	"project_rule_violation", /* FINDING_CATEGORY_PROJECT_RULE_VIOLATION */
	"incomplete_error_handling", /* FINDING_CATEGORY_INCOMPLETE_ERROR_HANDLING */
	"compatibility_issue", /* FINDING_CATEGORY_COMPATIBILITY_ISSUE */
	"security_issue", /* FINDING_CATEGORY_SECURITY_ISSUE */
	"maintainability_issue", /* FINDING_CATEGORY_MAINTAINABILITY_ISSUE */
};
static_assert(FINDING_CATEGORY_REQUIREMENT_MISSING == 0 &&
	      FINDING_CATEGORY_FUNCTIONAL_REGRESSION == 1 &&
	      FINDING_CATEGORY_VERIFICATION_GAP == 2 && FINDING_CATEGORY_TEST_GAP == 3 &&
	      FINDING_CATEGORY_UNSAFE_CHANGE == 4 && FINDING_CATEGORY_UNRELATED_CHANGE == 5 &&
	      FINDING_CATEGORY_PROJECT_RULE_VIOLATION == 6 &&
	      FINDING_CATEGORY_INCOMPLETE_ERROR_HANDLING == 7 &&
	      FINDING_CATEGORY_COMPATIBILITY_ISSUE == 8 && FINDING_CATEGORY_SECURITY_ISSUE == 9 &&
	      FINDING_CATEGORY_MAINTAINABILITY_ISSUE == 10,
	      "the table follows the order of its enum");

/** The text list fields of a result, in field order. */

static const char *const result_list_fields[] = {
	"requirement_coverage", "suspected_regressions", "unrelated_changes",
	"test_gaps", "security_concerns", "recommended_repairs",
	"evidence_references", "files_inspected",
};

/** Suffixes of the files whose change makes a task worth reviewing. */

static const char *const code_suffixes[] = {
	".py", ".c", ".h", ".cc", ".cpp", ".rs", ".go", ".java", ".js",
	".ts", ".tsx", ".jsx", ".rb", ".php", ".sh", ".toml", ".yaml", ".yml",
};

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary fixed point.
 */

static double monotonic_seconds(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Finds a name in a table of enum names.
 *
 * @param names  The table.
 * @param count  Its length.
 * @param text   Name looked up; may be NULL.
 * @return Its index, or -1.
 */

static int name_index(const char *const *names, size_t count, const char *text)
{
	size_t i;

	for (i = 0; i < count; i++)
		if (sp_streq(text, names[i]))
			return (int)i;

	return -1;
}

/**
 * @brief Gives the serialized name of a verdict.
 *
 * @param verdict  Review verdict.
 * @return "accept", "repair_required" or "blocked".
 */

const char *review_verdict_str(enum review_verdict verdict)
{
	if ((size_t)verdict >= SP_ARRAY_LEN(review_verdict_names))
		return NULL;

	return review_verdict_names[verdict];
}

/**
 * @brief Reads a verdict from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the verdict when the name is known.
 * @return true when the name is one of the verdicts.
 */

bool review_verdict_parse(const char *text, enum review_verdict *out)
{
	int i = name_index(review_verdict_names, SP_ARRAY_LEN(review_verdict_names), text);

	if (i < 0)
		return false;

	*out = (enum review_verdict)i;

	return true;
}

/**
 * @brief Gives the serialized name of an execution status.
 *
 * @param status  Review execution status.
 * @return The name used in results and traces, e.g. "completed".
 */

const char *review_execution_status_str(enum review_execution_status status)
{
	if ((size_t)status >= SP_ARRAY_LEN(review_execution_status_names))
		return NULL;

	return review_execution_status_names[status];
}

/**
 * @brief Reads an execution status from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the status when the name is known.
 * @return true when the name is one of the statuses.
 */

bool review_execution_status_parse(const char *text, enum review_execution_status *out)
{
	int i = name_index(review_execution_status_names,
			   SP_ARRAY_LEN(review_execution_status_names), text);

	if (i < 0)
		return false;

	*out = (enum review_execution_status)i;

	return true;
}

/**
 * @brief Gives the serialized name of a severity.
 *
 * @param severity  Finding severity.
 * @return "critical", "high", "medium" or "low".
 */

const char *finding_severity_str(enum finding_severity severity)
{
	if ((size_t)severity >= SP_ARRAY_LEN(finding_severity_names))
		return NULL;

	return finding_severity_names[severity];
}

/**
 * @brief Reads a severity from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the severity when the name is known.
 * @return true when the name is one of the severities.
 */

bool finding_severity_parse(const char *text, enum finding_severity *out)
{
	int i = name_index(finding_severity_names, SP_ARRAY_LEN(finding_severity_names), text);

	if (i < 0)
		return false;

	*out = (enum finding_severity)i;

	return true;
}

/**
 * @brief Gives the serialized name of a finding category.
 *
 * @param category  Finding category.
 * @return The name used in results, e.g. "verification_gap".
 */

const char *finding_category_str(enum finding_category category)
{
	if ((size_t)category >= SP_ARRAY_LEN(finding_category_names))
		return NULL;

	return finding_category_names[category];
}

/**
 * @brief Reads a finding category from its serialized name.
 *
 * @param text  Serialized name; may be NULL.
 * @param out   Receives the category when the name is known.
 * @return true when the name is one of the categories.
 */

bool finding_category_parse(const char *text, enum finding_category *out)
{
	int i = name_index(finding_category_names, SP_ARRAY_LEN(finding_category_names), text);

	if (i < 0)
		return false;

	*out = (enum finding_category)i;

	return true;
}

/**
 * @brief Creates a validated finding.
 *
 * @param severity               How serious it is.
 * @param category               What it is about.
 * @param description            What was found.
 * @param affected_path          File concerned; may be NULL.
 * @param symbol                 Symbol concerned; may be NULL.
 * @param requirement_reference  Requirement it is tied to; may be NULL.
 * @param evidence_reference     Evidence it cites; may be NULL.
 * @param confidence             Callers without a figure pass 0.5.
 * @param blocking               Whether it prevents acceptance.
 * @param suggested_remediation  What to do about it; may be NULL.
 * @return The finding; NULL with a pending error on failure.
 * @exception ValueError when the description is blank or the confidence is
 *            outside [0, 1].
 */

ReviewFinding *ReviewFinding::create(enum finding_severity severity,
					     enum finding_category category,
					     const char *description, const char *affected_path,
					     const char *symbol, const char *requirement_reference,
					     const char *evidence_reference, double confidence,
					     bool blocking, const char *suggested_remediation)
{
	ReviewFinding *self;

	if (sp_empty(sp_strip(sp_or(description, ""))))
		return static_cast<ReviewFinding*>(sp_raise(&ValueError, "review finding description cannot be empty"));

	if (!(0 <= confidence && confidence <= 1))
		return static_cast<ReviewFinding*>(sp_raise(&ValueError,
				"review finding confidence must be between zero and one"));

	self = SP_NEW(ReviewFinding);
	self->severity = severity;
	self->category = category;
	self->description = description;
	self->affected_path = affected_path;
	self->symbol = symbol;
	self->requirement_reference = requirement_reference;
	self->evidence_reference = evidence_reference;
	self->confidence = confidence;
	self->blocking = blocking;
	self->suggested_remediation = suggested_remediation;

	return self;
}

/**
 * @brief Renders a finding as a dict.
 *
 * @return A dict with one entry per field, in field order; severity and
 *         category are their serialized names.
 */

sp_val *ReviewFinding::to_val() const
{
	return spv_dict_of(
		"severity", spv_str(finding_severity_str(this->severity)),
		"category", spv_str(finding_category_str(this->category)),
		"description", spv_str(this->description),
		"affected_path", spv_str(this->affected_path),
		"symbol", spv_str(this->symbol),
		"requirement_reference", spv_str(this->requirement_reference),
		"evidence_reference", spv_str(this->evidence_reference),
		"confidence", spv_float(this->confidence),
		"blocking", spv_bool(this->blocking),
		"suggested_remediation", spv_str(this->suggested_remediation), NULL);
}

/**
 * @brief Makes a new review identifier.
 *
 * @return "review_" followed by 32 random hexadecimal digits.
 */

char *reviewer_new_review_id(void)
{
	return sp_cat("review_", sp_uuid4_hex(), NULL);
}

/**
 * @brief Copies an optional list of strings.
 *
 * @param v  List, or NULL.
 * @return A copy; an empty list for NULL.
 */

static Strv *strv_or_empty(const Strv *v)
{
	return v ? v->copy() : Strv::create();
}

/**
 * @brief Creates a validated review request.
 *
 * Without an explicit key, one review is kept per mutation generation.
 *
 * @param parent_task_id       Task whose change is reviewed.
 * @param original_objective   What the task was asked.
 * @param mutation_generation  Generation of the change under review.
 * @param diff                 Grounded diff of the change.
 * @param opts                 Optional fields; NULL means the defaults.
 * @return The request; NULL with a pending error on failure.
 * @exception ValueError when the parent task is empty, the objective blank,
 *            the generation negative, or a budget not positive.
 */

ReviewRequest *ReviewRequest::create(const char *parent_task_id,
					     const char *original_objective,
					     int64_t mutation_generation,
					     DiffEvidence *diff,
					     const struct review_request_opts *opts)
{
	static const struct review_request_opts defaults = REVIEW_REQUEST_OPTS_DEFAULT;
	ReviewRequest *self = SP_NEW(ReviewRequest);
	int64_t smallest;

	if (!opts)
		opts = &defaults;

	self->parent_task_id = parent_task_id;
	self->original_objective = original_objective;
	self->mutation_generation = mutation_generation;
	self->diff = diff;
	self->user_constraints = strv_or_empty(opts->user_constraints);
	self->acceptance_criteria = strv_or_empty(opts->acceptance_criteria);
	self->project_rules = strv_or_empty(opts->project_rules);
	self->modified_files = strv_or_empty(opts->modified_files);
	self->created_files = strv_or_empty(opts->created_files);
	self->deleted_files = strv_or_empty(opts->deleted_files);
	self->verification_status = opts->verification_status
				  ? opts->verification_status
				  : completion_verification_status_str(
					  COMPLETION_VERIFICATION_STATUS_UNVERIFIED);
	self->verification_evidence = opts->verification_evidence ? opts->verification_evidence
								  : spv_list();
	self->project_bench_evidence = opts->project_bench_evidence
				     ? opts->project_bench_evidence : spv_list();
	self->unresolved_failures = opts->unresolved_failures ? opts->unresolved_failures
							      : spv_list();
	self->checkpoint_id = opts->checkpoint_id;
	self->checkpoint_status = opts->checkpoint_status;
	self->result_references = strv_or_empty(opts->result_references);
	self->exploration_findings = opts->exploration_findings ? opts->exploration_findings
								: spv_list();
	self->max_model_turns = opts->max_model_turns;
	self->max_tool_calls = opts->max_tool_calls;
	self->context_limit = opts->context_limit;
	self->review_id = opts->review_id ? opts->review_id : reviewer_new_review_id();
	self->deduplication_key = opts->deduplication_key;

	if (sp_empty(parent_task_id) || sp_empty(sp_strip(sp_or(original_objective, ""))))
		return static_cast<ReviewRequest*>(sp_raise(&ValueError, "review requires parent task and objective"));

	if (mutation_generation < 0)
		return static_cast<ReviewRequest*>(sp_raise(&ValueError, "review mutation generation cannot be negative"));

	smallest = self->max_model_turns;
	if (self->max_tool_calls < smallest)
		smallest = self->max_tool_calls;
	if (self->context_limit < smallest)
		smallest = self->context_limit;

	if (smallest < 1)
		return static_cast<ReviewRequest*>(sp_raise(&ValueError, "review budgets must be positive"));

	/*
	 * One review per mutation generation by default: reviewing the same
	 * unchanged code twice would spend a child agent to learn nothing.
	 */

	if (!self->deduplication_key)
		self->deduplication_key = sp_fmt("review_generation_%lld",
						 (long long)mutation_generation);

	return self;
}

/**
 * @brief Lists the files the change touched.
 *
 * @return Modified, created, then deleted files, each once.
 */

Strv *ReviewRequest::changed_files() const
{
	Strv *all = this->modified_files->copy();

	all->extend(this->created_files);
	all->extend(this->deleted_files);

	return Strv::unique(all);
}

/**
 * @brief Renders what the reviewer is shown: requirements and evidence.
 *
 * The parent's conversation is deliberately absent, which is what makes the
 * review independent.
 *
 * @return A dict with the objective, constraints, criteria, files, diff,
 *         verification and bench evidence, failures, checkpoint, references,
 *         exploration findings and review budget.
 */

sp_val *ReviewRequest::context_payload() const
{
	/*
	 * The parent's conversation is deliberately absent: the reviewer judges
	 * the diff against the stated requirements, not the story of how it came
	 * about, which is what makes the review independent.
	 */

	return spv_dict_of(
		"review_id", spv_str(this->review_id),
		"objective", spv_str(this->original_objective),
		"constraints", spv_from_strv(this->user_constraints),
		"acceptance_criteria", spv_from_strv(this->acceptance_criteria),
		"mutation_generation", spv_int(this->mutation_generation),
		"changed_files", spv_from_strv(this->changed_files()),
		"created_files", spv_from_strv(this->created_files),
		"deleted_files", spv_from_strv(this->deleted_files),
		"diff", this->diff->to_val(true),
		"verification_status", spv_str(this->verification_status),
		"verification_evidence", this->verification_evidence,
		"project_bench_evidence", this->project_bench_evidence,
		"unresolved_failures", this->unresolved_failures,
		"checkpoint", spv_dict_of("id", spv_str(this->checkpoint_id),
					  "status", spv_str(this->checkpoint_status), NULL),
		"result_references", spv_from_strv(this->result_references),
		"exploration_findings", this->exploration_findings,
		"review_budget", spv_dict_of("model_turns", spv_int(this->max_model_turns),
					     "tool_calls", spv_int(this->max_tool_calls),
					     "context_limit", spv_int(this->context_limit), NULL),
		NULL);
}

/**
 * @brief Creates a result with its lists empty.
 *
 * The assessment starts empty, the counters at zero, the terminal reason
 * reads "completed" and there is no diff reference; the caller fills the
 * other fields.
 *
 * @param review_id            Identifier of the request answered.
 * @param parent_task_id       Task whose change was reviewed.
 * @param child_task_id        Task the reviewer ran as.
 * @param child_session_id     Session of the reviewer; may be NULL.
 * @param deduplication_key    Key under which the parent keeps the result.
 * @param mutation_generation  Generation reviewed.
 * @param status               How the reviewer ended.
 * @param verdict              What it concluded.
 * @param confidence           Confidence in the verdict.
 * @return The result.
 */

ReviewResult *ReviewResult::create(const char *review_id, const char *parent_task_id,
					   const char *child_task_id, const char *child_session_id,
					   const char *deduplication_key,
					   int64_t mutation_generation,
					   enum review_execution_status status,
					   enum review_verdict verdict, double confidence)
{
	ReviewResult *self = SP_NEW(ReviewResult);

	self->review_id = review_id;
	self->parent_task_id = parent_task_id;
	self->child_task_id = child_task_id;
	self->child_session_id = child_session_id;
	self->deduplication_key = deduplication_key;
	self->mutation_generation = mutation_generation;
	self->status = status;
	self->verdict = verdict;
	self->confidence = confidence;
	self->blocking_findings = Vec::create();
	self->non_blocking_findings = Vec::create();
	self->requirement_coverage = Strv::create();
	self->verification_assessment = "";
	self->suspected_regressions = Strv::create();
	self->unrelated_changes = Strv::create();
	self->test_gaps = Strv::create();
	self->security_concerns = Strv::create();
	self->recommended_repairs = Strv::create();
	self->evidence_references = Strv::create();
	self->files_inspected = Strv::create();
	self->terminal_reason = "completed";

	return self;
}

/**
 * @brief Renders a list of findings.
 *
 * @param findings  ReviewFinding * items.
 * @return A list of finding dicts.
 */

static sp_val *findings_to_val(const Vec *findings)
{
	sp_val *list = spv_list();
	size_t i;

	for (i = 0; i < findings->len; i++)
		spv_append(list, SP_VEC_AT(ReviewFinding, findings,
								 i)->to_val());

	return list;
}

/**
 * @brief Renders a result as the dict kept on the parent and persisted.
 *
 * @return A dict with one entry per field, in field order; enums are their
 *         serialized names and findings are dicts.
 */

sp_val *ReviewResult::to_val() const
{
	return spv_dict_of(
		"review_id", spv_str(this->review_id),
		"parent_task_id", spv_str(this->parent_task_id),
		"child_task_id", spv_str(this->child_task_id),
		"child_session_id", spv_str(this->child_session_id),
		"deduplication_key", spv_str(this->deduplication_key),
		"mutation_generation", spv_int(this->mutation_generation),
		"status", spv_str(review_execution_status_str(this->status)),
		"verdict", spv_str(review_verdict_str(this->verdict)),
		"confidence", spv_float(this->confidence),
		"blocking_findings", findings_to_val(this->blocking_findings),
		"non_blocking_findings", findings_to_val(this->non_blocking_findings),
		"requirement_coverage", spv_from_strv(this->requirement_coverage),
		"verification_assessment", spv_str(this->verification_assessment),
		"suspected_regressions", spv_from_strv(this->suspected_regressions),
		"unrelated_changes", spv_from_strv(this->unrelated_changes),
		"test_gaps", spv_from_strv(this->test_gaps),
		"security_concerns", spv_from_strv(this->security_concerns),
		"recommended_repairs", spv_from_strv(this->recommended_repairs),
		"evidence_references", spv_from_strv(this->evidence_references),
		"files_inspected", spv_from_strv(this->files_inspected),
		"model_calls", spv_int(this->model_calls),
		"tool_calls", spv_int(this->tool_calls),
		"terminal_reason", spv_str(this->terminal_reason),
		"diff_reference", spv_str(this->diff_reference), NULL);
}

/**
 * @brief Names the type of a decoded JSON value in the wording of type errors.
 *
 * @param v  Any decoded value.
 * @return The type name, e.g. "NoneType" or "dict".
 */

static const char *type_name(const sp_val *v)
{
	switch (spv_kind(v)) {
	case SPV_NONE:
		return "NoneType";
	case SPV_BOOL:
		return "bool";
	case SPV_INT:
		return "int";
	case SPV_FLOAT:
		return "float";
	case SPV_STR:
		return "str";
	case SPV_LIST:
		return "list";
	case SPV_DICT:
		return "dict";
	default:
		return "object";
	}
}

/**
 * @brief Converts a model-supplied value to a float as a float() conversion does.
 *
 * @param v    Value to convert.
 * @param out  Receives the number.
 * @return 0, or -1 with a pending error.
 * @exception ValueError when a string does not hold a number.
 * @exception TypeError when the value is neither a number nor a string.
 */

static int to_float(const sp_val *v, double *out)
{
	switch (spv_kind(v)) {
	case SPV_BOOL:
	case SPV_INT:
	case SPV_FLOAT:
		*out = spv_as_float(v, 0);

		return 0;
	case SPV_STR:
		if (sp_parse_float(spv_as_str(v), out))
			return 0;

		return SP_RAISE_INT(&ValueError, "could not convert string to float: %s",
				    sp_repr(spv_as_str(v)));
	default:
		return SP_RAISE_INT(&TypeError,
				    "float() argument must be a string or a real number, not '%s'",
				    type_name(v));
	}
}

/**
 * @brief Reads a key's value as text when it is truthy.
 *
 * @param raw  Dict read.
 * @param key  Key.
 * @return The text, NULL when the value is absent or falsy.
 */

static const char *truthy_text(const sp_val *raw, const char *key)
{
	const sp_val *value = spv_get(raw, key);

	return spv_truthy(value) ? spv_to_str(value) : NULL;
}

/**
 * @brief Builds a finding from model output, or from a stored result.
 *
 * Deserialization restores the blocking split the validator decided: the two
 * stored lists already say which a finding belongs to.
 *
 * @param raw              Value read.
 * @param forced           Whether the blocking flag is imposed.
 * @param forced_blocking  The flag imposed when forced is true.
 * @return The finding; NULL with a pending error.
 * @exception ValueError when raw is not a dict, an enum name is unknown, the
 *            confidence is not a number in [0, 1] or the description is blank.
 * @exception KeyError when the category or the description is missing.
 * @exception TypeError when the confidence is neither a number nor a string.
 */

static ReviewFinding *finding(const sp_val *raw, bool forced, bool forced_blocking)
{
	enum finding_severity severity;
	enum finding_category category;
	const char *text;
	double confidence = 0.5;
	bool blocking;

	if (!spv_is_dict(raw))
		return static_cast<ReviewFinding*>(sp_raise(&ValueError, "review finding must be an object"));

	text = sp_lower(spv_has(raw, "severity") ? spv_to_str(spv_get(raw, "severity"))
						: "medium");
	if (!finding_severity_parse(text, &severity))
		return static_cast<ReviewFinding*>(sp_raise(&ValueError, "%s is not a valid FindingSeverity", sp_repr(text)));

	if (!spv_has(raw, "category"))
		return static_cast<ReviewFinding*>(sp_raise(&KeyError, "'category'"));

	text = sp_lower(spv_to_str(spv_get(raw, "category")));
	if (!finding_category_parse(text, &category))
		return static_cast<ReviewFinding*>(sp_raise(&ValueError, "%s is not a valid FindingCategory", sp_repr(text)));

	if (!spv_has(raw, "description"))
		return static_cast<ReviewFinding*>(sp_raise(&KeyError, "'description'"));

	if (spv_has(raw, "confidence") && to_float(spv_get(raw, "confidence"), &confidence) < 0)
		return NULL;

	blocking = forced ? forced_blocking : spv_truthy(spv_get(raw, "blocking"));

	return ReviewFinding::create(severity, category, spv_to_str(spv_get(raw, "description")),
				  truthy_text(raw, "affected_path"), truthy_text(raw, "symbol"),
				  truthy_text(raw, "requirement_reference"),
				  truthy_text(raw, "evidence_reference"), confidence, blocking,
				  truthy_text(raw, "suggested_remediation"));
}

/**
 * @brief Coerces a model-supplied list to bounded strings.
 *
 * Items whose text is blank are dropped; anything but a list gives nothing.
 *
 * @param value  Value supplied, or NULL.
 * @return The strings, each at most 1000 characters.
 */

static Strv *strings(const sp_val *value)
{
	Strv *result = Strv::create();
	sp_val *item;

	if (!spv_is_list(value))
		return result;

	SPV_LIST_FOREACH(value, item) {
		const char *text = spv_to_str(item);

		if (!sp_empty(sp_strip(text)))
			result->push(sp_cpslice(text, 0, 1000));
	}

	return result;
}

/**
 * @brief Reads one stored list of findings.
 *
 * Iterating a non-empty string or dict yields texts, which are not findings.
 *
 * @param raw              Stored result.
 * @param key              List field.
 * @param forced_blocking  Blocking flag every finding of the list gets.
 * @return ReviewFinding * items; NULL with a pending error.
 * @exception TypeError when the field cannot be iterated.
 * @exception ValueError, KeyError as finding().
 */

static Vec *stored_findings(const sp_val *raw, const char *key, bool forced_blocking)
{
	Vec *result = Vec::create();
	const sp_val *value;
	sp_val *item;

	if (!spv_has(raw, key))
		return result;

	value = spv_get(raw, key);

	switch (spv_kind(value)) {
	case SPV_LIST:
		SPV_LIST_FOREACH(value, item) {
			ReviewFinding *found = finding(item, true, forced_blocking);

			if (!found)
				return NULL;

			result->push(found);
		}

		return result;
	case SPV_STR:
	case SPV_DICT:
		if (spv_len(value))
			return static_cast<Vec*>(sp_raise(&ValueError, "review finding must be an object"));

		return result;
	default:
		return static_cast<Vec*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(value)));
	}
}

/**
 * @brief Joins quoted names as an argument-count error lists them.
 *
 * @param names  Names to list.
 * @return "'a'", "'a' and 'b'", or "'a', 'b', and 'c'".
 */

static char *quoted_list(const Strv *names)
{
	Strv *quoted = Strv::create();
	const char *last;
	size_t i;

	for (i = 0; i < names->len; i++)
		quoted->push(sp_fmt("'%s'", names->items[i]));

	if (quoted->len < 2)
		return sp_join("", quoted);

	last = quoted->pop(-1);

	if (quoted->len == 1)
		return sp_fmt("%s and %s", quoted->items[0], last);

	return sp_fmt("%s, and %s", sp_join(", ", quoted), last);
}

/**
 * @brief Checks that a stored result names exactly the fields a result has.
 *
 * @param raw  Stored result.
 * @return 0, or -1 with a pending error.
 * @exception TypeError for an unknown field or a missing required one.
 */

static int check_result_fields(const sp_val *raw)
{
	static const char *const required[] = {
		"review_id", "parent_task_id", "child_task_id", "child_session_id",
		"deduplication_key", "mutation_generation", "status", "verdict", "confidence",
	};
	static const char *const optional[] = {
		"blocking_findings", "non_blocking_findings", "verification_assessment",
		"model_calls", "tool_calls", "terminal_reason", "diff_reference",
	};
	Strv *keys = spv_keys(raw), *missing = Strv::create();
	size_t i, k;

	for (k = 0; k < keys->len; k++) {
		bool known = false;

		for (i = 0; i < SP_ARRAY_LEN(required); i++)
			known = known || sp_streq(keys->items[k], required[i]);

		for (i = 0; i < SP_ARRAY_LEN(optional); i++)
			known = known || sp_streq(keys->items[k], optional[i]);

		for (i = 0; i < SP_ARRAY_LEN(result_list_fields); i++)
			known = known || sp_streq(keys->items[k], result_list_fields[i]);

		if (!known)
			return SP_RAISE_INT(&TypeError, "ReviewResult.__init__() got an unexpected "
					    "keyword argument %s", sp_repr(keys->items[k]));
	}

	for (i = 0; i < SP_ARRAY_LEN(required); i++)
		if (!spv_has(raw, required[i]))
			missing->push(required[i]);

	if (missing->len)
		return SP_RAISE_INT(&TypeError,
				    "ReviewResult.__init__() missing %zu required positional "
				    "argument%s: %s", missing->len, missing->len == 1 ? "" : "s",
				    quoted_list(missing));

	return 0;
}

/**
 * @brief Reads a result back from its dict.
 *
 * The two finding lists restore the blocking split the validator decided.
 *
 * @param raw  Dict written by ReviewResult::to_val().
 * @return The result; NULL with a pending error on failure.
 * @exception KeyError when the status, the verdict or a finding's category or
 *            description is missing.
 * @exception ValueError when an enum name is unknown or a finding is invalid.
 * @exception TypeError when a required field is missing or an unknown one is
 *            present.
 */

ReviewResult *ReviewResult::from_val(const sp_val *raw)
{
	Strv **lists[SP_ARRAY_LEN(result_list_fields)];
	enum review_execution_status status;
	Vec *blocking, *non_blocking;
	ReviewResult *self;
	enum review_verdict verdict;
	const char *text;
	size_t i;

	if (!spv_has(raw, "status"))
		return static_cast<ReviewResult*>(sp_raise(&KeyError, "'status'"));

	text = spv_to_str(spv_get(raw, "status"));
	if (!review_execution_status_parse(text, &status))
		return static_cast<ReviewResult*>(sp_raise(&ValueError, "%s is not a valid ReviewExecutionStatus",
				sp_repr(text)));

	if (!spv_has(raw, "verdict"))
		return static_cast<ReviewResult*>(sp_raise(&KeyError, "'verdict'"));

	text = spv_to_str(spv_get(raw, "verdict"));
	if (!review_verdict_parse(text, &verdict))
		return static_cast<ReviewResult*>(sp_raise(&ValueError, "%s is not a valid ReviewVerdict", sp_repr(text)));

	blocking = stored_findings(raw, "blocking_findings", true);
	if (!blocking)
		return NULL;

	non_blocking = stored_findings(raw, "non_blocking_findings", false);
	if (!non_blocking)
		return NULL;

	if (check_result_fields(raw) < 0)
		return NULL;

	self = ReviewResult::create(spv_str_or(spv_get(raw, "review_id"), NULL),
				 spv_str_or(spv_get(raw, "parent_task_id"), NULL),
				 spv_str_or(spv_get(raw, "child_task_id"), NULL),
				 spv_str_or(spv_get(raw, "child_session_id"), NULL),
				 spv_str_or(spv_get(raw, "deduplication_key"), NULL),
				 spv_get_int(raw, "mutation_generation", 0), status, verdict,
				 spv_get_float(raw, "confidence", 0));
	self->blocking_findings = blocking;
	self->non_blocking_findings = non_blocking;

	lists[0] = &self->requirement_coverage;
	lists[1] = &self->suspected_regressions;
	lists[2] = &self->unrelated_changes;
	lists[3] = &self->test_gaps;
	lists[4] = &self->security_concerns;
	lists[5] = &self->recommended_repairs;
	lists[6] = &self->evidence_references;
	lists[7] = &self->files_inspected;

	for (i = 0; i < SP_ARRAY_LEN(result_list_fields); i++)
		*lists[i] = strings(spv_get(raw, result_list_fields[i]));

	if (spv_has(raw, "verification_assessment"))
		self->verification_assessment = spv_str_or(spv_get(raw, "verification_assessment"),
							   NULL);

	self->model_calls = spv_get_int(raw, "model_calls", 0);
	self->tool_calls = spv_get_int(raw, "tool_calls", 0);

	if (spv_has(raw, "terminal_reason"))
		self->terminal_reason = spv_str_or(spv_get(raw, "terminal_reason"), NULL);

	self->diff_reference = spv_str_or(spv_get(raw, "diff_reference"), NULL);

	return self;
}

/**
 * @brief Builds the context item that shows the review to the parent.
 *
 * Findings and repairs only; the reviewer's transcript never reaches the
 * parent.
 *
 * @return A protected retrieved-context item whose payload is capped.
 */

ContextItem *ReviewResult::repair_context_item() const
{
	ContextItem *item = ContextItem::create();
	sp_val *feedback;
	char *text;

	feedback = spv_dict_of(
		"review_id", spv_str(this->review_id),
		"mutation_generation", spv_int(this->mutation_generation),
		"verdict", spv_str(review_verdict_str(this->verdict)),
		"blocking_findings", findings_to_val(this->blocking_findings),
		"recommended_repairs", spv_from_strv(this->recommended_repairs),
		"evidence_references", spv_from_strv(this->evidence_references), NULL);

	text = sp_json_dumps_ex(feedback, SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1);

	item->item_id = sp_fmt("review-feedback:%s", this->review_id);
	item->layer = CONTEXT_LAYER_RETRIEVED_CONTEXT;
	item->source = sp_fmt("reviewer:%s", this->review_id);
	item->content = sp_cat("Independent review feedback (structured; no reviewer transcript):\n",
			       sp_cpslice(text, 0, 12000), NULL);
	item->priority = 92;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = true;
	item->inclusion_reason = "current-generation independent review feedback";

	return item;
}

/**
 * @brief Builds a review decision.
 *
 * @param should_review  Whether to review.
 * @param reason         Why.
 * @return The decision.
 */

static struct review_decision *review_decision_new(bool should_review, const char *reason)
{
	struct review_decision *self = SP_NEW(struct review_decision);

	self->should_review = should_review;
	self->reason = reason;

	return self;
}

/**
 * @brief Creates the review policy.
 *
 * @return The policy; it holds no state.
 */

ReviewPolicy *ReviewPolicy::create()
{
	return SP_NEW(ReviewPolicy);
}

/**
 * @brief Decides whether a task's changes warrant an independent review.
 *
 * A change is reviewed when it spans files, was given criteria to meet,
 * touched code, or had a project bench run against it.
 *
 * @param state  Working state of the task.
 * @return The decision.
 */

struct review_decision *ReviewPolicy::decide(const WorkingState *state) const
{
	Set *changed;
	Strv *paths;
	bool code = false, bench = false;
	size_t i, j;

	if (state->mutation_generation == 0)
		return review_decision_new(false, "no grounded mutation");

	changed = state->modified_files->union_(state->created_files)->union_(
			       state->deleted_files);
	paths = Set::items(changed);

	for (i = 0; i < paths->len && !code; i++) {
		const char *lowered = sp_lower(paths->items[i]);

		for (j = 0; j < SP_ARRAY_LEN(code_suffixes) && !code; j++)
			code = sp_endswith(lowered, code_suffixes[j]);
	}

	for (i = 0; i < state->verifications->len && !bench; i++)
		bench = SP_VEC_AT(VerificationRecord, state->verifications,
				  i)->project_bench;

	/*
	 * Any one of these makes the change consequential enough to review: it
	 * spans files, it was given criteria to meet, it touched code, or a
	 * project bench ran against it.
	 */

	if (Set::len(changed) > 1 || state->acceptance_criteria->len || code || bench)
		return review_decision_new(true, "mutating coding/risk-bearing task");

	return review_decision_new(false, "trivial non-code single-file mutation");
}

/**
 * @brief Tells whether the task may complete.
 *
 * A reviewable task completes only once verified and accepted.
 *
 * @param state         Working state of the task.
 * @param verification  Completion evaluation of the current generation.
 * @return true when no review is due or the current one accepted verified work.
 */

bool ReviewPolicy::completion_allowed(const WorkingState *state,
				      const CompletionEvaluation *verification) const
{
	if (!this->decide(state)->should_review)
		return true;

	return verification->status == COMPLETION_VERIFICATION_STATUS_VERIFIED &&
	       state->current_review_accepted();
}

/**
 * @brief Creates a repair policy.
 *
 * @param maximum_cycles  Repair cycles allowed; callers without a preference
 *                        pass 1.
 * @return The policy; NULL with a pending error on failure.
 * @exception ValueError when maximum_cycles is negative.
 */

ReviewRepairPolicy *ReviewRepairPolicy::create(int64_t maximum_cycles)
{
	ReviewRepairPolicy *self;

	if (maximum_cycles < 0)
		return static_cast<ReviewRepairPolicy*>(sp_raise(&ValueError, "maximum repair cycles cannot be negative"));

	self = SP_NEW(ReviewRepairPolicy);
	self->maximum_cycles = maximum_cycles;

	return self;
}

/**
 * @brief Tells whether a review result may start another repair cycle.
 *
 * @param completed_cycles  Repair cycles already run.
 * @param result            Review result at hand.
 * @return true when repairs are required and cycles remain.
 */

bool ReviewRepairPolicy::allows(int64_t completed_cycles, const ReviewResult *result) const
{
	return result->verdict == REVIEW_VERDICT_REPAIR_REQUIRED &&
	       completed_cycles < this->maximum_cycles;
}

/**
 * @brief Creates a review service.
 *
 * @param runtime                      Runtime the child runs on.
 * @param role                         Role specification; NULL takes the
 *                                     reviewer defaults.
 * @param child_session_factory        Opens the child's session; may be NULL.
 * @param child_session_factory_ctx    Passed to the factory.
 * @param model_override_resolver      Resolves the role's model override; may
 *                                     be NULL.
 * @param model_override_resolver_ctx  Passed to the resolver.
 * @return The service.
 */

ReviewService *ReviewService::create(AgentRuntime *runtime,
					     AgentRoleSpec *role,
					     reviewer_child_session_factory_fn child_session_factory,
					     void *child_session_factory_ctx,
					     reviewer_model_override_resolver_fn model_override_resolver,
					     void *model_override_resolver_ctx)
{
	ReviewService *self = SP_NEW(ReviewService);

	self->runtime = runtime ? runtime : AgentRuntime::create();
	self->role = role ? role : agent_roles_reviewer_role(NULL);
	self->child_session_factory = child_session_factory;
	self->child_session_factory_ctx = child_session_factory_ctx;
	self->model_override_resolver = model_override_resolver;
	self->model_override_resolver_ctx = model_override_resolver_ctx;

	return self;
}

/**
 * @brief Cancels only the review currently running, never the parent.
 *
 * May be called from another thread than the one reviewing.
 *
 * @param reason  Why; NULL means "Reviewer cancelled".
 * @return true when a running review was cancelled by this call.
 */

bool ReviewService::cancel_active(const char *reason)
{
	CancellationSource *source = this->active_cancellation;

	if (!source)
		return false;

	return source->cancel(reason ? reason : "Reviewer cancelled",
					  CANCELLATION_SCOPE_TASK);
}

/**
 * @brief Finds a completed review the parent already holds under a key.
 *
 * Only a completed review is reusable: a failed or cancelled one never
 * examined the code, so it must not stand in for a review of it.
 *
 * @param parent  Runtime context of the parent task.
 * @param key     Deduplication key.
 * @param out     Receives the result, NULL when there is none.
 * @return 0, or -1 with a pending error when the stored result is malformed.
 */

static int existing_result(const AgentContext *parent, const char *key,
			   ReviewResult **out)
{
	const char *completed = review_execution_status_str(REVIEW_EXECUTION_STATUS_COMPLETED);
	sp_val *raw;

	*out = NULL;

	SPV_LIST_FOREACH(parent->review_results, raw) {
		if (spv_eq(spv_get(raw, "deduplication_key"), spv_str(key)) &&
		    spv_eq(spv_get(raw, "status"), spv_str(completed))) {
			*out = ReviewResult::from_val(raw);

			return *out ? 0 : -1;
		}
	}

	return 0;
}

/**
 * @brief Builds and validates one context item of the reviewer.
 *
 * @param item_id           Identifier.
 * @param layer             Layer.
 * @param source            Where it comes from.
 * @param content           Text.
 * @param priority          Eviction priority.
 * @param inclusion_reason  Why it is shown.
 * @param truncatable       Whether its text may be cut.
 * @return The protected, current item; NULL with a pending error when it is
 *         not valid.
 */

static ContextItem *child_item(const char *item_id, enum context_layer layer,
				       const char *source, const char *content, int64_t priority,
				       const char *inclusion_reason, bool truncatable)
{
	ContextItem *item = ContextItem::create();

	item->item_id = item_id;
	item->layer = layer;
	item->source = source;
	item->content = content;
	item->priority = priority;
	item->freshness = FRESHNESS_CURRENT;
	item->protected_ = true;
	item->inclusion_reason = inclusion_reason;
	item->truncatable = truncatable;

	if (item->validate() < 0)
		return NULL;

	return item;
}

/**
 * @brief Assembles what the reviewer is shown: its role, the project rules
 *        and the grounded evidence.
 *
 * @param self     Service.
 * @param request  Review asked for.
 * @return ContextItem * items; NULL with a pending error.
 */

static Vec *context_items(ReviewService *self,
				    const ReviewRequest *request)
{
	Vec *items = Vec::create();
	ContextItem *item;
	size_t i;

	item = child_item(sp_fmt("reviewer-role:%s", request->review_id),
			  CONTEXT_LAYER_SYSTEM_RULES, "agent_role:reviewer",
			  self->role->prompt_addition, 100,
			  "enforce independent read-only reviewer role", false);
	if (!item)
		return NULL;

	items->push(item);

	for (i = 0; i < request->project_rules->len; i++) {
		item = child_item(sp_fmt("review-project-rule:%s:%zu", request->review_id, i),
				  CONTEXT_LAYER_PROJECT_RULES, "review_request",
				  request->project_rules->items[i], 96,
				  "project rule relevant to independent review", false);
		if (!item)
			return NULL;

		items->push(item);
	}

	item = child_item(sp_fmt("review-evidence:%s", request->review_id),
			  CONTEXT_LAYER_TOOL_EVIDENCE, "grounded_review_request",
			  sp_json_dumps_ex(request->context_payload(),
					   SP_JSON_UNICODE | SP_JSON_SORT_KEYS, -1),
			  95, "authoritative requirements, diff, and verification evidence", true);
	if (!item)
		return NULL;

	items->push(item);

	return items;
}

/**
 * @brief Tells how the reviewer ended, from the most specific reason to
 *        plain success.
 *
 * @param result  Result of the reviewer's run.
 * @return The execution status.
 */

static enum review_execution_status execution_status(const AgentResult *result)
{
	switch (result->terminal_reason) {
	case RUNTIME_TERMINAL_REASON_INTERRUPTED:
		return REVIEW_EXECUTION_STATUS_CANCELLED;
	case RUNTIME_TERMINAL_REASON_STALLED:
		return REVIEW_EXECUTION_STATUS_STALLED;
	case RUNTIME_TERMINAL_REASON_ROUND_BUDGET_EXHAUSTED:
	case RUNTIME_TERMINAL_REASON_TOOL_BUDGET_EXHAUSTED:
	case RUNTIME_TERMINAL_REASON_BUDGET_EXHAUSTED:
		return REVIEW_EXECUTION_STATUS_BUDGET_EXHAUSTED;
	default:
		break;
	}

	if (result->terminal_status == TERMINAL_STATUS_COMPLETED)
		return REVIEW_EXECUTION_STATUS_COMPLETED;

	return REVIEW_EXECUTION_STATUS_FAILED;
}

/**
 * @brief Reads the reviewer's JSON verdict, fenced or bare.
 *
 * @param text  Final response of the reviewer; may be NULL.
 * @return The dict; NULL when the answer is neither a fenced nor a bare
 *         JSON object.
 */

static sp_val *parse_json(const char *text)
{
	char *value = sp_strip(sp_or(text, ""));
	const char *fenced;
	sp_val *parsed;

	fenced = Match::group(Re::search_p("```(?:json)?\\s*(\\{.*\\})\\s*```", SP_RE_S, value),
				1);
	parsed = sp_json_loads(fenced ? fenced : value);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	return spv_is_dict(parsed) ? parsed : NULL;
}

/**
 * @brief Creates a result carrying what every built result shares.
 *
 * The files inspected are the files the reviewer itself read.
 *
 * @param request  Review asked for.
 * @param child    Runtime context of the reviewer.
 * @param runtime  Result of its run.
 * @param status   How the reviewer ended.
 * @param verdict  Verdict recorded.
 * @param confidence  Confidence recorded.
 * @return The result.
 */

static ReviewResult *base_result(const ReviewRequest *request,
					 const AgentContext *child,
					 const AgentResult *runtime,
					 enum review_execution_status status,
					 enum review_verdict verdict, double confidence)
{
	ReviewResult *result;

	result = ReviewResult::create(request->review_id, request->parent_task_id,
				   runtime->task_id, child->session_id(),
				   sp_or(request->deduplication_key, ""),
				   request->mutation_generation, status, verdict, confidence);
	result->files_inspected = child->working_state->files_read->sorted();
	result->model_calls = runtime->model_calls;
	result->tool_calls = runtime->tool_actions;
	result->terminal_reason = runtime_terminal_reason_str(runtime->terminal_reason);
	result->diff_reference = request->diff->result_reference;

	return result;
}

/**
 * @brief Builds the blocked result of an output that could not be read.
 *
 * @param request      Review asked for.
 * @param child        Runtime context of the reviewer.
 * @param runtime      Result of its run.
 * @param description  Description of the blocking finding.
 * @return The failed, blocked result.
 */

static ReviewResult *malformed_result(const ReviewRequest *request,
					      const AgentContext *child,
					      const AgentResult *runtime,
					      const char *description)
{
	ReviewResult *result;

	result = base_result(request, child, runtime, REVIEW_EXECUTION_STATUS_FAILED,
			     REVIEW_VERDICT_BLOCKED, 0.0);
	result->blocking_findings->push(
		    ReviewFinding::create(FINDING_SEVERITY_HIGH, FINDING_CATEGORY_VERIFICATION_GAP,
				       description, NULL, NULL, NULL, NULL, 0.5, true, NULL));
	result->terminal_reason = "malformed_review_output";

	return result;
}

/**
 * @brief Gives every reference a finding may legitimately cite.
 *
 * Both sides count: what the parent handed over as evidence, and what the
 * reviewer itself observed while looking.
 *
 * @param request  Review asked for.
 * @param child    Runtime context of the reviewer.
 * @return The set of references.
 */

static Set *valid_evidence(const ReviewRequest *request,
				     const AgentContext *child)
{
	static const char *const keys[] = { "result_reference", "action_id", "verification_id" };
	Set *result = Set::from_strv(request->result_references);
	const sp_val *lists[] = { request->verification_evidence, request->project_bench_evidence };
	sp_val *item;
	size_t i, k;

	if (!sp_empty(request->diff->result_reference))
		Set::add(result, request->diff->result_reference);

	for (i = 0; i < SP_ARRAY_LEN(lists); i++)
		SPV_LIST_FOREACH(lists[i], item)
			for (k = 0; k < SP_ARRAY_LEN(keys); k++)
				if (spv_truthy(spv_get(item, keys[k])))
					Set::add(result, spv_to_str(spv_get(item, keys[k])));

	for (i = 0; i < child->working_state->actions->len; i++)
		Set::add(result, SP_VEC_AT(ActionRecord, child->working_state->actions,
					     i)->action_id);

	result->update(child->result_references);

	return result;
}

/**
 * @brief Holds the reviewer's findings to the same evidence rule as the agent.
 *
 * The reviewer may say anything, but only a finding it can tie to a changed
 * file, real evidence, or a stated requirement is allowed to block. The two
 * findings appended afterwards are the harness's own, grounded by
 * construction.
 *
 * @param request   Review asked for.
 * @param child     Runtime context of the reviewer.
 * @param findings  ReviewFinding * items the reviewer returned.
 * @param verdict   Verdict it returned; updated in place.
 * @return The validated findings; NULL with a pending error.
 */

static Vec *validate(const ReviewRequest *request,
			       const AgentContext *child, const Vec *findings,
			       enum review_verdict *verdict)
{
	const char *verified = completion_verification_status_str(
		COMPLETION_VERIFICATION_STATUS_VERIFIED);
	Set *evidence = valid_evidence(request, child);
	Set *changed = Set::from_strv(request->changed_files());
	Set *requirements = Set::from_strv(request->user_constraints);
	Vec *validated = Vec::create();
	ReviewFinding *added;
	bool has_blocking = false;
	size_t i;

	Set::add(requirements, request->original_objective);
	requirements->update(Set::from_strv(request->acceptance_criteria));
	requirements->update(Set::from_strv(request->project_rules));

	for (i = 0; i < findings->len; i++) {
		const ReviewFinding *item = SP_VEC_AT(ReviewFinding, findings, i);
		bool cited = item->evidence_reference && Set::has(evidence,
								    item->evidence_reference);
		bool required = item->requirement_reference &&
				Set::has(requirements, item->requirement_reference);
		bool grounded, blocking;

		/*
		 * A verification gap is grounded by the recorded status rather than
		 * by a citation: the absence of evidence is the finding.
		 */

		grounded = (item->affected_path && Set::has(changed, item->affected_path)) ||
			   cited || required ||
			   (item->category == FINDING_CATEGORY_VERIFICATION_GAP &&
			    !sp_streq(request->verification_status, verified));
		blocking = item->blocking && grounded;

		/*
		 * Taste never blocks: a maintainability remark only counts if the
		 * project actually asked for what it is asking for.
		 */

		if (item->category == FINDING_CATEGORY_MAINTAINABILITY_ISSUE && !required)
			blocking = false;

		/*
		 * An unrecognised evidence reference is dropped rather than kept, so
		 * a finding never cites something that does not exist.
		 */

		added = ReviewFinding::create(item->severity, item->category, item->description,
					   item->affected_path, item->symbol,
					   item->requirement_reference,
					   cited ? item->evidence_reference : NULL, item->confidence,
					   blocking, item->suggested_remediation);
		if (!added)
			return NULL;

		validated->push(added);
	}

	/*
	 * The workspace moved outside the task's own mutations, so the diff
	 * under review is not the whole change. Nothing else can be trusted.
	 */

	if (request->diff->external_change_paths->len) {
		added = ReviewFinding::create(
			FINDING_SEVERITY_CRITICAL, FINDING_CATEGORY_UNSAFE_CHANGE,
			"Workspace content differs from the last grounded task-owned mutation.",
			request->diff->external_change_paths->items[0], NULL, NULL, NULL, 1.0, true,
			"Inspect external changes before proceeding.");
		if (!added)
			return NULL;

		validated->push(added);
		*verdict = REVIEW_VERDICT_BLOCKED;
	}

	/*
	 * Unverified code cannot be accepted however good it looks, so this
	 * finding is added by the harness regardless of what the reviewer said.
	 */

	if (request->mutation_generation > 0 && !sp_streq(request->verification_status, verified)) {
		Strv *sorted = evidence->sorted();

		added = ReviewFinding::create(
			FINDING_SEVERITY_HIGH, FINDING_CATEGORY_VERIFICATION_GAP,
			"Current mutation generation lacks successful full verification.", NULL,
			NULL, NULL, sorted->len ? sorted->items[0] : NULL, 1.0, true,
			"Run meaningful current-generation verification.");
		if (!added)
			return NULL;

		validated->push(added);

		if (*verdict == REVIEW_VERDICT_ACCEPT)
			*verdict = REVIEW_VERDICT_REPAIR_REQUIRED;
	}

	/*
	 * The verdict is reconciled with the findings in both directions: it
	 * cannot accept while something blocks, nor demand repairs for nothing.
	 */

	for (i = 0; i < validated->len; i++)
		has_blocking = has_blocking ||
			       SP_VEC_AT(ReviewFinding, validated, i)->blocking;

	if (has_blocking && *verdict == REVIEW_VERDICT_ACCEPT)
		*verdict = REVIEW_VERDICT_REPAIR_REQUIRED;

	if (!has_blocking && *verdict == REVIEW_VERDICT_REPAIR_REQUIRED)
		*verdict = REVIEW_VERDICT_ACCEPT;

	return validated;
}

/**
 * @brief Builds the result of a reviewer output that could not be validated.
 *
 * @param request  Review asked for.
 * @param child    Runtime context of the reviewer.
 * @param runtime  Result of its run.
 * @return The failed, blocked result.
 */

static ReviewResult *result_from_malformed(const ReviewRequest *request,
						   const AgentContext *child,
						   const AgentResult *runtime)
{
	return malformed_result(request, child, runtime,
				"Reviewer output could not be validated.");
}

/**
 * @brief Turns the reviewer's answer into a validated result.
 *
 * Every failure path lands on a blocked verdict: a review that did not run,
 * or whose output could not be read, must never be mistaken for one that
 * found nothing wrong.
 *
 * @param request  Review asked for.
 * @param child    Runtime context of the reviewer.
 * @param runtime  Result of its run.
 * @return The result; NULL with a pending error.
 */

static ReviewResult *result_of(const ReviewRequest *request,
				       const AgentContext *child,
				       const AgentResult *runtime)
{
	Vec *findings = Vec::create();
	enum review_verdict verdict;
	sp_val *parsed, *raw_findings, *item;
	const char *text;
	double confidence = 0.5;

	ReviewResult *result;
	Set *cited, *valid;
	Strv *references;
	enum review_execution_status status = execution_status(runtime);
	size_t i;

	if (status != REVIEW_EXECUTION_STATUS_COMPLETED)
		return base_result(request, child, runtime, status, REVIEW_VERDICT_BLOCKED, 0.0);

	parsed = parse_json(runtime->final_response);
	if (!parsed)
		return malformed_result(request, child, runtime,
					"Reviewer returned malformed structured output.");

	text = sp_lower(spv_has(parsed, "verdict") ? spv_to_str(spv_get(parsed, "verdict"))
						   : "blocked");
	if (!review_verdict_parse(text, &verdict)) {
		sp_raise(&ValueError, "%s is not a valid ReviewVerdict", sp_repr(text));
		goto malformed;
	}

	if (spv_has(parsed, "confidence") && to_float(spv_get(parsed, "confidence"),
						      &confidence) < 0)
		goto malformed;

	raw_findings = spv_has(parsed, "findings") ? spv_get(parsed, "findings") : spv_list();

	if (!spv_is_list(raw_findings)) {
		sp_raise(&ValueError, "findings must be a list");
		goto malformed;
	}

	SPV_LIST_FOREACH(raw_findings, item) {
		ReviewFinding *found = finding(item, false, false);

		if (!found)
			goto malformed;

		findings->push(found);
	}

	findings = validate(request, child, findings, &verdict);
	if (!findings)
		return NULL;

	result = base_result(request, child, runtime, REVIEW_EXECUTION_STATUS_COMPLETED, verdict,
			     confidence < 0.0 ? 0.0 : confidence > 1.0 ? 1.0 : confidence);

	for (i = 0; i < findings->len; i++) {
		ReviewFinding *found = SP_VEC_AT(ReviewFinding, findings, i);

		(found->blocking ? result->blocking_findings
					    : result->non_blocking_findings)->push(found);
	}

	result->requirement_coverage = strings(spv_get(parsed, "requirement_coverage"));
	result->verification_assessment =
		sp_cpslice(spv_has(parsed, "verification_assessment")
				   ? spv_to_str(spv_get(parsed, "verification_assessment"))
				   : "",
			   0, 2000);
	result->suspected_regressions = strings(spv_get(parsed, "suspected_regressions"));
	result->unrelated_changes = strings(spv_get(parsed, "unrelated_changes"));
	result->test_gaps = strings(spv_get(parsed, "test_gaps"));
	result->security_concerns = strings(spv_get(parsed, "security_concerns"));
	result->recommended_repairs = strings(spv_get(parsed, "recommended_repairs"));

	cited = Set::create();
	valid = valid_evidence(request, child);
	references = strings(spv_get(parsed, "evidence_references"));

	for (i = 0; i < references->len; i++)
		if (Set::has(valid, references->items[i]))
			Set::add(cited, references->items[i]);

	result->evidence_references = cited->sorted();

	return result;

malformed:
	if (!sp_err_is(&TypeError) && !sp_err_is(&ValueError) && !sp_err_is(&KeyError))
		return NULL;

	sp_err_clear();

	return result_from_malformed(request, child, runtime);
}

/**
 * @brief Builds the result of a review that failed outright.
 *
 * @param request     Review asked for.
 * @param child       Runtime context of the reviewer.
 * @param error_type  Name of the error that ended it.
 * @return The blocked result, cancelled when the reviewer was cancelled.
 */

static ReviewResult *failed_result(const ReviewRequest *request,
					   const AgentContext *child,
					   const char *error_type)
{
	ReviewResult *result;

	result = ReviewResult::create(request->review_id, request->parent_task_id,
				   child->task_id(), child->session_id(),
				   sp_or(request->deduplication_key, ""),
				   request->mutation_generation,
				   CancellationToken::is_cancelled(child->cancellation)
					   ? REVIEW_EXECUTION_STATUS_CANCELLED
					   : REVIEW_EXECUTION_STATUS_FAILED,
				   REVIEW_VERDICT_BLOCKED, 0.0);
	result->terminal_reason = error_type;
	result->diff_reference = request->diff->result_reference;

	return result;
}

/**
 * @brief Builds the isolated runtime context the reviewer runs in.
 *
 * Both the request and the role cap the child, and the smaller wins: a
 * caller may ask for less than the role allows, never for more.
 *
 * @param self               Service.
 * @param request            Review asked for.
 * @param parent             Runtime context of the parent task.
 * @param state              Working state of the child.
 * @param items              Context items of the child.
 * @param backend            Backend it runs on.
 * @param token              Its cancellation token.
 * @param tools              Tools exposed to it.
 * @param tool_executor      Executes its tool calls.
 * @param tool_executor_ctx  Passed to the executor.
 * @param budget_manager     Its budget; may be NULL.
 * @return The context; NULL with a pending error.
 */

static AgentContext *child_context(
	ReviewService *self, const ReviewRequest *request,
	AgentContext *parent, WorkingState *state, Vec *items,
	ModelBackend *backend, CancellationToken *token,
	const Vec *tools, reviewer_tool_executor_fn tool_executor,
	void *tool_executor_ctx, BudgetManager *budget_manager)
{
	AgentContext *child = AgentContext::create();
	ConversationMessage *message;
	Strv *contents = Strv::create();
	int64_t limit;
	size_t i;

	for (i = 0; i < items->len; i++)
		contents->push(SP_VEC_AT(ContextItem, items, i)->content);

	message = ConversationMessage::of(
		"user", NULL,
		TextBlock::create("Perform the independent review and return only the requested "
			       "JSON result."),
		NULL);
	if (!message)
		return NULL;

	limit = parent->context_limit;
	if (request->context_limit < limit)
		limit = request->context_limit;
	if (self->role->context_limit < limit)
		limit = self->role->context_limit;

	child->working_state = state;
	child->backend = backend;
	child->context_engine = parent->context_engine;
	child->trace = parent->trace;
	child->system_prompt = sp_join("", contents);
	child->context_items = items;
	child->conversation = Vec::create();
	child->conversation->push(message);
	child->tools = tools ? tools->copy() : Vec::create();
	child->tool_executor = tool_executor;
	child->tool_executor_ctx = tool_executor_ctx;
	child->max_model_rounds = request->max_model_turns < self->role->max_model_turns
				? request->max_model_turns : self->role->max_model_turns;
	child->max_tool_actions = request->max_tool_calls < self->role->max_tool_calls
				? request->max_tool_calls : self->role->max_tool_calls;
	child->context_limit = limit;
	child->output_reserve = parent->output_reserve;
	child->compaction_policy = CompactionPolicy::create(NULL);
	child->provider = parent->provider;
	child->model = sp_empty(self->role->model_override) ? parent->model
							     : self->role->model_override;
	child->cancellation = token;
	child->progress_monitor = ProgressMonitor::create();
	child->role = agent_role_str(self->role->role);
	child->checkpoint_manager = NULL;
	child->checkpoint = NULL;
	child->budget_manager = budget_manager;
	child->task_trace_metadata = spv_dict_of(
		"role", spv_str("reviewer"),
		"parent_task_id", spv_str(parent->task_id()),
		"review_id", spv_str(request->review_id),
		"mutation_generation", spv_int(request->mutation_generation),
		"raw_content_recorded", spv_bool(false), NULL);

	if (child->post_init() < 0)
		return NULL;

	return child;
}

/**
 * @brief Reviews once per deduplication key and records the result on the parent.
 *
 * Both the request and the role cap the child, and the smaller wins. A review
 * that fails outright still yields a result, with a blocked verdict.
 *
 * @param request            What to review.
 * @param parent             Runtime context of the parent task.
 * @param tools              ToolDefinition * items exposed to the child.
 * @param tool_executor      Executes the child's tool calls.
 * @param tool_executor_ctx  Passed to the executor.
 * @param budget_manager     Budget of the child; may be NULL.
 * @return The result, the stored one when a completed review of the key
 *         exists; NULL with a pending error on failure.
 * @exception ValueError when the role overrides the model and no resolver
 *            was given.
 */

ReviewResult *ReviewService::review(const ReviewRequest *request,
					    AgentContext *parent,
					    const Vec *tools,
					    reviewer_tool_executor_fn tool_executor,
					    void *tool_executor_ctx,
					    BudgetManager *budget_manager)
{
	const char *parent_task_id = parent->task_id();
	LinkedCancellationToken *child_token;
	CancellationSource *local_source;
	AgentResult *runtime_result;
	ReviewResult *result;
	ModelBackend *backend;
	WorkingState *state;
	AgentContext *child;
	struct trace_fields fields;
	enum event_type event;
	Vec *items;
	double started;

	/* A completed review of this generation already answers the question. */

	if (existing_result(parent, sp_or(request->deduplication_key, ""), &result) < 0)
		return NULL;

	if (result)
		return result;

	state = WorkingState::start(
		sp_cat("task_", sp_uuid4_hex(), NULL),
		sp_fmt("Independently review parent task %s", request->parent_task_id),
		spv_int(request->max_model_turns < this->role->max_model_turns
				? request->max_model_turns : this->role->max_model_turns),
		spv_int(request->max_tool_calls < this->role->max_tool_calls
				? request->max_tool_calls : this->role->max_tool_calls));
	if (!state)
		return NULL;

	/*
	 * Linked, not shared: cancelling the parent cancels the review, while
	 * ReviewService::cancel_active() stops the review alone.
	 */

	cancellation_linked_cancellation(parent->cancellation, &local_source, &child_token);
	this->active_cancellation = local_source;

	items = context_items(this, request);
	if (!items)
		return NULL;

	backend = parent->backend;

	if (!sp_empty(this->role->model_override)) {
		if (!this->model_override_resolver)
			return static_cast<ReviewResult*>(sp_raise(&ValueError, "Reviewer model override requires a resolver"));

		backend = this->model_override_resolver(this->model_override_resolver_ctx,
							this->role->model_override);
		if (!backend)
			return NULL;
	}

	child = child_context(this, request, parent, state, items, backend, &child_token->token,
			      tools, tool_executor, tool_executor_ctx, budget_manager);
	if (!child)
		return NULL;

	if (this->child_session_factory) {
		child->session = this->child_session_factory(this->child_session_factory_ctx, parent,
							     state);
		if (!child->session)
			return NULL;
	}

	started = monotonic_seconds();

	fields = (struct trace_fields){
		.session_id = parent->session_id(),
		.status = EVENT_STATUS_STARTED,
		.metadata = spv_dict_of("review_id", spv_str(request->review_id),
					"child_task_id", spv_str(child->task_id()),
					"child_session_id", spv_str(child->session_id()),
					"mutation_generation", spv_int(request->mutation_generation),
					"diff_bytes", spv_int(request->diff->byte_count),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	parent->trace->emit(EVENT_TYPE_REVIEW_STARTED, parent_task_id, &fields);

	/*
	 * A review that fails outright still yields a result, and a failed
	 * review is blocked rather than silently absent.
	 */

	runtime_result = this->runtime->run(child, false);
	result = runtime_result ? result_of(request, child, runtime_result) : NULL;
	this->active_cancellation = NULL;

	if (!result) {
		if (!sp_err_is(&Exception))
			return NULL;

		result = failed_result(request, child, sp_err_type()->name);
		sp_err_clear();
	}

	event = result->status == REVIEW_EXECUTION_STATUS_COMPLETED ? EVENT_TYPE_REVIEW_FINISHED
								    : EVENT_TYPE_REVIEW_FAILED;

	fields = (struct trace_fields){
		.session_id = parent->session_id(),
		.status = event == EVENT_TYPE_REVIEW_FINISHED ? EVENT_STATUS_OK
			: result->status == REVIEW_EXECUTION_STATUS_CANCELLED
			? EVENT_STATUS_CANCELLED : EVENT_STATUS_FAILED,
		.duration_ms = spv_float((monotonic_seconds() - started) * 1000),
		.metadata = spv_dict_of(
			"review_id", spv_str(result->review_id),
			"child_task_id", spv_str(result->child_task_id),
			"child_session_id", spv_str(result->child_session_id),
			"mutation_generation", spv_int(result->mutation_generation),
			"verdict", spv_str(review_verdict_str(result->verdict)),
			"blocking_count", spv_int((int64_t)result->blocking_findings->len),
			"non_blocking_count", spv_int((int64_t)result->non_blocking_findings->len),
			"files_inspected", spv_int((int64_t)result->files_inspected->len),
			"model_calls", spv_int(result->model_calls),
			"tool_calls", spv_int(result->tool_calls),
			"terminal_reason", spv_str(result->terminal_reason),
			"raw_content_recorded", spv_bool(false), NULL),
	};
	parent->trace->emit(event, parent_task_id, &fields);

	if (ReviewService::ingest(parent, result) < 0)
		return NULL;

	return result;
}

/**
 * @brief Records a review on the parent as a state event, exactly once.
 *
 * The result is kept, shown as a context item, persisted and traced by
 * verdict.
 *
 * @param parent  Runtime context of the parent task.
 * @param result  Result to record.
 * @return 0, or -1 with the pending error of the state or session event.
 */

int ReviewService::ingest(AgentContext *parent, const ReviewResult *result)
{
	const char *verdict = review_verdict_str(result->verdict);
	int64_t blocking_count = (int64_t)result->blocking_findings->len;
	struct trace_fields fields;
	enum event_type trace_type;
	Vec *items;
	sp_val *raw, *data;

	SPV_LIST_FOREACH(parent->review_results, raw)
		if (spv_eq(spv_get(raw, "review_id"), spv_str(result->review_id)))
			return 0;

	spv_append(parent->review_results, result->to_val());

	items = parent->context_items->copy();
	items->push(result->repair_context_item());
	parent->context_items = items;

	data = spv_dict_of("review_id", spv_str(result->review_id),
			   "mutation_generation", spv_int(result->mutation_generation),
			   "verdict", spv_str(verdict),
			   "blocking_count", spv_int(blocking_count),
			   "evidence_reference", spv_str(result->diff_reference), NULL);

	if (!parent->apply_state_event(STATE_EVENT_TYPE_REVIEW_RECORDED,
					     STATE_SOURCE_HARNESS, data))
		return -1;

	if (recording_mixin_persist_session_event(
		    parent, SESSION_EVENT_TYPE_REVIEW_COMPLETED,
		    spv_dict_of("review_id", spv_str(result->review_id),
				"child_task_id", spv_str(result->child_task_id),
				"child_session_id", spv_str(result->child_session_id),
				"mutation_generation", spv_int(result->mutation_generation),
				"deduplication_key", spv_str(result->deduplication_key),
				"status", spv_str(review_execution_status_str(result->status)),
				"verdict", spv_str(verdict),
				"blocking_count", spv_int(blocking_count), NULL)) < 0)
		return -1;

	trace_type = result->verdict == REVIEW_VERDICT_ACCEPT ? EVENT_TYPE_REVIEW_ACCEPTED
		   : result->verdict == REVIEW_VERDICT_REPAIR_REQUIRED
		   ? EVENT_TYPE_REVIEW_REPAIR_REQUESTED : EVENT_TYPE_REVIEW_BLOCKED;

	fields = (struct trace_fields){
		.session_id = parent->session_id(),
		.status = result->verdict == REVIEW_VERDICT_ACCEPT ? EVENT_STATUS_OK
								   : EVENT_STATUS_DETECTED,
		.metadata = spv_dict_of("review_id", spv_str(result->review_id),
					"mutation_generation", spv_int(result->mutation_generation),
					"blocking_count", spv_int(blocking_count),
					"raw_content_recorded", spv_bool(false), NULL),
	};
	parent->trace->emit(trace_type, parent->task_id(), &fields);

	return 0;
}

/**
 * @brief Renders a recorded verification as the review evidence shows it.
 *
 * @param item  Verification record.
 * @return The dict.
 */

static sp_val *verification_dict(const VerificationRecord *item)
{
	return spv_dict_of("verification_id", spv_str(item->verification_id),
			   "category", spv_str(item->category),
			   "coverage", spv_str(item->coverage),
			   "executed", spv_bool(item->executed),
			   "outcome", spv_str(verification_outcome_str(item->outcome)),
			   "mutation_generation", spv_int(item->mutation_generation),
			   "action_id", spv_str(item->action_id),
			   "result_reference", spv_str(item->result_reference),
			   "project_bench", spv_bool(item->project_bench),
			   "summary", spv_str(item->summary), NULL);
}

/**
 * @brief Assembles the review request from what the parent task recorded.
 *
 * @param parent         Runtime context of the parent task.
 * @param diff           Grounded diff of the change.
 * @param evaluation     Completion evaluation of the current generation.
 * @param project_rules  Project rules relevant to the review; NULL means none.
 * @return The request; NULL with a pending error on failure.
 * @exception ValueError when the recorded task cannot form a valid request.
 */

ReviewRequest *reviewer_review_request_from_parent(
	AgentContext *parent, DiffEvidence *diff,
	const CompletionEvaluation *evaluation, const Strv *project_rules)
{
	struct review_request_opts opts = REVIEW_REQUEST_OPTS_DEFAULT;
	const WorkingState *state = parent->working_state;
	sp_val *evidence = spv_list(), *bench = spv_list(), *exploration = spv_list();
	sp_val *failures = spv_list(), *item;
	Vec *unresolved = state->unresolved_failures();
	size_t i;

	for (i = 0; i < state->verifications->len; i++)
		spv_append(evidence, verification_dict(SP_VEC_AT(VerificationRecord,
								 state->verifications, i)));

	SPV_LIST_FOREACH(evidence, item)
		if (spv_truthy(spv_get(item, "project_bench")))
			spv_append(bench, item);

	SPV_LIST_FOREACH(parent->exploration_reports, item)
		spv_append(exploration, spv_dict_of(
			"exploration_id", spv_get(item, "exploration_id"),
			"summary", spv_get(item, "summary"),
			"relevant_files", spv_has(item, "relevant_files")
					  ? spv_get(item, "relevant_files") : spv_list(),
			"evidence_references", spv_has(item, "evidence_references")
					       ? spv_get(item, "evidence_references") : spv_list(),
			NULL));

	for (i = 0; i < unresolved->len; i++) {
		const FailureRecord *failure =
			SP_VEC_AT(FailureRecord, unresolved, i);

		spv_append(failures, spv_dict_of("failure_id", spv_str(failure->failure_id),
						 "category", spv_str(failure->category),
						 "summary", spv_str(failure->summary),
						 "action_id", spv_str(failure->action_id), NULL));
	}

	opts.user_constraints = state->user_constraints;
	opts.acceptance_criteria = state->acceptance_criteria;
	opts.project_rules = project_rules;
	opts.modified_files = state->modified_files->sorted();
	opts.created_files = state->created_files->sorted();
	opts.deleted_files = state->deleted_files->sorted();
	opts.verification_status = completion_verification_status_str(evaluation->status);
	opts.verification_evidence = evidence;
	opts.project_bench_evidence = bench;
	opts.unresolved_failures = failures;
	opts.checkpoint_id = state->checkpoint_id;
	opts.checkpoint_status = state->checkpoint_status;
	opts.result_references = parent->result_references->sorted();
	opts.exploration_findings = exploration;

	return ReviewRequest::create(parent->task_id(), state->objective,
				  state->mutation_generation, diff, &opts);
}
