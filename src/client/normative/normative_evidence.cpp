/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

const Strv *normative_evidence_semantics(void)
{
	static const char *items[] = {
		NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED,
		NORMATIVE_EVIDENCE_PASS_AND_FAIL_DECISIVE,
	};
	static const Strv semantics = { items, SP_ARRAY_LEN(items),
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

ConstraintCheckBinding *ConstraintCheckBinding::create()
{
	ConstraintCheckBinding *self = SP_NEW(ConstraintCheckBinding);

	self->provisions = Strv::create();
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

ApplicabilityDeclaration *ApplicabilityDeclaration::create()
{
	return SP_NEW(ApplicabilityDeclaration);
}

/**
 * @brief Creates an empty run record.
 *
 * @return A record with an empty id list and "" as output tail; the other
 *         fields are left to the caller.
 */

ConstraintCheckEvidence *ConstraintCheckEvidence::create()
{
	ConstraintCheckEvidence *self = SP_NEW(ConstraintCheckEvidence);

	self->constraint_ids = Strv::create();
	self->output_tail = "";

	return self;
}

/**
 * @brief Creates an empty piece of evidence.
 *
 * @return Evidence with an empty fact list; the other fields are left to the caller.
 */

NormativeEvidenceEvidence *NormativeEvidenceEvidence::create()
{
	NormativeEvidenceEvidence *self = SP_NEW(NormativeEvidenceEvidence);

	self->facts = spv_list();

	return self;
}

/**
 * @brief Names the authority behind a piece of evidence.
 *
 * @return "provider:kind".
 */

char *NormativeEvidenceEvidence::authority() const
{
	return sp_fmt("%s:%s", this->provider, this->kind);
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
		       const char *authority, Vec *bindings, Strv *problems)
{
	sp_val *entries = items_of(checks);
	size_t index;

	if (!entries)
		return -1;

	for (index = 0; index < spv_len(entries); index++) {
		const sp_val *entry = spv_at(entries, (int64_t)index);
		char *where = sp_fmt("normative_checks[%zu]", index);
		ConstraintCheckBinding *binding;
		sp_val *evidence, *listed, *value;
		Strv *provisions = Strv::create();
		const char *semantics, *command, *binding_id, *success;
		size_t i;

		if (!spv_is_dict(entry)) {
			problems->push(sp_fmt("%s: not an object", where));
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
				provisions->push(item);
		}

		if (get_of(evidence, "semantics", &value) < 0)
			return -1;

		semantics = sp_upper(str_or(value, NORMATIVE_EVIDENCE_PASS_ESTABLISHES_SATISFIED));
		command = sp_strip(str_or(spv_get(entry, "command"), ""));
		binding_id = sp_strip(str_or(spv_get(entry, "id"), ""));

		if (!*binding_id || !*command || !provisions->len) {
			problems->push(
				     sp_fmt("%s: needs an id, a command and provisions", where));
			continue;
		}

		if (get_of(evidence, "success", &value) < 0)
			return -1;

		success = str_or(value, "exit_zero");

		if (!normative_evidence_semantics()->contains(semantics) ||
		    !sp_streq(success, "exit_zero")) {
			problems->push(sp_fmt("%s (%s): unsupported evidence semantics",
						      where, binding_id));
			continue;
		}

		if (!sp_streq(str_or(spv_get(entry, "standard"), ""), standard_id) ||
		    !sp_streq(str_or(spv_get(entry, "revision"), revision), revision)) {
			problems->push(
				     sp_fmt("%s (%s): bound to another standard or revision", where,
					    binding_id));
			continue;
		}

		if (get_of(evidence, "kind", &value) < 0)
			return -1;

		binding = ConstraintCheckBinding::create();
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
		bindings->push(binding);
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
			      Vec *declarations, Strv *problems)
{
	sp_val *entries = items_of(declared);
	size_t index;

	if (!entries)
		return -1;

	for (index = 0; index < spv_len(entries); index++) {
		const sp_val *entry = spv_at(entries, (int64_t)index);
		char *where = sp_fmt("normative_applicability[%zu]", index);
		ApplicabilityDeclaration *declaration;
		const char *status = "";

		if (spv_is_dict(entry))
			status = sp_upper(str_or(spv_get(entry, "applicability"), ""));

		if ((!sp_streq(status, "APPLICABLE") && !sp_streq(status, "NOT_APPLICABLE")) ||
		    !spv_truthy(spv_get(entry, "provision")) ||
		    !*sp_strip(str_or(spv_get(entry, "reason"), ""))) {
			problems->push(
				     sp_fmt("%s: needs a provision, an applicability and a reason",
					    where));
			continue;
		}

		if (!sp_streq(str_or(spv_get(entry, "standard"), standard_id), standard_id) ||
		    !sp_streq(str_or(spv_get(entry, "revision"), revision), revision)) {
			problems->push(
				     sp_fmt("%s: bound to another standard or revision", where));
			continue;
		}

		declaration = ApplicabilityDeclaration::create();
		declaration->provision = spv_to_str(spv_get(entry, "provision"));
		declaration->status = status;
		declaration->reason = spv_to_str(spv_get(entry, "reason"));
		declaration->authority = authority;
		declarations->push(declaration);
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
 * @param bindings      Receives a vector of ConstraintCheckBinding *.
 * @param declarations  Receives a vector of ApplicabilityDeclaration *.
 * @param problems      Receives one line per rejected entry.
 * @return 0; -1 with a pending error on failure.
 * @exception AttributeError when the spec, or the "evidence" of an entry, is
 *            not a dict.
 */

int normative_evidence_load(const sp_val *spec, const char *standard_id, const char *revision,
			    const char *authority, Vec **bindings,
			    Vec **declarations, Strv **problems)
{
	sp_val *checks, *declared;

	*bindings = Vec::create();
	*declarations = Vec::create();
	*problems = Strv::create();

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

SourcePredicateProvider *SourcePredicateProvider::create()
{
	SourcePredicateProvider *self = SP_NEW(SourcePredicateProvider);

	self->name = "predicate";

	return self;
}

/**
 * @brief Evaluates the predicates of every resolved constraint of a packet.
 *
 * A constraint no predicate can decide contributes nothing.
 *
 * @param packet  Constraint packet.
 * @param files   Final text of the source files (path -> const char *).
 * @param epoch   Source epoch the files were read at.
 * @return Vector of NormativeEvidenceEvidence *, each decisive; NULL
 *         with a pending error on failure.
 */

Vec *SourcePredicateProvider::evidence(const NormativeConstraintSet *packet,
						 const Map *files, const char *epoch)
{
	Vec *found = Vec::create();
	size_t i, j;

	for (i = 0; i < packet->constraints->len; i++) {
		const Constraint *constraint = static_cast<const Constraint*>(packet->constraints->items[i]);
		NormativeEvidenceEvidence *item;
		PredicateResult *result;
		const SourceFact *where;

		if (!constraint->resolved)
			continue;

		result = normative_predicates_evaluate(constraint, files);

		if (!result) {
			if (sp_err())
				return NULL;

			continue;
		}

		if (!result->facts->len)
			return static_cast<Vec*>(sp_raise(&IndexError, "tuple index out of range"));

		where = static_cast<const SourceFact*>(result->facts->items[0]);
		item = NormativeEvidenceEvidence::create();
		item->constraint_id = constraint->constraint_id;
		item->provider = this->name;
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
			const SourceFact *fact = static_cast<const SourceFact*>(result->facts->items[j]);

			spv_append(item->facts, spv_list_of(3, spv_str(fact->path), fact->line,
							    spv_str(fact->excerpt)));
		}

		found->push(item);
	}

	return found;
}

/**
 * @brief Creates a project check provider.
 *
 * @param bindings         Vector of ConstraintCheckBinding *; may be NULL.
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

ProjectCheckProvider *ProjectCheckProvider::create(Vec *bindings,
							    normative_evidence_bound_fn bound,
							    void *bound_ctx,
							    normative_evidence_runner_fn runner,
							    void *runner_ctx,
							    normative_evidence_fingerprint_fn fingerprint,
							    void *fingerprint_ctx,
							    normative_evidence_notice_fn notice,
							    void *notice_ctx)
{
	ProjectCheckProvider *self = SP_NEW(ProjectCheckProvider);

	self->name = "check";
	self->bindings = bindings ? bindings : Vec::create();
	self->bound = bound;
	self->bound_ctx = bound_ctx;
	self->runner = runner;
	self->runner_ctx = runner_ctx;
	self->fingerprint = fingerprint;
	self->fingerprint_ctx = fingerprint_ctx;
	self->notice = notice;
	self->notice_ctx = notice_ctx;
	self->runs = Vec::create();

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

static NormativeEvidenceEvidence *
check_evidence(const ProjectCheckProvider *self,
	       const ConstraintCheckBinding *binding, const Constraint *constraint,
	       const ConstraintCheckEvidence *run, const char *status, bool decisive,
	       const char *reason)
{
	NormativeEvidenceEvidence *item = NormativeEvidenceEvidence::create();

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

static NormativeEvidenceEvidence *
evidence_of(const ProjectCheckProvider *self,
	    const ConstraintCheckBinding *binding, const Constraint *constraint,
	    const ConstraintCheckEvidence *run)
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
 * @param packet  Constraint packet; unused, the bound callback names the constraints.
 * @param files   Final text of the source files; unused.
 * @param epoch   Source epoch the caller read the files at.
 * @return Vector of NormativeEvidenceEvidence *, one per covered
 *         constraint and binding; NULL with a pending error on failure.
 */

Vec *ProjectCheckProvider::evidence(const NormativeConstraintSet *packet,
					      const Map *files, const char *epoch)
{
	Vec *found = Vec::create();
	size_t b, i;

	for (b = 0; b < this->bindings->len; b++) {
		const ConstraintCheckBinding *binding = static_cast<const ConstraintCheckBinding*>(this->bindings->items[b]);
		Vec *constraints = this->bound(this->bound_ctx, binding);
		ConstraintCheckEvidence *run;
		Strv *ids = Strv::create();
		const char *before, *after, *ran_on, *status, *output;
		sp_val *code;

		if (!constraints && sp_err())
			return NULL;

		if (!binding->enabled || !constraints || !constraints->len)
			continue;

		for (i = 0; i < constraints->len; i++)
			ids->push(((const Constraint *)constraints->items[i])
						  ->constraint_id);

		if (this->notice)
			this->notice(this->notice_ctx, "normative_check_started",
				     spv_dict_of("binding_id", spv_str(binding->binding_id),
						 "constraints", spv_from_strv(ids),
						 "command", spv_str(binding->command),
						 "authority", spv_str(binding->authority), NULL));

		before = this->fingerprint(this->fingerprint_ctx);

		if (!this->runner) {
			status = NORMATIVE_EVIDENCE_NOT_RUN;
			code = NULL;
			output = "no confined runner for project checks";
		} else if (this->runner(this->runner_ctx, binding->command, &status, &code,
					&output) < 0) {
			if (!sp_err_is(&Exception))
				return NULL;

			status = NORMATIVE_EVIDENCE_ERROR;
			code = NULL;
			output = sp_fmt("%s: %s", sp_err_type()->name, sp_err_msg());
			sp_err_clear();
		}

		after = this->fingerprint(this->fingerprint_ctx);
		ran_on = sp_streq(before, after) ? before :
						   sp_fmt("changed-by-check:%s", sp_or(after, "None"));
		output = sp_or(output, "None");
		run = ConstraintCheckEvidence::create();
		run->binding_id = binding->binding_id;
		run->constraint_ids = ids;
		run->source_epoch = ran_on;
		run->command = binding->command;
		run->status = status;
		run->exit_code = code;
		run->output_sha256 = sp_sha256_hex(output);
		run->output_tail = sp_cpslice(output, -600, SP_END);
		this->runs->push(run);

		if (this->notice)
			this->notice(this->notice_ctx, "normative_check_finished",
				     spv_dict_of("binding_id", spv_str(binding->binding_id),
						 "constraints", spv_from_strv(ids),
						 "status", spv_str(status),
						 "exit_code", code,
						 "output_sha256", spv_str(run->output_sha256),
						 "source_epoch_matches",
						 spv_bool(sp_streq(ran_on, epoch)), NULL));

		for (i = 0; i < constraints->len; i++)
			found->push(evidence_of(this, binding, static_cast<const Constraint*>(constraints->items[i]), run));
	}

	return found;
}
