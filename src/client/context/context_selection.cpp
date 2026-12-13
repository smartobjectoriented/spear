/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Deterministic context selection: the policy tables, the phases a request
 * runs, the choice of a standard, and the selector that keeps or rejects each
 * candidate with its reason.
 */

#include <client/context/context_selection.h>

#include <pthread.h>

#include <client/context/context_engine.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>

#define PATH_PATTERN                                                                   \
	"(?<![\\w.])(?:\\./)?((?:[\\w.-]+/)+[\\w.*-]*|[\\w-]{2,}\\.[A-Za-z][\\w]{0,8})" \
	"(?![\\w/])"

static const char *const source_type_names[] = {
	"USER_REQUEST",
	"SYSTEM_RUNTIME",
	"PROJECT_RULE",
	"PROJECT_METADATA",
	"BUILD_METADATA",
	"PROJECT_MEMORY",
	"PROJECT_SKILL",
	"STANDARD_BINDING",
	"NORMATIVE_CONSTRAINT_SET",
	"RETRIEVED_STANDARD",
	"RETRIEVED_CORPUS",
	"SESSION_CONTEXT",
	"EXTERNAL_CAPABILITY",
	"WORKSPACE_KNOWLEDGE",
};

/*
 * Priority order (higher is kept longer): the request, hard runtime
 * constraints, the workspace, its rules, the constraint packet, supporting
 * material, then session context.
 */

static const int64_t priorities[] = {
	100, /* SOURCE_TYPE_USER_REQUEST */
	95, /* SOURCE_TYPE_SYSTEM_RUNTIME */
	80, /* SOURCE_TYPE_PROJECT_RULE */
	90, /* SOURCE_TYPE_PROJECT_METADATA */
	88, /* SOURCE_TYPE_BUILD_METADATA */
	60, /* SOURCE_TYPE_PROJECT_MEMORY */
	55, /* SOURCE_TYPE_PROJECT_SKILL */
	92, /* SOURCE_TYPE_STANDARD_BINDING */
	75, /* SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET */
	50, /* SOURCE_TYPE_RETRIEVED_STANDARD */
	45, /* SOURCE_TYPE_RETRIEVED_CORPUS */
	30, /* SOURCE_TYPE_SESSION_CONTEXT */
	52, /* SOURCE_TYPE_EXTERNAL_CAPABILITY */
	58, /* SOURCE_TYPE_WORKSPACE_KNOWLEDGE */
};
static_assert(SOURCE_TYPE_USER_REQUEST == 0 && SOURCE_TYPE_SYSTEM_RUNTIME == 1 &&
	      SOURCE_TYPE_PROJECT_RULE == 2 && SOURCE_TYPE_PROJECT_METADATA == 3 &&
	      SOURCE_TYPE_BUILD_METADATA == 4 && SOURCE_TYPE_PROJECT_MEMORY == 5 &&
	      SOURCE_TYPE_PROJECT_SKILL == 6 && SOURCE_TYPE_STANDARD_BINDING == 7 &&
	      SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET == 8 && SOURCE_TYPE_RETRIEVED_STANDARD == 9 &&
	      SOURCE_TYPE_RETRIEVED_CORPUS == 10 && SOURCE_TYPE_SESSION_CONTEXT == 11 &&
	      SOURCE_TYPE_EXTERNAL_CAPABILITY == 12 && SOURCE_TYPE_WORKSPACE_KNOWLEDGE == 13,
	      "the table follows the order of its enum");

static pthread_once_t tables_once = PTHREAD_ONCE_INIT;
static struct sp_map *policy;
static struct sp_map *rule_tasks;
static struct sp_set *default_rule_tasks;
static struct sp_set *coding_phases;

/**
 * @brief Gives the recorded name of a source type.
 *
 * @param type  Source type.
 * @return Its upper-case value, e.g. "USER_REQUEST"; NULL for an unknown one.
 */

const char *source_type_str(enum source_type type)
{
	if ((unsigned)type >= SP_ARRAY_LEN(source_type_names))
		return NULL;

	return source_type_names[type];
}

/**
 * @brief Reads a source type from its recorded name.
 *
 * @param value  Recorded name.
 * @param out    Receives the source type.
 * @return false when the name is not a source type.
 */

bool source_type_parse(const char *value, enum source_type *out)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(source_type_names); i++) {
		if (sp_streq(value, source_type_names[i])) {
			*out = (enum source_type)i;

			return true;
		}
	}

	return false;
}

/**
 * @brief Builds a set of source type names from a list of source types.
 *
 * @param count  Number of source types that follow.
 * @return The set.
 */

static struct sp_set *type_set(int count, ...)
{
	struct sp_set *set = sp_set_new();
	va_list ap;
	int i;

	va_start(ap, count);

	for (i = 0; i < count; i++)
		sp_set_add(set, source_type_names[va_arg(ap, int)]);

	va_end(ap);

	return set;
}

/**
 * @brief Builds the policy tables once.
 *
 * External capabilities and workspace knowledge reach the passes that run on
 * the coding core and nothing normative: knowledge describes, and a standard
 * is not described by what someone once noted about a project.
 */

static void build_tables(void)
{
	struct sp_set *coding, *normative, *mixed_impl;

	coding = type_set(10, SOURCE_TYPE_USER_REQUEST, SOURCE_TYPE_SYSTEM_RUNTIME,
			  SOURCE_TYPE_PROJECT_RULE, SOURCE_TYPE_PROJECT_METADATA,
			  SOURCE_TYPE_BUILD_METADATA, SOURCE_TYPE_PROJECT_MEMORY,
			  SOURCE_TYPE_PROJECT_SKILL, SOURCE_TYPE_SESSION_CONTEXT,
			  SOURCE_TYPE_RETRIEVED_CORPUS, SOURCE_TYPE_STANDARD_BINDING);
	normative = type_set(6, SOURCE_TYPE_USER_REQUEST, SOURCE_TYPE_SYSTEM_RUNTIME,
			     SOURCE_TYPE_STANDARD_BINDING, SOURCE_TYPE_RETRIEVED_STANDARD,
			     SOURCE_TYPE_SESSION_CONTEXT, SOURCE_TYPE_PROJECT_RULE);

	policy = sp_map_new();
	sp_map_set(policy, CONTEXT_SELECTION_IMPLEMENTATION,
		   sp_set_union(coding, type_set(2, SOURCE_TYPE_EXTERNAL_CAPABILITY,
						 SOURCE_TYPE_WORKSPACE_KNOWLEDGE)));
	sp_map_set(policy, CONTEXT_SELECTION_GENERAL,
		   type_set(6, SOURCE_TYPE_USER_REQUEST, SOURCE_TYPE_SYSTEM_RUNTIME,
			    SOURCE_TYPE_SESSION_CONTEXT, SOURCE_TYPE_PROJECT_RULE,
			    SOURCE_TYPE_EXTERNAL_CAPABILITY, SOURCE_TYPE_WORKSPACE_KNOWLEDGE));
	sp_map_set(policy, CONTEXT_SELECTION_NORMATIVE, normative);
	sp_map_set(policy, CONTEXT_SELECTION_MIXED_QUESTION, sp_set_union(coding, normative));
	sp_map_set(policy, CONTEXT_SELECTION_MIXED_PREPASS, normative);

	mixed_impl = sp_set_difference(coding, type_set(1, SOURCE_TYPE_STANDARD_BINDING));
	sp_set_update(mixed_impl, type_set(3, SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET,
					   SOURCE_TYPE_EXTERNAL_CAPABILITY,
					   SOURCE_TYPE_WORKSPACE_KNOWLEDGE));
	sp_map_set(policy, CONTEXT_SELECTION_MIXED_IMPLEMENTATION, mixed_impl);
	sp_map_set(policy, CONTEXT_SELECTION_MIXED_POSTCHECK,
		   type_set(1, SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET));

	rule_tasks = sp_map_new();
	sp_map_set(rule_tasks, CONTEXT_SELECTION_IMPLEMENTATION,
		   sp_set_of("implementation", NULL));
	sp_map_set(rule_tasks, CONTEXT_SELECTION_GENERAL, sp_set_of("general", NULL));
	sp_map_set(rule_tasks, CONTEXT_SELECTION_NORMATIVE, sp_set_of("normative", NULL));
	sp_map_set(rule_tasks, CONTEXT_SELECTION_MIXED_QUESTION, sp_set_of("mixed", NULL));
	sp_map_set(rule_tasks, CONTEXT_SELECTION_MIXED_PREPASS, sp_set_of("normative", NULL));
	sp_map_set(rule_tasks, CONTEXT_SELECTION_MIXED_IMPLEMENTATION,
		   sp_set_of("implementation", "mixed", NULL));
	sp_map_set(rule_tasks, CONTEXT_SELECTION_MIXED_POSTCHECK, sp_set_new());

	default_rule_tasks = sp_set_of("implementation", "mixed", NULL);
	coding_phases = sp_set_of(CONTEXT_SELECTION_IMPLEMENTATION, CONTEXT_SELECTION_GENERAL,
				  CONTEXT_SELECTION_MIXED_IMPLEMENTATION, NULL);
}

/**
 * @brief Gives what each phase may be shown, by kind of source.
 *
 * @return A map from phase to the struct sp_set * of source type names it admits.
 */

const struct sp_map *context_selection_policy(void)
{
	pthread_once(&tables_once, build_tables);

	return policy;
}

/**
 * @brief Gives the rule task classes each phase serves.
 *
 * @return A map from phase to the struct sp_set * of task class names.
 */

const struct sp_map *context_selection_rule_tasks(void)
{
	pthread_once(&tables_once, build_tables);

	return rule_tasks;
}

/**
 * @brief Gives the task classes of a rule that names none.
 *
 * @return The set "implementation", "mixed".
 */

const struct sp_set *context_selection_default_rule_tasks(void)
{
	pthread_once(&tables_once, build_tables);

	return default_rule_tasks;
}

/**
 * @brief Gives the default priority of a source type; higher is kept longer.
 *
 * @param type  Source type.
 * @return The priority, from 30 for session context to 100 for the request.
 */

int64_t context_selection_priority(enum source_type type)
{
	if ((unsigned)type >= SP_ARRAY_LEN(priorities))
		return 0;

	return priorities[type];
}

/**
 * @brief Gives the phases that run on the coding core.
 *
 * @return The set IMPLEMENTATION, GENERAL, MIXED_IMPLEMENTATION.
 */

const struct sp_set *context_selection_coding_phases(void)
{
	pthread_once(&tables_once, build_tables);

	return coding_phases;
}

/**
 * @brief Allocates a candidate with the default field values.
 *
 * @return A candidate scoped to the workspace, optional, with no task class,
 *         path, priority or bucket.
 */

struct candidate *candidate_new(void)
{
	struct candidate *self = SP_NEW(struct candidate);

	self->item_id = "";
	self->source_id = "";
	self->text = "";
	self->scope = sp_strv_of(CONTEXT_SELECTION_WORKSPACE, NULL);
	self->paths = sp_strv_new();
	self->bucket = "";

	return self;
}

/**
 * @brief Gives the priority a candidate is ranked by.
 *
 * @param self  Candidate.
 * @return Its own priority when it states one, else its source type's.
 */

int64_t candidate_rank(const struct candidate *self)
{
	return self->priority ? spv_as_int(self->priority, 0)
			      : context_selection_priority(self->source_type);
}

/**
 * @brief Allocates an empty decision.
 *
 * @return A zeroed decision.
 */

struct context_selection_decision *context_selection_decision_new(void)
{
	return SP_NEW(struct context_selection_decision);
}

/**
 * @brief Renders a decision for the trace.
 *
 * @param self  Decision.
 * @return A dict with the keys id, type, source, workspace, reason, priority,
 *         chars and tokens.
 */

sp_val *context_selection_decision_to_dict(const struct context_selection_decision *self)
{
	return spv_dict_of("id", spv_str(self->item_id), "type", spv_str(self->source_type),
			   "source", spv_str(self->source_id), "workspace", spv_str(self->workspace),
			   "reason", spv_str(self->reason), "priority", spv_int(self->priority),
			   "chars", spv_int(self->chars), "tokens", spv_int(self->tokens), NULL);
}

/**
 * @brief Allocates an empty budget.
 *
 * @return A zeroed budget.
 */

struct budget *budget_new(void)
{
	return SP_NEW(struct budget);
}

/**
 * @brief Gives what the budget leaves for optional context.
 *
 * @param self  Budget.
 * @return The window less the output reservation and the mandatory tokens,
 *         never below zero.
 */

int64_t budget_available(const struct budget *self)
{
	int64_t left = self->window - self->output_reservation - self->mandatory_tokens;

	return left > 0 ? left : 0;
}

/**
 * @brief Allocates an empty selection.
 *
 * @return A selection with empty collections and no budget.
 */

struct context_selection *context_selection_new(void)
{
	struct context_selection *self = SP_NEW(struct context_selection);

	self->phase = "";
	self->workspace = "";
	self->selected = sp_vec_new();
	self->decisions = sp_vec_new();
	self->dropped_for_budget = sp_strv_new();

	return self;
}

/**
 * @brief Concatenates the text of the selected items of one bucket.
 *
 * @param self    Selection.
 * @param bucket  Bucket name.
 * @return The texts joined in selection order, "" when the bucket is empty.
 */

char *context_selection_text(const struct context_selection *self, const char *bucket)
{
	struct sp_buf *buf = sp_buf_new();
	size_t i;

	for (i = 0; i < self->selected->len; i++) {
		const struct candidate *item = static_cast<const struct candidate*>(self->selected->items[i]);

		if (sp_streq(item->bucket, bucket))
			sp_buf_add(buf, item->text);
	}

	return sp_buf_str(buf);
}

/**
 * @brief Lists the identifiers of the selected items.
 *
 * @param self  Selection.
 * @return The identifiers, in selection order.
 */

struct sp_strv *context_selection_ids(const struct context_selection *self)
{
	struct sp_strv *ids = sp_strv_new();
	size_t i;

	for (i = 0; i < self->selected->len; i++)
		sp_strv_push(ids, SP_VEC_AT(struct candidate, self->selected, i)->item_id);

	return ids;
}

/**
 * @brief Lists the decisions that rejected a candidate.
 *
 * @param self  Selection.
 * @return The struct context_selection_decision * that are not selected.
 */

struct sp_vec *context_selection_rejected(const struct context_selection *self)
{
	struct sp_vec *rejected = sp_vec_new();
	size_t i;

	for (i = 0; i < self->decisions->len; i++) {
		struct context_selection_decision *decision = static_cast<struct context_selection_decision*>(self->decisions->items[i]);

		if (!decision->selected)
			sp_vec_push(rejected, decision);
	}

	return rejected;
}

/**
 * @brief Gives the phase a request is selected for.
 *
 * Without an engaged standard every request runs on the coding core, and a
 * request that names the document but no binding is a change like any other.
 *
 * @param scope  Class of the request: GENERAL, NORMATIVE, IMPLEMENTATION or MIXED.
 * @param bound  Whether a standard is engaged.
 * @return The phase.
 */

const char *context_selection_primary_phase(const char *scope, bool bound)
{
	if (!bound) {
		if (sp_streq(scope, "GENERAL"))
			return CONTEXT_SELECTION_GENERAL;

		if (sp_streq(scope, "NORMATIVE"))
			return CONTEXT_SELECTION_NORMATIVE;

		return CONTEXT_SELECTION_IMPLEMENTATION;
	}

	if (sp_streq(scope, "IMPLEMENTATION"))
		return CONTEXT_SELECTION_IMPLEMENTATION;

	if (sp_streq(scope, "MIXED"))
		return CONTEXT_SELECTION_MIXED_QUESTION;

	return CONTEXT_SELECTION_NORMATIVE;
}

/**
 * @brief Lists every phase a request may run.
 *
 * @param scope  Class of the request.
 * @param bound  Whether a standard is engaged.
 * @param write  Whether the request asks for a change.
 * @return The primary phase, followed for a MIXED change by the pre-pass and
 *         the implementation.
 */

struct sp_strv *context_selection_phases(const char *scope, bool bound, bool write)
{
	const char *first = context_selection_primary_phase(scope, bound);

	if (sp_streq(first, CONTEXT_SELECTION_MIXED_QUESTION) && write)
		return sp_strv_of(first, CONTEXT_SELECTION_MIXED_PREPASS,
				  CONTEXT_SELECTION_MIXED_IMPLEMENTATION, NULL);

	return sp_strv_of(first, NULL);
}

/**
 * @brief Tells whether a phase runs on the coding core.
 *
 * @param phase  Phase.
 * @param bound  Whether a standard is engaged.
 * @return true for the MIXED implementation, and for any phase but the
 *         pre-pass when no standard is engaged.
 */

bool context_selection_runs_on_coding_core(const char *phase, bool bound)
{
	return sp_streq(phase, CONTEXT_SELECTION_MIXED_IMPLEMENTATION) ||
	       (!bound && !sp_streq(phase, CONTEXT_SELECTION_MIXED_PREPASS));
}

/**
 * @brief Allocates an empty choice.
 *
 * @return A choice with no standard, not ambiguous.
 */

struct standard_choice *standard_choice_new(void)
{
	struct standard_choice *self = SP_NEW(struct standard_choice);

	self->reason = "";

	return self;
}

/**
 * @brief Builds a choice.
 *
 * @param standard   Chosen standard; NULL when none.
 * @param reason     Why.
 * @param ambiguous  Whether the request was ambiguous.
 * @return The choice.
 */

static struct standard_choice *choice_of(const struct workspace_context_standard *standard,
					 const char *reason, bool ambiguous)
{
	struct standard_choice *choice = standard_choice_new();

	choice->standard = standard;
	choice->reason = reason;
	choice->ambiguous = ambiguous;

	return choice;
}

/**
 * @brief Lists how a request may name a standard.
 *
 * Its identifier, and the parts of it that are words rather than numbers;
 * never a revision, which a clause number can spell by accident.
 *
 * @param standard_id  Identifier of the standard; NULL reads as "".
 * @return The naming terms.
 */

static struct sp_set *naming_terms(const char *standard_id)
{
	char *value = sp_lower(sp_strip(sp_or(standard_id, "")));
	struct sp_strv *pieces = sp_re_split_p("[-_/\\s]+", 0, value, 0);
	struct sp_strv *parts = sp_strv_new();
	struct sp_set *terms = sp_set_of(value, NULL);
	size_t i;

	for (i = 0; pieces && i < pieces->len; i++) {
		if (!sp_empty(pieces->items[i]))
			sp_strv_push(parts, pieces->items[i]);
	}

	for (i = 0; i < parts->len; i++) {
		if (sp_re_search_p("[a-z]", 0, parts->items[i]) && sp_cplen(parts->items[i]) > 3)
			sp_set_add(terms, parts->items[i]);
	}

	for (i = 0; i + 1 < parts->len; i++) {
		sp_set_add(terms, sp_cat(parts->items[i], "-", parts->items[i + 1], NULL));
		sp_set_add(terms, sp_cat(parts->items[i], " ", parts->items[i + 1], NULL));
	}

	return terms;
}

/**
 * @brief Tells whether two standards have the same identifier and revision.
 *
 * @param a  First standard.
 * @param b  Second standard.
 * @return true when both fields are equal.
 */

static bool same_standard(const struct workspace_context_standard *a,
			  const struct workspace_context_standard *b)
{
	return sp_streq(a->id, b->id) && sp_streq(a->revision, b->revision);
}

/**
 * @brief Appends a standard unless an equal one is already listed.
 *
 * @param known     struct workspace_context_standard *, without duplicates.
 * @param standard  Standard to add.
 */

static void add_known(struct sp_vec *known, const struct workspace_context_standard *standard)
{
	size_t i;

	for (i = 0; i < known->len; i++) {
		if (same_standard(static_cast<const struct workspace_context_standard*>(known->items[i]), standard))
			return;
	}

	sp_vec_push(known, (void *)standard);
}

/**
 * @brief Chooses the standard a request concerns, by what is written down only.
 *
 * A standard the request names, then the established binding, then the one
 * standard the project declares. Two named standards are ambiguous, and so is
 * a request naming none in a project that declares several with nothing
 * bound. Selection never rebinds.
 *
 * @param workspace  Workspace of the session.
 * @param request    Text of the request; NULL reads as "".
 * @param phase      Phase the request is selected for.
 * @return The choice and its reason.
 */

struct standard_choice *context_selection_select_standard(const struct workspace_context *workspace,
							  const char *request, const char *phase)
{
	static const char *const using_phases[] = {
		CONTEXT_SELECTION_NORMATIVE, CONTEXT_SELECTION_MIXED_QUESTION,
		CONTEXT_SELECTION_MIXED_PREPASS, CONTEXT_SELECTION_MIXED_IMPLEMENTATION,
		CONTEXT_SELECTION_IMPLEMENTATION,
	};
	struct sp_vec *known = sp_vec_new();
	struct sp_vec *terms = sp_vec_new();
	struct sp_set *shared = sp_set_new();
	struct sp_strv *named = sp_strv_new();
	struct sp_strv *declared = sp_strv_new();
	const struct workspace_context_standard *choice;
	bool uses = false;
	char *text;
	size_t i, j, k;

	for (i = 0; i < SP_ARRAY_LEN(using_phases); i++)
		uses = uses || sp_streq(phase, using_phases[i]);

	if (!uses)
		return choice_of(NULL, "this phase uses no standard", false);

	for (i = 0; workspace->standards && i < workspace->standards->len; i++)
		add_known(known, static_cast<const struct workspace_context_standard*>(workspace->standards->items[i]));

	if (workspace->bound_standard)
		add_known(known, workspace->bound_standard);

	for (i = 0; i < known->len; i++)
		sp_vec_push(terms, naming_terms(SP_VEC_AT(struct workspace_context_standard,
							  known, i)->id));

	for (i = 0; i < known->len; i++) {
		struct sp_strv *items = sp_set_items(static_cast<const struct sp_set*>(terms->items[i]));

		for (j = 0; j < items->len; j++) {
			int holders = 0;

			for (k = 0; k < known->len; k++)
				holders += sp_set_has(static_cast<const struct sp_set*>(terms->items[k]), items->items[j]);

			if (holders > 1)
				sp_set_add(shared, items->items[j]);
		}
	}

	text = sp_lower(sp_or(request, ""));

	for (i = 0; i < known->len; i++) {
		const struct workspace_context_standard *item = static_cast<const struct workspace_context_standard*>(known->items[i]);
		struct sp_strv *items = sp_set_items(sp_set_difference(static_cast<const struct sp_set*>(terms->items[i]), shared));

		for (j = 0; j < items->len; j++) {
			char *pattern = sp_cat("(?<![\\w.])", sp_re_escape(items->items[j]),
					       "(?![\\w])", NULL);

			if (sp_re_search_p(pattern, 0, text)) {
				if (!sp_strv_contains(named, item->id))
					sp_strv_push(named, item->id);
				break;
			}
		}
	}

	if (named->len > 1)
		return choice_of(NULL, sp_fmt("the request names %s", sp_join(", ", named)), true);

	if (named->len) {
		for (i = 0; i < known->len; i++) {
			choice = static_cast<const struct workspace_context_standard*>(known->items[i]);

			if (sp_streq(choice->id, named->items[0]))
				return choice_of(choice, sp_fmt("the request names %s", choice->id),
						 false);
		}
	}

	if (workspace->bound_standard)
		return choice_of(workspace->bound_standard, "the established binding", false);

	for (i = 0; workspace->standards && i < workspace->standards->len; i++) {
		const char *id = SP_VEC_AT(struct workspace_context_standard,
					   workspace->standards, i)->id;

		if (!sp_strv_contains(declared, id))
			sp_strv_push(declared, id);
	}

	if (declared->len == 1)
		return choice_of(static_cast<const struct workspace_context_standard*>(workspace->standards->items[0]),
				 "the only standard the project declares", false);

	if (declared->len)
		return choice_of(NULL,
				 sp_fmt("the project declares %s and none is named or bound",
					sp_join(", ", declared)),
				 true);

	return choice_of(NULL, "no standard is engaged or declared", false);
}

/**
 * @brief Estimates the tokens of a text with the context engine's own estimate.
 *
 * @param text  Text to measure; NULL reads as "".
 * @return The conservative token count.
 */

int64_t context_selection_estimate_tokens(const char *text)
{
	return approximate_token_estimator_estimate(approximate_token_estimator_new(),
						    sp_or(text, ""));
}

/**
 * @brief Lists the workspace paths a request names.
 *
 * Anything with a slash, or a file name with an extension, read off the
 * request's words; nothing is guessed.
 *
 * @param request  Text of the request; NULL reads as "".
 * @return The paths, first occurrences in order.
 */

struct sp_strv *context_selection_request_paths(const char *request)
{
	struct sp_vec *matches = sp_re_finditer_p(PATH_PATTERN, 0, sp_or(request, ""));
	struct sp_strv *paths = sp_strv_new();
	size_t i;

	for (i = 0; matches && i < matches->len; i++) {
		const char *path = sp_match_group(static_cast<const struct sp_match*>(matches->items[i]), 1);

		if (!sp_strv_contains(paths, path))
			sp_strv_push(paths, path);
	}

	return paths;
}

/**
 * @brief Matches a path against a path-scope pattern.
 *
 * A pattern ending in a slash and two stars covers its base and everything below it; any
 * other pattern is a shell wildcard in which "**" means "*".
 *
 * @param pattern  Path-scope pattern; leading dots and slashes are ignored.
 * @param path     Path the request names.
 * @return true when the path is in the scope.
 */

static bool glob_match(const char *pattern, const char *path)
{
	pattern = sp_lstrip_chars(sp_strip(pattern), "./");

	if (sp_endswith(pattern, "/**")) {
		char *base = sp_slice(pattern, 0, -3);

		return sp_streq(path, base) || sp_startswith(path, sp_cat(base, "/", NULL));
	}

	return sp_fnmatch(path, sp_replace(pattern, "**", "*"));
}

/**
 * @brief Creates the deterministic selector.
 *
 * @return The selector.
 */

struct deterministic_context_selector *deterministic_context_selector_new(void)
{
	return SP_NEW(struct deterministic_context_selector);
}

/**
 * @brief Gives the kind of a candidate's scope.
 *
 * @param item  Candidate.
 * @return The first item of its scope, NOWHERE when the scope is empty.
 */

static const char *scope_kind(const struct candidate *item)
{
	return item->scope && item->scope->len ? item->scope->items[0]
					       : CONTEXT_SELECTION_NOWHERE;
}

/**
 * @brief Gives the values of a candidate's scope, its kind left out.
 *
 * @param item  Candidate.
 * @return The values, possibly none.
 */

static struct sp_strv *scope_values(const struct candidate *item)
{
	return item->scope ? sp_strv_slice(item->scope, 1, SP_END) : sp_strv_new();
}

/**
 * @brief Says why a candidate may not be shown in this phase.
 *
 * @param item       Candidate.
 * @param workspace  Workspace of the session.
 * @param phase      Phase being selected.
 * @param allowed    Source type names the phase admits.
 * @param named      Paths the request names.
 * @return The reason; "" when the candidate may be shown.
 */

static const char *refusal(const struct candidate *item, const struct workspace_context *workspace,
			   const char *phase, const struct sp_set *allowed,
			   const struct sp_strv *named)
{
	const char *type = source_type_str(item->source_type);
	const char *kind = scope_kind(item);
	struct sp_strv *values = scope_values(item);
	size_t i, j;

	if (!sp_set_has(allowed, type))
		return sp_fmt("wrong task class: %s is not given %s", phase, type);

	if (sp_streq(kind, CONTEXT_SELECTION_NOWHERE))
		return values->len ? values->items[0] : "applies nowhere";

	if (sp_streq(kind, CONTEXT_SELECTION_PROJECTS) &&
	    sp_set_isdisjoint(sp_set_from_strv(values), workspace_context_names(workspace)))
		return sp_fmt("wrong workspace: scoped to %s, this is %s", sp_join(", ", values),
			      workspace->workspace_id);

	if (sp_streq(kind, CONTEXT_SELECTION_HOST_PATHS)) {
		bool under = false;

		for (i = 0; i < values->len && !under; i++)
			under = workspace_context_under(workspace, values->items[i]);

		if (!under)
			return sp_fmt("wrong workspace: scoped to trees under %s",
				      sp_join(", ", values));
	}

	if (item->source_type == SOURCE_TYPE_PROJECT_RULE ||
	    item->source_type == SOURCE_TYPE_EXTERNAL_CAPABILITY) {
		const struct sp_set *tasks =
			item->tasks ? item->tasks : context_selection_default_rule_tasks();

		if (sp_set_isdisjoint(tasks, static_cast<const struct sp_set*>(sp_map_get(context_selection_rule_tasks(), phase))))
			return sp_fmt("wrong task class: serves %s, not %s",
				      sp_join(", ", sp_set_sorted(tasks)), phase);
	}

	if (item->paths && item->paths->len) {
		bool hit = false;

		for (i = 0; i < item->paths->len && !hit; i++) {
			for (j = 0; j < named->len && !hit; j++)
				hit = glob_match(item->paths->items[i], named->items[j]);
		}

		if (!hit) {
			const char *names = sp_join(", ", named);

			return sp_fmt("path scope mismatch: concerns %s; the request names %s",
				      sp_join(", ", item->paths), *names ? names : "no path");
		}
	}

	if (item->source_type == SOURCE_TYPE_STANDARD_BINDING && !workspace->bound_standard)
		return "wrong standard: no standard is engaged";

	return "";
}

/**
 * @brief Says why a kept candidate belongs in this selection.
 *
 * @param item       Candidate.
 * @param workspace  Workspace of the session.
 * @return The grounds recorded in its decision.
 */

static const char *grounds(const struct candidate *item, const struct workspace_context *workspace)
{
	const char *kind = scope_kind(item);
	char *why;

	if (sp_streq(kind, CONTEXT_SELECTION_GENERIC)) {
		why = (char*)"declared generic";
	} else if (sp_streq(kind, CONTEXT_SELECTION_PROJECTS)) {
		struct sp_set *common = sp_set_intersection(sp_set_from_strv(scope_values(item)),
							    workspace_context_names(workspace));

		why = sp_fmt("scoped to %s", sp_join(", ", sp_set_sorted(common)));
	} else if (sp_streq(kind, CONTEXT_SELECTION_HOST_PATHS)) {
		why = (char*)"scoped to this tree's location";
	} else {
		why = (char*)"belongs to this workspace";
	}

	if (item->paths && item->paths->len)
		why = sp_fmt("%s; the request names a path under %s", why,
			     sp_join(", ", item->paths));

	return item->mandatory ? sp_cat(why, "; mandatory", NULL) : why;
}

/**
 * @brief Records the decision taken on a candidate.
 *
 * @param item       Candidate.
 * @param workspace  Workspace of the session.
 * @param reason     Why it was selected or rejected.
 * @param selected   Whether it was selected.
 * @return The decision.
 */

static struct context_selection_decision *decision_of(const struct candidate *item,
						      const struct workspace_context *workspace,
						      const char *reason, bool selected)
{
	struct context_selection_decision *decision = context_selection_decision_new();

	decision->item_id = item->item_id;
	decision->source_type = source_type_str(item->source_type);
	decision->source_id = item->source_id;
	decision->workspace = workspace->workspace_id;
	decision->reason = reason;
	decision->priority = candidate_rank(item);
	decision->chars = (int64_t)sp_cplen(sp_or(item->text, ""));
	decision->tokens = context_selection_estimate_tokens(item->text);
	decision->selected = selected;

	return decision;
}

/**
 * @brief Orders optional candidates for dropping: lowest rank, then longest.
 *
 * @param a    First struct candidate *.
 * @param b    Second struct candidate *.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int drop_order(const void *a, const void *b, void *ctx)
{
	const struct candidate *x = static_cast<const struct candidate*>(a), *y = static_cast<const struct candidate*>(b);
	int64_t rx = candidate_rank(x), ry = candidate_rank(y);
	int64_t lx = (int64_t)sp_cplen(sp_or(x->text, "")), ly = (int64_t)sp_cplen(sp_or(y->text, ""));

	if (rx != ry)
		return rx < ry ? -1 : 1;

	if (lx != ly)
		return lx > ly ? -1 : 1;

	return 0;
}

/**
 * @brief Drops optional items until the optional remainder fits the budget.
 *
 * Lowest priority first, the larger first on a tie.
 *
 * @param kept       struct candidate * that passed the rules.
 * @param budget     Budget.
 * @param selection  Selection receiving the decisions and the dropped ids.
 * @param workspace  Workspace of the session.
 * @return The candidates kept, in their original order.
 */

static struct sp_vec *fit(const struct sp_vec *kept, const struct budget *budget,
			  struct context_selection *selection,
			  const struct workspace_context *workspace)
{
	struct sp_vec *optional = sp_vec_new();
	struct sp_vec *result = sp_vec_new();
	struct sp_set *drop = sp_set_new();
	int64_t total = 0, available = budget_available(budget);
	size_t i;

	for (i = 0; i < kept->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(kept->items[i]);

		if (!item->mandatory) {
			sp_vec_push(optional, item);
			total += context_selection_estimate_tokens(item->text);
		}
	}

	sp_vec_sort(optional, drop_order, NULL);

	for (i = 0; i < optional->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(optional->items[i]);

		if (total <= available)
			break;

		sp_set_add(drop, item->item_id);
		total -= context_selection_estimate_tokens(item->text);
		sp_strv_push(selection->dropped_for_budget, item->item_id);
		sp_vec_push(selection->decisions,
			    decision_of(item, workspace,
					sp_fmt("budget: %lld tokens available after the mandatory "
					       "context and the output reservation",
					       (long long)available),
					false));
	}

	for (i = 0; i < kept->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(kept->items[i]);

		if (!sp_set_has(drop, item->item_id))
			sp_vec_push(result, item);
	}

	return result;
}

/**
 * @brief Selects the context one phase is shown.
 *
 * Candidates are rendered in the order given; priority decides only what a
 * tight budget drops, and mandatory items are never dropped.
 *
 * @param self        Selector.
 * @param workspace   Workspace of the session.
 * @param phase       Phase to select for.
 * @param candidates  struct candidate *, in rendering order.
 * @param request     Text of the request; NULL reads as "".
 * @param budget      Budget for optional items; NULL selects without one.
 * @return The selection; NULL with a pending error on failure.
 * @exception KeyError when the phase is unknown.
 */

struct context_selection *
deterministic_context_selector_select(struct deterministic_context_selector *self,
				      const struct workspace_context *workspace, const char *phase,
				      const struct sp_vec *candidates, const char *request,
				      const struct budget *budget)
{
	const struct sp_set *allowed = static_cast<const struct sp_set*>(sp_map_get(context_selection_policy(), phase));
	struct context_selection *selection;
	struct sp_strv *named;
	struct sp_vec *kept = sp_vec_new();
	size_t i;

	if (!allowed)
		return static_cast<struct context_selection*>(sp_raise(&KeyError, "%s", sp_repr(phase)));

	named = context_selection_request_paths(request);
	selection = context_selection_new();
	selection->phase = phase;
	selection->workspace = workspace->workspace_id;
	selection->budget = budget;

	for (i = 0; candidates && i < candidates->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(candidates->items[i]);
		const char *reason = refusal(item, workspace, phase, allowed, named);

		if (*reason)
			sp_vec_push(selection->decisions, decision_of(item, workspace, reason, false));
		else
			sp_vec_push(kept, item);
	}

	if (budget)
		kept = fit(kept, budget, selection, workspace);

	/*
	 * Rendered in the order the candidates were given, rule files in file
	 * name order; priority decides only what a tight budget drops.
	 */

	for (i = 0; i < kept->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(kept->items[i]);

		sp_vec_push(selection->selected, item);
		sp_vec_push(selection->decisions,
			    decision_of(item, workspace, grounds(item, workspace), true));
	}

	return selection;
}

/**
 * @brief Calls the deterministic selector through the selector interface.
 *
 * @param self        The struct deterministic_context_selector.
 * @param workspace   Workspace of the session.
 * @param phase       Phase to select for.
 * @param candidates  struct candidate *.
 * @param request     Text of the request.
 * @param budget      Budget; may be NULL.
 * @return The selection; NULL with a pending error.
 */

static struct context_selection *select_thunk(void *self, const struct workspace_context *workspace,
					      const char *phase, const struct sp_vec *candidates,
					      const char *request, const struct budget *budget)
{
	return deterministic_context_selector_select(static_cast<struct deterministic_context_selector*>(self), workspace, phase, candidates, request,
						     budget);
}

/**
 * @brief Presents the deterministic selector through the selector interface.
 *
 * @param self  Selector.
 * @return The interface.
 */

struct context_selector *
deterministic_context_selector_as_selector(struct deterministic_context_selector *self)
{
	struct context_selector *selector = SP_NEW(struct context_selector);

	selector->select = select_thunk;
	selector->self = self;

	return selector;
}
