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
static Map *policy;
static Map *rule_tasks;
static Set *default_rule_tasks;
static Set *coding_phases;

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

static Set *type_set(int count, ...)
{
	Set *set = Set::create();
	va_list ap;
	int i;

	va_start(ap, count);

	for (i = 0; i < count; i++)
		Set::add(set, source_type_names[va_arg(ap, int)]);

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
	Set *coding, *normative, *mixed_impl;

	coding = type_set(10, SOURCE_TYPE_USER_REQUEST, SOURCE_TYPE_SYSTEM_RUNTIME,
			  SOURCE_TYPE_PROJECT_RULE, SOURCE_TYPE_PROJECT_METADATA,
			  SOURCE_TYPE_BUILD_METADATA, SOURCE_TYPE_PROJECT_MEMORY,
			  SOURCE_TYPE_PROJECT_SKILL, SOURCE_TYPE_SESSION_CONTEXT,
			  SOURCE_TYPE_RETRIEVED_CORPUS, SOURCE_TYPE_STANDARD_BINDING);
	normative = type_set(6, SOURCE_TYPE_USER_REQUEST, SOURCE_TYPE_SYSTEM_RUNTIME,
			     SOURCE_TYPE_STANDARD_BINDING, SOURCE_TYPE_RETRIEVED_STANDARD,
			     SOURCE_TYPE_SESSION_CONTEXT, SOURCE_TYPE_PROJECT_RULE);

	policy = Map::create();
	policy->set(CONTEXT_SELECTION_IMPLEMENTATION,
		   coding->union_(type_set(2, SOURCE_TYPE_EXTERNAL_CAPABILITY,
						 SOURCE_TYPE_WORKSPACE_KNOWLEDGE)));
	policy->set(CONTEXT_SELECTION_GENERAL,
		   type_set(6, SOURCE_TYPE_USER_REQUEST, SOURCE_TYPE_SYSTEM_RUNTIME,
			    SOURCE_TYPE_SESSION_CONTEXT, SOURCE_TYPE_PROJECT_RULE,
			    SOURCE_TYPE_EXTERNAL_CAPABILITY, SOURCE_TYPE_WORKSPACE_KNOWLEDGE));
	policy->set(CONTEXT_SELECTION_NORMATIVE, normative);
	policy->set(CONTEXT_SELECTION_MIXED_QUESTION, coding->union_(normative));
	policy->set(CONTEXT_SELECTION_MIXED_PREPASS, normative);

	mixed_impl = coding->difference(type_set(1, SOURCE_TYPE_STANDARD_BINDING));
	mixed_impl->update(type_set(3, SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET,
					   SOURCE_TYPE_EXTERNAL_CAPABILITY,
					   SOURCE_TYPE_WORKSPACE_KNOWLEDGE));
	policy->set(CONTEXT_SELECTION_MIXED_IMPLEMENTATION, mixed_impl);
	policy->set(CONTEXT_SELECTION_MIXED_POSTCHECK,
		   type_set(1, SOURCE_TYPE_NORMATIVE_CONSTRAINT_SET));

	rule_tasks = Map::create();
	rule_tasks->set(CONTEXT_SELECTION_IMPLEMENTATION,
		   Set::of("implementation", NULL));
	rule_tasks->set(CONTEXT_SELECTION_GENERAL, Set::of("general", NULL));
	rule_tasks->set(CONTEXT_SELECTION_NORMATIVE, Set::of("normative", NULL));
	rule_tasks->set(CONTEXT_SELECTION_MIXED_QUESTION, Set::of("mixed", NULL));
	rule_tasks->set(CONTEXT_SELECTION_MIXED_PREPASS, Set::of("normative", NULL));
	rule_tasks->set(CONTEXT_SELECTION_MIXED_IMPLEMENTATION,
		   Set::of("implementation", "mixed", NULL));
	rule_tasks->set(CONTEXT_SELECTION_MIXED_POSTCHECK, Set::create());

	default_rule_tasks = Set::of("implementation", "mixed", NULL);
	coding_phases = Set::of(CONTEXT_SELECTION_IMPLEMENTATION, CONTEXT_SELECTION_GENERAL,
				  CONTEXT_SELECTION_MIXED_IMPLEMENTATION, NULL);
}

/**
 * @brief Gives what each phase may be shown, by kind of source.
 *
 * @return A map from phase to the Set * of source type names it admits.
 */

const Map *ContextSelection::policy()
{
	pthread_once(&tables_once, build_tables);

	return ::policy;
}

/**
 * @brief Gives the rule task classes each phase serves.
 *
 * @return A map from phase to the Set * of task class names.
 */

const Map *ContextSelection::rule_tasks()
{
	pthread_once(&tables_once, build_tables);

	return ::rule_tasks;
}

/**
 * @brief Gives the task classes of a rule that names none.
 *
 * @return The set "implementation", "mixed".
 */

const Set *ContextSelection::default_rule_tasks()
{
	pthread_once(&tables_once, build_tables);

	return ::default_rule_tasks;
}

/**
 * @brief Gives the default priority of a source type; higher is kept longer.
 *
 * @param type  Source type.
 * @return The priority, from 30 for session context to 100 for the request.
 */

int64_t ContextSelection::priority(enum source_type type)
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

const Set *ContextSelection::coding_phases()
{
	pthread_once(&tables_once, build_tables);

	return ::coding_phases;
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
	self->scope = Strv::of(CONTEXT_SELECTION_WORKSPACE, NULL);
	self->paths = Strv::create();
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
			      : ContextSelection::priority(self->source_type);
}

/**
 * @brief Allocates an empty decision.
 *
 * @return A zeroed decision.
 */

ContextSelectionDecision *ContextSelectionDecision::create()
{
	return SP_NEW(ContextSelectionDecision);
}

/**
 * @brief Renders a decision for the trace.
 *
 * @return A dict with the keys id, type, source, workspace, reason, priority,
 *         chars and tokens.
 */

sp_val *ContextSelectionDecision::to_dict() const
{
	return spv_dict_of("id", spv_str(this->item_id), "type", spv_str(this->source_type),
			   "source", spv_str(this->source_id), "workspace", spv_str(this->workspace),
			   "reason", spv_str(this->reason), "priority", spv_int(this->priority),
			   "chars", spv_int(this->chars), "tokens", spv_int(this->tokens), NULL);
}

/**
 * @brief Allocates an empty budget.
 *
 * @return A zeroed budget.
 */

Budget *Budget::create()
{
	return SP_NEW(Budget);
}

/**
 * @brief Gives what the budget leaves for optional context.
 *
 * @return The window less the output reservation and the mandatory tokens,
 *         never below zero.
 */

int64_t Budget::available() const
{
	int64_t left = this->window - this->output_reservation - this->mandatory_tokens;

	return left > 0 ? left : 0;
}

/**
 * @brief Allocates an empty selection.
 *
 * @return A selection with empty collections and no budget.
 */

ContextSelection *ContextSelection::create()
{
	ContextSelection *self = SP_NEW(ContextSelection);

	self->phase = "";
	self->workspace = "";
	self->selected = Vec::create();
	self->decisions = Vec::create();
	self->dropped_for_budget = Strv::create();

	return self;
}

/**
 * @brief Concatenates the text of the selected items of one bucket.
 *
 * @param bucket  Bucket name.
 * @return The texts joined in selection order, "" when the bucket is empty.
 */

char *ContextSelection::text(const char *bucket) const
{
	Buf *buf = Buf::create();
	size_t i;

	for (i = 0; i < this->selected->len; i++) {
		const struct candidate *item = static_cast<const struct candidate*>(this->selected->items[i]);

		if (sp_streq(item->bucket, bucket))
			buf->add(item->text);
	}

	return buf->str();
}

/**
 * @brief Lists the identifiers of the selected items.
 *
 * @return The identifiers, in selection order.
 */

Strv *ContextSelection::ids() const
{
	Strv *ids = Strv::create();
	size_t i;

	for (i = 0; i < this->selected->len; i++)
		ids->push(SP_VEC_AT(struct candidate, this->selected, i)->item_id);

	return ids;
}

/**
 * @brief Lists the decisions that rejected a candidate.
 *
 * @return The ContextSelectionDecision * that are not selected.
 */

Vec *ContextSelection::rejected() const
{
	Vec *rejected = Vec::create();
	size_t i;

	for (i = 0; i < this->decisions->len; i++) {
		ContextSelectionDecision *decision = static_cast<ContextSelectionDecision*>(this->decisions->items[i]);

		if (!decision->selected)
			rejected->push(decision);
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

const char *ContextSelection::primary_phase(const char *scope, bool bound)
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

Strv *ContextSelection::phases(const char *scope, bool bound, bool write)
{
	const char *first = ContextSelection::primary_phase(scope, bound);

	if (sp_streq(first, CONTEXT_SELECTION_MIXED_QUESTION) && write)
		return Strv::of(first, CONTEXT_SELECTION_MIXED_PREPASS,
				  CONTEXT_SELECTION_MIXED_IMPLEMENTATION, NULL);

	return Strv::of(first, NULL);
}

/**
 * @brief Tells whether a phase runs on the coding core.
 *
 * @param phase  Phase.
 * @param bound  Whether a standard is engaged.
 * @return true for the MIXED implementation, and for any phase but the
 *         pre-pass when no standard is engaged.
 */

bool ContextSelection::runs_on_coding_core(const char *phase, bool bound)
{
	return sp_streq(phase, CONTEXT_SELECTION_MIXED_IMPLEMENTATION) ||
	       (!bound && !sp_streq(phase, CONTEXT_SELECTION_MIXED_PREPASS));
}

/**
 * @brief Allocates an empty choice.
 *
 * @return A choice with no standard, not ambiguous.
 */

StandardChoice *StandardChoice::create()
{
	StandardChoice *self = SP_NEW(StandardChoice);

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

static StandardChoice *choice_of(const struct workspace_context_standard *standard,
					 const char *reason, bool ambiguous)
{
	StandardChoice *choice = StandardChoice::create();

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

static Set *naming_terms(const char *standard_id)
{
	char *value = sp_lower(sp_strip(sp_or(standard_id, "")));
	Strv *pieces = Re::split_p("[-_/\\s]+", 0, value, 0);
	Strv *parts = Strv::create();
	Set *terms = Set::of(value, NULL);
	size_t i;

	for (i = 0; pieces && i < pieces->len; i++) {
		if (!sp_empty(pieces->items[i]))
			parts->push(pieces->items[i]);
	}

	for (i = 0; i < parts->len; i++) {
		if (Re::search_p("[a-z]", 0, parts->items[i]) && sp_cplen(parts->items[i]) > 3)
			Set::add(terms, parts->items[i]);
	}

	for (i = 0; i + 1 < parts->len; i++) {
		Set::add(terms, sp_cat(parts->items[i], "-", parts->items[i + 1], NULL));
		Set::add(terms, sp_cat(parts->items[i], " ", parts->items[i + 1], NULL));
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

static void add_known(Vec *known, const struct workspace_context_standard *standard)
{
	size_t i;

	for (i = 0; i < known->len; i++) {
		if (same_standard(static_cast<const struct workspace_context_standard*>(known->items[i]), standard))
			return;
	}

	known->push((void *)standard);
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

StandardChoice *ContextSelection::select_standard(const WorkspaceContext *workspace,
							  const char *request, const char *phase)
{
	static const char *const using_phases[] = {
		CONTEXT_SELECTION_NORMATIVE, CONTEXT_SELECTION_MIXED_QUESTION,
		CONTEXT_SELECTION_MIXED_PREPASS, CONTEXT_SELECTION_MIXED_IMPLEMENTATION,
		CONTEXT_SELECTION_IMPLEMENTATION,
	};
	Vec *known = Vec::create();
	Vec *terms = Vec::create();
	Set *shared = Set::create();
	Strv *named = Strv::create();
	Strv *declared = Strv::create();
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
		terms->push(naming_terms(SP_VEC_AT(struct workspace_context_standard,
							  known, i)->id));

	for (i = 0; i < known->len; i++) {
		Strv *items = Set::items(static_cast<const Set*>(terms->items[i]));

		for (j = 0; j < items->len; j++) {
			int holders = 0;

			for (k = 0; k < known->len; k++)
				holders += Set::has(static_cast<const Set*>(terms->items[k]), items->items[j]);

			if (holders > 1)
				Set::add(shared, items->items[j]);
		}
	}

	text = sp_lower(sp_or(request, ""));

	for (i = 0; i < known->len; i++) {
		const struct workspace_context_standard *item = static_cast<const struct workspace_context_standard*>(known->items[i]);
		Strv *items = Set::items((static_cast<const Set*>(terms->items[i]))->difference(shared));

		for (j = 0; j < items->len; j++) {
			char *pattern = sp_cat("(?<![\\w.])", Re::escape(items->items[j]),
					       "(?![\\w])", NULL);

			if (Re::search_p(pattern, 0, text)) {
				if (!named->contains(item->id))
					named->push(item->id);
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

		if (!declared->contains(id))
			declared->push(id);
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

int64_t ContextSelection::estimate_tokens(const char *text)
{
	return (ApproximateTokenEstimator::create())->estimate(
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

Strv *ContextSelection::request_paths(const char *request)
{
	Vec *matches = Re::finditer_p(PATH_PATTERN, 0, sp_or(request, ""));
	Strv *paths = Strv::create();
	size_t i;

	for (i = 0; matches && i < matches->len; i++) {
		const char *path = Match::group(static_cast<const Match*>(matches->items[i]), 1);

		if (!paths->contains(path))
			paths->push(path);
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

DeterministicContextSelector *DeterministicContextSelector::create()
{
	return SP_NEW(DeterministicContextSelector);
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

static Strv *scope_values(const struct candidate *item)
{
	return item->scope ? Strv::slice(item->scope, 1, SP_END) : Strv::create();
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

static const char *refusal(const struct candidate *item, const WorkspaceContext *workspace,
			   const char *phase, const Set *allowed,
			   const Strv *named)
{
	const char *type = source_type_str(item->source_type);
	const char *kind = scope_kind(item);
	Strv *values = scope_values(item);
	size_t i, j;

	if (!Set::has(allowed, type))
		return sp_fmt("wrong task class: %s is not given %s", phase, type);

	if (sp_streq(kind, CONTEXT_SELECTION_NOWHERE))
		return values->len ? values->items[0] : "applies nowhere";

	if (sp_streq(kind, CONTEXT_SELECTION_PROJECTS) &&
	    (Set::from_strv(values))->isdisjoint(workspace->names()))
		return sp_fmt("wrong workspace: scoped to %s, this is %s", sp_join(", ", values),
			      workspace->workspace_id);

	if (sp_streq(kind, CONTEXT_SELECTION_HOST_PATHS)) {
		bool under = false;

		for (i = 0; i < values->len && !under; i++)
			under = workspace->under(values->items[i]);

		if (!under)
			return sp_fmt("wrong workspace: scoped to trees under %s",
				      sp_join(", ", values));
	}

	if (item->source_type == SOURCE_TYPE_PROJECT_RULE ||
	    item->source_type == SOURCE_TYPE_EXTERNAL_CAPABILITY) {
		const Set *tasks =
			item->tasks ? item->tasks : ContextSelection::default_rule_tasks();

		if (tasks->isdisjoint(static_cast<const Set*>((ContextSelection::rule_tasks())->get(phase))))
			return sp_fmt("wrong task class: serves %s, not %s",
				      sp_join(", ", tasks->sorted()), phase);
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

static const char *grounds(const struct candidate *item, const WorkspaceContext *workspace)
{
	const char *kind = scope_kind(item);
	char *why;

	if (sp_streq(kind, CONTEXT_SELECTION_GENERIC)) {
		why = (char*)"declared generic";
	} else if (sp_streq(kind, CONTEXT_SELECTION_PROJECTS)) {
		Set *common = (Set::from_strv(scope_values(item)))->intersection(
							    workspace->names());

		why = sp_fmt("scoped to %s", sp_join(", ", common->sorted()));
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

static ContextSelectionDecision *decision_of(const struct candidate *item,
						      const WorkspaceContext *workspace,
						      const char *reason, bool selected)
{
	ContextSelectionDecision *decision = ContextSelectionDecision::create();

	decision->item_id = item->item_id;
	decision->source_type = source_type_str(item->source_type);
	decision->source_id = item->source_id;
	decision->workspace = workspace->workspace_id;
	decision->reason = reason;
	decision->priority = candidate_rank(item);
	decision->chars = (int64_t)sp_cplen(sp_or(item->text, ""));
	decision->tokens = ContextSelection::estimate_tokens(item->text);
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

static Vec *fit(const Vec *kept, const Budget *budget,
			  ContextSelection *selection,
			  const WorkspaceContext *workspace)
{
	Vec *optional = Vec::create();
	Vec *result = Vec::create();
	Set *drop = Set::create();
	int64_t total = 0, available = budget->available();
	size_t i;

	for (i = 0; i < kept->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(kept->items[i]);

		if (!item->mandatory) {
			optional->push(item);
			total += ContextSelection::estimate_tokens(item->text);
		}
	}

	optional->sort(drop_order, NULL);

	for (i = 0; i < optional->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(optional->items[i]);

		if (total <= available)
			break;

		Set::add(drop, item->item_id);
		total -= ContextSelection::estimate_tokens(item->text);
		selection->dropped_for_budget->push(item->item_id);
		selection->decisions->push(
			    decision_of(item, workspace,
					sp_fmt("budget: %lld tokens available after the mandatory "
					       "context and the output reservation",
					       (long long)available),
					false));
	}

	for (i = 0; i < kept->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(kept->items[i]);

		if (!Set::has(drop, item->item_id))
			result->push(item);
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

ContextSelection *
deterministic_context_selector_select(DeterministicContextSelector *self,
				      const WorkspaceContext *workspace, const char *phase,
				      const Vec *candidates, const char *request,
				      const Budget *budget)
{
	const Set *allowed = static_cast<const Set*>((ContextSelection::policy())->get(phase));
	ContextSelection *selection;
	Strv *named;
	Vec *kept = Vec::create();
	size_t i;

	if (!allowed)
		return static_cast<ContextSelection*>(sp_raise(&KeyError, "%s", sp_repr(phase)));

	named = ContextSelection::request_paths(request);
	selection = ContextSelection::create();
	selection->phase = phase;
	selection->workspace = workspace->workspace_id;
	selection->budget = budget;

	for (i = 0; candidates && i < candidates->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(candidates->items[i]);
		const char *reason = refusal(item, workspace, phase, allowed, named);

		if (*reason)
			selection->decisions->push(decision_of(item, workspace, reason, false));
		else
			kept->push(item);
	}

	if (budget)
		kept = fit(kept, budget, selection, workspace);

	/*
	 * Rendered in the order the candidates were given, rule files in file
	 * name order; priority decides only what a tight budget drops.
	 */

	for (i = 0; i < kept->len; i++) {
		struct candidate *item = static_cast<struct candidate*>(kept->items[i]);

		selection->selected->push(item);
		selection->decisions->push(
			    decision_of(item, workspace, grounds(item, workspace), true));
	}

	return selection;
}

/**
 * @brief Calls the deterministic selector through the selector interface.
 *
 * @param self        The DeterministicContextSelector.
 * @param workspace   Workspace of the session.
 * @param phase       Phase to select for.
 * @param candidates  struct candidate *.
 * @param request     Text of the request.
 * @param budget      Budget; may be NULL.
 * @return The selection; NULL with a pending error.
 */

static ContextSelection *select_thunk(void *self, const WorkspaceContext *workspace,
					      const char *phase, const Vec *candidates,
					      const char *request, const Budget *budget)
{
	return deterministic_context_selector_select(static_cast<DeterministicContextSelector*>(self), workspace, phase, candidates, request,
						     budget);
}

/**
 * @brief Presents the deterministic selector through the selector interface.
 *
 * @param self  Selector.
 * @return The interface.
 */

struct context_selector *
deterministic_context_selector_as_selector(DeterministicContextSelector *self)
{
	struct context_selector *selector = SP_NEW(struct context_selector);

	selector->select = select_thunk;
	selector->self = self;

	return selector;
}
