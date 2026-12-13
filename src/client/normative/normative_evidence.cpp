/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Authoritative evidence about a constraint, from providers that are not the
 * model: the deterministic source predicates, and the project checks a
 * project binds to a provision.
 */

#include <client/normative/normative_evidence.h>
#include <client/normative/normative_constraints.h>
#include <client/normative/normative_predicates.h>
#include <common/sp_hash.h>

/**
 * @brief Lists the supported evidence semantics.
 *
 * @return NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED, then
 *         NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE.
 */

const struct sp_strv *normative_evidence_semantics(void)
{
	static const char *items[] = {
		NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED,
		NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE,
	};
	static const struct sp_strv semantics = { items, SP_ARRAY_LEN(items),
						  SP_ARRAY_LEN(items) };

	return &semantics;
}

/**
 * @brief Creates a binding with the defaults.
 *
 * @return A binding with NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED as
 *         semantics, "exit_zero" as success, "workspace" as scope, "" as
 *         authority, an empty provision list, requiring the final epoch and
 *         enabled; the other fields are left to the caller.
 */

struct constraint_check_binding *constraint_check_binding_new(void)
{
	struct constraint_check_binding *self = SP_NEW(struct constraint_check_binding);

	self->provisions = sp_strv_new();
	self->semantics = NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED;
	self->success = "exit_zero";
	self->requires_final_epoch = true;
	self->scope = "workspace";
	self->authority = "";
	self->enabled = true;

	return self;
}

/**
 * @brief Creates an empty declaration.
 *
 * @return A declaration whose fields are left to the caller.
 */

struct applicability_declaration *applicability_declaration_new(void)
{
	return SP_NEW(struct applicability_declaration);
}

/**
 * @brief Creates an empty run record.
 *
 * @return A record with an empty id list and "" as output tail; the other
 *         fields are left to the caller.
 */

struct constraint_check_evidence *constraint_check_evidence_new(void)
{
	struct constraint_check_evidence *self = SP_NEW(struct constraint_check_evidence);

	self->constraint_ids = sp_strv_new();
	self->output_tail = "";

	return self;
}

/**
 * @brief Creates an empty piece of evidence.
 *
 * @return Evidence with an empty fact list; the other fields are left to the caller.
 */

struct normative_evidence_evidence *normative_evidence_evidence_new(void)
{
	struct normative_evidence_evidence *self = SP_NEW(struct normative_evidence_evidence);

	self->facts = spv_list();

	return self;
}

/**
 * @brief Names the authority behind a piece of evidence.
 *
 * @param self  Evidence.
 * @return "provider:kind".
 */

char *normative_evidence_evidence_authority(const struct normative_evidence_evidence *self)
{
	return sp_fmt("%s:%s", self->provider, self->kind);
}

/**
 * @brief Writes a value as text, or a default when the value is falsy.
 *
 * @param value  Any value; NULL is None.
 * @param dflt   Text for a falsy value.
 * @return The text.
 */

static const char *str_or(const sp_val *value, const char *dflt)
{
	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

/**
 * @brief Names the type of a value, as an error message does.
 *
 * @param value  Any value.
 * @return The type name.
 */

static const char *type_name(const sp_val *value)
{
	switch (spv_kind(value)) {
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
 * @brief Reads a key of a value that has to be a dict, unless it is falsy.
 *
 * @param value  A dict, or a falsy value read as an empty dict.
 * @param key    Key to read.
 * @param out    Receives the value under the key, NULL when absent.
 * @return 0; -1 with a pending error.
 * @exception AttributeError when value is truthy and not a dict.
 */

static int get_of(const sp_val *value, const char *key, sp_val **out)
{
	*out = NULL;

	if (!spv_truthy(value))
		return 0;

	if (!spv_is_dict(value))
		return SP_RAISE_INT(&AttributeError, "'%s' object has no attribute 'get'",
				    type_name(value));

	*out = spv_get(value, key);

	return 0;
}

/**
 * @brief Gives the items an iteration over a value visits, a falsy value visiting none.
 *
 * @param value  A list, a dict (its keys), a string (its code points), or falsy.
 * @return List of the items; NULL with a pending error.
 * @exception TypeError when the value cannot be iterated.
 */

static sp_val *items_of(const sp_val *value)
{
	sp_val *items;
	size_t i, n;

	if (!spv_truthy(value) || spv_is_list(value))
		return spv_truthy(value) ? (sp_val *)value : spv_list();

	if (spv_is_dict(value))
		return spv_from_strv(spv_keys(value));

	if (spv_is_str(value)) {
		items = spv_list();
		n = sp_cplen(spv_as_str(value));

		for (i = 0; i < n; i++)
			spv_append(items, spv_str(sp_cpslice(spv_as_str(value), (int64_t)i,
							     (int64_t)i + 1)));

		return items;
	}

	return static_cast<sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable", type_name(value)));
}

/**
 * @brief Reads the "normative_checks" entries of a spec into bindings.
 *
 * @param checks       Value of "normative_checks".
 * @param standard_id  Bound standard.
 * @param revision     Bound revision.
 * @param authority    Where the spec comes from.
 * @param bindings     Receives the bindings.
 * @param problems     Receives the rejected entries.
 * @return 0; -1 with a pending error.
 */

static int load_checks(const sp_val *checks, const char *standard_id, const char *revision,
		       const char *authority, struct sp_vec *bindings, struct sp_strv *problems)
{
	sp_val *entries = items_of(checks);
	size_t index;

	if (!entries)
		return -1;

	for (index = 0; index < spv_len(entries); index++) {
		const sp_val *entry = spv_at(entries, (int64_t)index);
		char *where = sp_fmt("normative_checks[%zu]", index);
		struct constraint_check_binding *binding;
		sp_val *evidence, *listed, *value;
		struct sp_strv *provisions = sp_strv_new();
		const char *semantics, *command, *binding_id, *success;
		size_t i;

		if (!spv_is_dict(entry)) {
			sp_strv_push(problems, sp_fmt("%s: not an object", where));
			continue;
		}

		evidence = spv_get(entry, "evidence");

		if (!spv_truthy(evidence))
			evidence = spv_dict();

		listed = items_of(spv_get(entry, "provisions"));

		if (!listed)
			return -1;

		for (i = 0; i < spv_len(listed); i++) {
			const char *item = spv_to_str(spv_at(listed, (int64_t)i));

			if (*sp_strip(item))
				sp_strv_push(provisions, item);
		}

		if (get_of(evidence, "semantics", &value) < 0)
			return -1;

		semantics = sp_upper(str_or(value, NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED));
		command = sp_strip(str_or(spv_get(entry, "command"), ""));
		binding_id = sp_strip(str_or(spv_get(entry, "id"), ""));

		if (!*binding_id || !*command || !provisions->len) {
			sp_strv_push(problems,
				     sp_fmt("%s: needs an id, a command and provisions", where));
			continue;
		}

		if (get_of(evidence, "success", &value) < 0)
			return -1;

		success = str_or(value, "exit_zero");

		if (!sp_strv_contains(normative_evidence_semantics(), semantics) ||
		    !sp_streq(success, "exit_zero")) {
			sp_strv_push(problems, sp_fmt("%s (%s): unsupported evidence semantics",
						      where, binding_id));
			continue;
		}

		if (!sp_streq(str_or(spv_get(entry, "standard"), ""), standard_id) ||
		    !sp_streq(str_or(spv_get(entry, "revision"), revision), revision)) {
			sp_strv_push(problems,
				     sp_fmt("%s (%s): bound to another standard or revision", where,
					    binding_id));
			continue;
		}

		if (get_of(evidence, "kind", &value) < 0)
			return -1;

		binding = constraint_check_binding_new();
		binding->binding_id = binding_id;
		binding->standard_id = standard_id;
		binding->revision = revision;
		binding->provisions = provisions;
		binding->check_kind = str_or(value, "test");
		binding->command = command;
		binding->semantics = semantics;
		binding->requires_final_epoch = true;
		binding->scope = str_or(spv_get(entry, "scope"), "workspace");
		binding->authority = authority;
		binding->enabled = spv_has(entry, "enabled") ?
					   spv_truthy(spv_get(entry, "enabled")) : true;
		sp_vec_push(bindings, binding);
	}

	return 0;
}

/**
 * @brief Reads the "normative_applicability" entries of a spec into declarations.
 *
 * @param declared      Value of "normative_applicability".
 * @param standard_id   Bound standard.
 * @param revision      Bound revision.
 * @param authority     Where the spec comes from.
 * @param declarations  Receives the declarations.
 * @param problems      Receives the rejected entries.
 * @return 0; -1 with a pending error.
 */

static int load_applicability(const sp_val *declared, const char *standard_id,
			      const char *revision, const char *authority,
			      struct sp_vec *declarations, struct sp_strv *problems)
{
	sp_val *entries = items_of(declared);
	size_t index;

	if (!entries)
		return -1;

	for (index = 0; index < spv_len(entries); index++) {
		const sp_val *entry = spv_at(entries, (int64_t)index);
		char *where = sp_fmt("normative_applicability[%zu]", index);
		struct applicability_declaration *declaration;
		const char *status = "";

		if (spv_is_dict(entry))
			status = sp_upper(str_or(spv_get(entry, "applicability"), ""));

		if ((!sp_streq(status, "APPLICABLE") && !sp_streq(status, "NOT_APPLICABLE")) ||
		    !spv_truthy(spv_get(entry, "provision")) ||
		    !*sp_strip(str_or(spv_get(entry, "reason"), ""))) {
			sp_strv_push(problems,
				     sp_fmt("%s: needs a provision, an applicability and a reason",
					    where));
			continue;
		}

		if (!sp_streq(str_or(spv_get(entry, "standard"), standard_id), standard_id) ||
		    !sp_streq(str_or(spv_get(entry, "revision"), revision), revision)) {
			sp_strv_push(problems,
				     sp_fmt("%s: bound to another standard or revision", where));
			continue;
		}

		declaration = applicability_declaration_new();
		declaration->provision = spv_to_str(spv_get(entry, "provision"));
		declaration->status = status;
		declaration->reason = spv_to_str(spv_get(entry, "reason"));
		declaration->authority = authority;
		sp_vec_push(declarations, declaration);
	}

	return 0;
}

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
			    struct sp_vec **declarations, struct sp_strv **problems)
{
	sp_val *checks, *declared;

	*bindings = sp_vec_new();
	*declarations = sp_vec_new();
	*problems = sp_strv_new();

	if (get_of(spec, "normative_checks", &checks) < 0)
		return -1;

	if (load_checks(checks, standard_id, revision, authority, *bindings, *problems) < 0)
		return -1;

	if (get_of(spec, "normative_applicability", &declared) < 0)
		return -1;

	return load_applicability(declared, standard_id, revision, authority, *declarations,
				  *problems);
}

/**
 * @brief Creates the source predicate provider.
 *
 * @return The provider.
 */

struct source_predicate_provider *source_predicate_provider_new(void)
{
	struct source_predicate_provider *self = SP_NEW(struct source_predicate_provider);

	self->name = "predicate";

	return self;
}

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
						  const struct sp_map *files, const char *epoch)
{
	struct sp_vec *found = sp_vec_new();
	size_t i, j;

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *constraint = static_cast<const struct constraint*>(packet->constraints->items[i]);
		struct normative_evidence_evidence *item;
		struct predicate_result *result;
		const struct source_fact *where;

		if (!constraint->resolved)
			continue;

		result = normative_predicates_evaluate(constraint, files);

		if (!result) {
			if (sp_err())
				return NULL;

			continue;
		}

		if (!result->facts->len)
			return static_cast<struct sp_vec*>(sp_raise(&IndexError, "tuple index out of range"));

		where = static_cast<const struct source_fact*>(result->facts->items[0]);
		item = normative_evidence_evidence_new();
		item->constraint_id = constraint->constraint_id;
		item->provider = self->name;
		item->kind = result->predicate;
		item->status = result->holds ? "SATISFIED" : "VIOLATED";
		item->decisive = true;
		item->source_epoch = epoch;
		item->reason = sp_fmt("%s: the provision states %s, the final source gives %s "
				      "(%s:%s `%s`)",
				      result->predicate, result->expected, result->observed,
				      where->path, spv_to_str(where->line),
				      sp_cpslice(where->excerpt, 0, 80));

		for (j = 0; j < result->facts->len; j++) {
			const struct source_fact *fact = static_cast<const struct source_fact*>(result->facts->items[j]);

			spv_append(item->facts, spv_list_of(3, spv_str(fact->path), fact->line,
							    spv_str(fact->excerpt)));
		}

		sp_vec_push(found, item);
	}

	return found;
}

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
	normative_evidence_notice_fn notice, void *notice_ctx)
{
	struct project_check_provider *self = SP_NEW(struct project_check_provider);

	self->name = "check";
	self->bindings = bindings ? bindings : sp_vec_new();
	self->bound = bound;
	self->bound_ctx = bound_ctx;
	self->runner = runner;
	self->runner_ctx = runner_ctx;
	self->fingerprint = fingerprint;
	self->fingerprint_ctx = fingerprint_ctx;
	self->notice = notice;
	self->notice_ctx = notice_ctx;
	self->runs = sp_vec_new();

	return self;
}

/**
 * @brief Creates one piece of check evidence.
 *
 * @param self        Provider.
 * @param binding     Binding that ran.
 * @param constraint  Constraint it covers.
 * @param run         The run.
 * @param status      What it establishes.
 * @param decisive    Whether it is decisive.
 * @param reason      Why.
 * @return The evidence.
 */

static struct normative_evidence_evidence *
check_evidence(const struct project_check_provider *self,
	       const struct constraint_check_binding *binding, const struct constraint *constraint,
	       const struct constraint_check_evidence *run, const char *status, bool decisive,
	       const char *reason)
{
	struct normative_evidence_evidence *item = normative_evidence_evidence_new();

	item->constraint_id = constraint->constraint_id;
	item->provider = self->name;
	item->kind = binding->binding_id;
	item->status = status;
	item->decisive = decisive;
	item->source_epoch = run->source_epoch;
	item->reason = reason;

	return item;
}

/**
 * @brief Says what one run of a binding establishes about one constraint.
 *
 * @param self        Provider.
 * @param binding     Binding that ran.
 * @param constraint  Constraint it covers.
 * @param run         The run.
 * @return The evidence: decisive on a pass, and on a failure the binding
 *         makes decisive; otherwise NOT_DEMONSTRATED.
 */

static struct normative_evidence_evidence *
evidence_of(const struct project_check_provider *self,
	    const struct constraint_check_binding *binding, const struct constraint *constraint,
	    const struct constraint_check_evidence *run)
{
	char *head = sp_fmt("project check %s (`%s`)", binding->binding_id,
			    sp_cpslice(binding->command, 0, 80));
	const char *why;

	if (sp_streq(run->status, NORMATIVE_EVIDENCE_PASSED))
		return check_evidence(self, binding, constraint, run, "SATISFIED", true,
				      sp_fmt("%s passed", head));

	if (sp_streq(run->status, NORMATIVE_EVIDENCE_FAILED) &&
	    sp_streq(binding->semantics, NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE))
		return check_evidence(self, binding, constraint, run, "VIOLATED", true,
				      sp_fmt("%s failed (exit %s); its binding makes a "
					     "failure decisive",
					     head, spv_to_str(run->exit_code)));

	if (sp_streq(run->status, NORMATIVE_EVIDENCE_FAILED))
		why = sp_fmt("failed (exit %s), and its binding does not make a failure decisive",
			     spv_to_str(run->exit_code));
	else if (sp_streq(run->status, NORMATIVE_EVIDENCE_ERROR))
		why = "could not complete (infrastructure error)";
	else if (sp_streq(run->status, NORMATIVE_EVIDENCE_NOT_RUN))
		why = "did not run";
	else
		why = sp_lower(run->status);

	return check_evidence(self, binding, constraint, run, "NOT_DEMONSTRATED", false,
			      sp_fmt("%s %s", head, why));
}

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
					       const struct sp_map *files, const char *epoch)
{
	struct sp_vec *found = sp_vec_new();
	size_t b, i;

	for (b = 0; b < self->bindings->len; b++) {
		const struct constraint_check_binding *binding = static_cast<const struct constraint_check_binding*>(self->bindings->items[b]);
		struct sp_vec *constraints = self->bound(self->bound_ctx, binding);
		struct constraint_check_evidence *run;
		struct sp_strv *ids = sp_strv_new();
		const char *before, *after, *ran_on, *status, *output;
		sp_val *code;

		if (!constraints && sp_err())
			return NULL;

		if (!binding->enabled || !constraints || !constraints->len)
			continue;

		for (i = 0; i < constraints->len; i++)
			sp_strv_push(ids, ((const struct constraint *)constraints->items[i])
						  ->constraint_id);

		if (self->notice)
			self->notice(self->notice_ctx, "normative_check_started",
				     spv_dict_of("binding_id", spv_str(binding->binding_id),
						 "constraints", spv_from_strv(ids),
						 "command", spv_str(binding->command),
						 "authority", spv_str(binding->authority), NULL));

		before = self->fingerprint(self->fingerprint_ctx);

		if (!self->runner) {
			status = NORMATIVE_EVIDENCE_NOT_RUN;
			code = NULL;
			output = "no confined runner for project checks";
		} else if (self->runner(self->runner_ctx, binding->command, &status, &code,
					&output) < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			status = NORMATIVE_EVIDENCE_ERROR;
			code = NULL;
			output = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
			sp_err_clear();
		}

		after = self->fingerprint(self->fingerprint_ctx);
		ran_on = sp_streq(before, after) ? before :
						   sp_fmt("changed-by-check:%s", sp_or(after, "None"));
		output = sp_or(output, "None");
		run = constraint_check_evidence_new();
		run->binding_id = binding->binding_id;
		run->constraint_ids = ids;
		run->source_epoch = ran_on;
		run->command = binding->command;
		run->status = status;
		run->exit_code = code;
		run->output_sha256 = sp_sha256_hex(output);
		run->output_tail = sp_cpslice(output, -600, SP_END);
		sp_vec_push(self->runs, run);

		if (self->notice)
			self->notice(self->notice_ctx, "normative_check_finished",
				     spv_dict_of("binding_id", spv_str(binding->binding_id),
						 "constraints", spv_from_strv(ids),
						 "status", spv_str(status),
						 "exit_code", code,
						 "output_sha256", spv_str(run->output_sha256),
						 "source_epoch_matches",
						 spv_bool(sp_streq(ran_on, epoch)), NULL));

		for (i = 0; i < constraints->len; i++)
			sp_vec_push(found, evidence_of(self, binding, static_cast<const struct constraint*>(constraints->items[i]), run));
	}

	return found;
}
