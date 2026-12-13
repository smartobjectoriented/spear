/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a bound standard asks of a change: the packet of constraints the
 * coding core works from, and the judgement of the final source against it.
 */

#include <stdio.h>

#include <client/normative/normative_constraints.h>
#include <client/normative/normative_coverage.h>
#include <client/normative/normative_evidence.h>
#include <client/normative/normative_force.h>
#include <client/normative/normative_predicates.h>
#include <client/normative/provision_identity.h>
#include <client/normative/requirement_set.h>
#include <client/completion/verdict.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>

#define STATEMENT_CHARS 400
#define SOURCE_CHARS 60000

/* Counts as a provision states them, verbatim: "exactly four", "at least 2". */

#define CARDINALITY                                                                     \
	"\\b(?:exactly|only|at\\s+least|at\\s+most|no\\s+more\\s+than|no\\s+fewer\\s+than|" \
	"not\\s+more\\s+than|not\\s+less\\s+than|up\\s+to|one\\s+and\\s+only|a\\s+single|" \
	"one\\s+or\\s+more|zero\\s+or\\s+more)\\s+(?:one|two|three|four|five|six|seven|"   \
	"eight|nine|ten|\\d+)\\b(?:\\s+(?:of\\b|entries|entry|elements?|items?|bits?|"     \
	"words?|bytes?|packets?|fields?|values?|times?))?"

/* Values and positions a provision names, verbatim. */

#define VALUES                                                                \
	"\\bbits?\\s+\\d+(?:\\s*(?:-|to|through|and)\\s*\\d+)?\\b"           \
	"|\\b(?:shall|must|should|may)\\s+(?:be\\s+)?(?:set\\s+to|equal(?:\\s+to)?|be)\\s+" \
	"(?:0x[0-9A-Fa-f]+|\\d+|'[^']{1,40}'|\"[^\"]{1,40}\")"                \
	"|\\b0x[0-9A-Fa-f]+\\b"

/*
 * Identifiers a provision names: CamelCase or upper-case words with a capital
 * inside them, which is how documents spell field and register names.
 */

#define IDENTIFIER "\\b[A-Z][a-z0-9]*[A-Z][A-Za-z0-9_]*\\b|\\b[A-Z]{2,}[0-9_]*[A-Z0-9]\\b"

/* A sentence that says the change complies with something. */

#define COMPLIANCE                                                                      \
	"\\b(?:complian\\w*|compli(?:es|ed)|comply|conform\\w*|meets?\\s+(?:the\\s+|all\\s+)?" \
	"(?:standard|spec\\w*|requirements?|provisions?|rules?)|satisf(?:ies|ied|y)\\s+"    \
	"(?:the\\s+|all\\s+)?"                                                              \
	"(?:standard|spec\\w*|requirements?|provisions?|rules?|constraints?)|"              \
	"in\\s+accordance\\s+with)\\b|✓|✔"
#define HEDGED "\\b(?:not|n't|unverified|should|may|might|could|would|if|unless|once)\\b"
#define SPLIT "(?<=[.!?])\\s+(?=[A-Z0-9`*(\\[])|\\n"

const char *const normative_constraints_verifier_system =
	"You check source code against normative constraints from a standard. You "
	"see the constraints and the final source, nothing else. For each "
	"constraint give one status:\n"
	"SATISFIED - the final source does what the constraint requires, as stated.\n"
	"VIOLATED - the final source contradicts it. In particular: a MAY made "
	"mandatory; a conditional requirement applied without its condition; a "
	"count implemented differently from how it is stated (exactly four is not "
	"at least four); a value, bit or identifier other than the stated one.\n"
	"NOT_DEMONSTRATED - the source shown neither shows it nor contradicts it.\n"
	"NOT_APPLICABLE - the change does not touch what the constraint governs.\n"
	"AMBIGUOUS - the constraint itself cannot be read one way.\n"
	"SATISFIED and VIOLATED must cite evidence: the file, the line number and "
	"that line's exact text as shown. Answer with JSON only: "
	"{\"constraints\": [{\"id\": \"C1\", \"status\": \"...\", \"reason\": "
	"\"one sentence\", \"evidence\": [{\"file\": \"...\", \"line\": 1, "
	"\"text\": \"...\"}]}]}";

const char *const normative_constraints_confirm_system =
	"A first check claimed that source code violates a normative constraint "
	"from a standard. Decide whether that violation is real. The constraint "
	"is about the identifiers, values, counts and condition it names: a bit, "
	"field or case it does not name cannot violate it. What it names, it "
	"names exactly -- and these ARE violations: a MAY made mandatory (the "
	"code requires it, rejects its absence or always forces it); a "
	"conditional requirement applied when its condition does not hold; a "
	"count different from the one stated anywhere it is built, checked or "
	"accepted (exactly four is not at least four); a value, bit or identifier "
	"other than the stated one. Answer the constraint's checks, tracing the "
	"code paths that matter. CONFIRMED if the code contradicts the "
	"constraint as stated; otherwise REFUTED. Answer with JSON only: "
	"{\"verdict\": \"CONFIRMED\" or \"REFUTED\", \"reason\": \"one or two "
	"sentences\"}.";

/**
 * @brief Lists every status.
 *
 * @return The six NORMATIVE_CONSTRAINTS_* statuses, in declaration order.
 */

const struct sp_strv *normative_constraints_statuses(void)
{
	static const char *items[] = {
		NORMATIVE_CONSTRAINTS_SATISFIED,      NORMATIVE_CONSTRAINTS_VIOLATED,
		NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED, NORMATIVE_CONSTRAINTS_NOT_APPLICABLE,
		NORMATIVE_CONSTRAINTS_AMBIGUOUS,      NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT,
	};
	static const struct sp_strv statuses = { items, SP_ARRAY_LEN(items),
						 SP_ARRAY_LEN(items) };

	return &statuses;
}

/**
 * @brief Names the modality a force carries in a packet.
 *
 * @param force  Force level.
 * @return "SHALL", "SHOULD" or "MAY"; NULL for the informative force or any
 *         other value.
 */

static const char *modality_of(int64_t force)
{
	switch (force) {
	case NORMATIVE_FORCE_REQUIREMENT_FORCE:
		return "SHALL";
	case NORMATIVE_FORCE_RECOMMENDATION_FORCE:
		return "SHOULD";
	case NORMATIVE_FORCE_PERMISSION_FORCE:
		return "MAY";
	default:
		return NULL;
	}
}

/**
 * @brief Tells whether a phrase is a modal word or a connective, not an identifier.
 *
 * @param phrase  Phrase in upper case.
 * @return True for SHALL, MUST, SHOULD, MAY, NOT, AND, OR and THE.
 */

static bool not_identifier(const char *phrase)
{
	static const char *const words[] = { "SHALL", "MUST", "SHOULD", "MAY",
					     "NOT",   "AND",  "OR",     "THE" };
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(words); i++) {
		if (sp_streq(words[i], phrase))
			return true;
	}

	return false;
}

/**
 * @brief Collapses the whitespace runs of a text into single blanks.
 *
 * @param text  Text; NULL reads as empty.
 * @return The words joined by one blank.
 */

static char *collapse(const char *text)
{
	return sp_join(" ", sp_split(sp_or(text, ""), NULL));
}

/**
 * @brief Creates a constraint with the defaults.
 *
 * @return A resolved constraint of origin "CITED" and applicability
 *         "UNRESOLVED", with empty lists and "" for its other optional texts;
 *         the fields from constraint_id to requirement are left to the caller.
 */

struct constraint *constraint_new(void)
{
	struct constraint *self = SP_NEW(struct constraint);

	self->condition = "";
	self->cardinality = sp_strv_new();
	self->values = sp_strv_new();
	self->identifiers = sp_strv_new();
	self->resolved = true;
	self->unresolved_reason = "";
	self->origin = "CITED";
	self->coverage_reason = "";
	self->source_relation = "";
	self->originating = "";
	self->applicability = "UNRESOLVED";
	self->applicability_basis = "";
	self->applicability_advisory = "";

	return self;
}

/**
 * @brief Says what the modality, condition and count mean for an implementation.
 *
 * @param self  Constraint.
 * @return The sentence the coding core reads; NULL with a pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

char *constraint_implication(const struct constraint *self)
{
	const char *what;

	if (!self->resolved)
		return sp_strdup("Unresolved in the standard as stored: do not guess an "
				 "implementation for it.");

	if (sp_streq(self->modality, "SHALL"))
		what = "Required: the implementation must do what the provision states.";
	else if (sp_streq(self->modality, "SHOULD"))
		what = "Recommended: follow it unless there is a stated reason not to; "
		       "it is not a hard requirement.";
	else if (sp_streq(self->modality, "MAY"))
		what = "Permitted, not required: the implementation must not make it "
		       "mandatory, and must still work when it is absent or not done.";
	else
		return static_cast<char*>(sp_raise(&KeyError, "%s", sp_repr(sp_or(self->modality, "None"))));

	if (!sp_empty(self->condition))
		what = sp_fmt("%s It applies only under its condition (%s); do not apply it "
			      "unconditionally.",
			      what, self->condition);

	if (self->cardinality->len)
		what = sp_fmt("%s Keep the count exactly as stated: %s.", what,
			      sp_join("; ", self->cardinality));

	return sp_strdup(what);
}

/**
 * @brief Renders a constraint as a dict.
 *
 * @param self  Constraint.
 * @return Dict with "id" for the constraint id, the other fields under their
 *         own names and "implication"; NULL with a pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *constraint_to_val(const struct constraint *self)
{
	char *implication = constraint_implication(self);

	if (!implication)
		return NULL;

	return spv_dict_of("id", spv_str(self->constraint_id),
			   "provision", spv_str(self->provision),
			   "instance_id", spv_str(self->instance_id),
			   "source_id", spv_str(self->source_id),
			   "page", self->page,
			   "modality", spv_str(self->modality),
			   "requirement", spv_str(self->requirement),
			   "condition", spv_str(self->condition),
			   "cardinality", spv_from_strv(self->cardinality),
			   "values", spv_from_strv(self->values),
			   "identifiers", spv_from_strv(self->identifiers),
			   "resolved", spv_bool(self->resolved),
			   "unresolved_reason", spv_str(self->unresolved_reason),
			   "implication", spv_str(implication),
			   "origin", spv_str(self->origin),
			   "coverage_reason", spv_str(self->coverage_reason),
			   "source_relation", spv_str(self->source_relation),
			   "originating", spv_str(self->originating),
			   "applicability", spv_str(self->applicability),
			   "applicability_basis", spv_str(self->applicability_basis),
			   "applicability_advisory", spv_str(self->applicability_advisory),
			   NULL);
}

/**
 * @brief Creates a packet with the defaults.
 *
 * @return A packet without constraints, of incomplete coverage, with "" as
 *         coverage reason and 0 retrieved; the identifying fields are left to
 *         the caller.
 */

struct normative_constraint_set *normative_constraint_set_new(void)
{
	struct normative_constraint_set *self = SP_NEW(struct normative_constraint_set);

	self->constraints = sp_vec_new();
	self->coverage_reason = "";

	return self;
}

/**
 * @brief Finds a constraint of the packet.
 *
 * @param self           Packet.
 * @param constraint_id  Constraint id, e.g. "C1".
 * @return The constraint, NULL when the packet has none with this id.
 */

struct constraint *normative_constraint_set_get(const struct normative_constraint_set *self,
						const char *constraint_id)
{
	size_t i;

	for (i = 0; i < self->constraints->len; i++) {
		struct constraint *item = static_cast<struct constraint*>(self->constraints->items[i]);

		if (sp_streq(item->constraint_id, constraint_id))
			return item;
	}

	return NULL;
}

/**
 * @brief Renders a packet as a dict.
 *
 * @param self  Packet.
 * @return Dict of its fields, the constraints as a list of dicts; NULL with a
 *         pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *normative_constraint_set_to_val(const struct normative_constraint_set *self)
{
	sp_val *constraints = spv_list();
	size_t i;

	for (i = 0; i < self->constraints->len; i++) {
		sp_val *item = constraint_to_val(static_cast<const struct constraint*>(self->constraints->items[i]));

		if (!item)
			return NULL;

		spv_append(constraints, item);
	}

	return spv_dict_of("set_id", spv_str(self->set_id),
			   "standard_id", spv_str(self->standard_id),
			   "revision", spv_str(self->revision),
			   "objective", spv_str(self->objective),
			   "coverage_complete", spv_bool(self->coverage_complete),
			   "coverage_reason", spv_str(self->coverage_reason),
			   "retrieved", spv_int(self->retrieved),
			   "constraints", constraints, NULL);
}

/**
 * @brief Collects the phrases a pattern finds in a text, verbatim.
 *
 * Blanks are collapsed; modal words and connectives are dropped, and each
 * phrase is kept once.
 *
 * @param pattern  Regular expression source.
 * @param flags    Its flags.
 * @param text     Text to scan.
 * @param limit    Most phrases to keep.
 * @return The phrases, in order of first occurrence.
 */

static struct sp_strv *verbatim(const char *pattern, int flags, const char *text, int64_t limit)
{
	struct sp_vec *matches = sp_re_finditer_p(pattern, flags, text);
	struct sp_strv *found = sp_strv_new();
	size_t i;

	for (i = 0; matches && i < matches->len; i++) {
		char *phrase = collapse(sp_match_group(static_cast<const struct sp_match*>(matches->items[i]), 0));

		if (!not_identifier(sp_upper(phrase)) && !sp_strv_contains(found, phrase))
			sp_strv_push(found, phrase);
	}

	return sp_strv_slice(found, 0, limit);
}

/**
 * @brief Builds the constraint a provision record states.
 *
 * The force comes from the record, never from prose. A record that needs
 * review, or that the store could not establish as a declaration, is carried
 * as unresolved.
 *
 * @param record         Provision record.
 * @param constraint_id  Id to give the constraint.
 * @return The constraint; NULL, without error, for an informative provision
 *         or one without text.
 */

struct constraint *normative_constraints_constraint_from(const struct provision_record *record,
							 const char *constraint_id)
{
	struct constraint *self;
	struct provision_instance_id *identity;
	struct sp_strv *members, *identifiers;
	const char *modality, *status, *unresolved = "", *instance;
	int64_t force;
	char *text;

	force = provision_record_effective_force(record);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	text = collapse(record->text);
	modality = modality_of(force);

	if (!modality || !*text)
		return NULL;

	status = sp_upper(sp_or(record->declaration_status, ""));

	if (record->needs_review)
		unresolved = "the store marks this provision as needing review";
	else if (sp_streq(status, "CANDIDATE"))
		unresolved = "the store could not establish this as a declared provision";

	identity = provision_record_instance_id(record);

	if (identity) {
		instance = provision_instance_id_str(identity);
	} else {
		sp_err_clear();
		instance = "";
	}

	members = requirement_set_family_of(text);
	identifiers = sp_strv_copy(members);
	sp_strv_extend(identifiers, verbatim(IDENTIFIER, 0, text, 8));

	self = constraint_new();
	self->constraint_id = constraint_id;
	self->provision = provision_identity_key_str(record->key);
	self->instance_id = instance;
	self->source_id = sp_or(record->source_id, "");
	self->page = record->page;
	self->modality = modality;
	self->requirement = sp_cpslice(text, 0, STATEMENT_CHARS);
	self->condition = requirement_set_trigger_of(text);
	self->cardinality = verbatim(CARDINALITY, SP_RE_I, text, 6);
	self->values = verbatim(VALUES, SP_RE_I, text, 6);
	self->identifiers = sp_strv_slice(sp_strv_unique(identifiers), 0, 8);
	self->resolved = !*unresolved;
	self->unresolved_reason = unresolved;

	return self;
}

/**
 * @brief Gives the sort key of a record in document order.
 *
 * The numbers of the printed key, so 4.2.1-2 sorts before 4.2.1-10; a key
 * without numbers sorts last. The key itself breaks ties.
 *
 * @param record  Provision record.
 * @return List of the list of numbers and the key.
 */

static sp_val *provision_order(const struct provision_record *record)
{
	char *key = provision_identity_key_str(record->key);
	struct sp_strv *parts = sp_re_findall_p("\\d+", 0, key);
	sp_val *numbers = spv_list();
	size_t i;

	for (i = 0; i < parts->len; i++)
		spv_append(numbers, spv_int(sp_to_int(parts->items[i])));

	if (!parts->len)
		spv_append(numbers, spv_int(1000000000));

	return spv_list_of(2, numbers, spv_str(key));
}

/**
 * @brief Orders two records in document order.
 *
 * @param a    First record.
 * @param b    Second record.
 * @param ctx  Unused.
 * @return Negative, zero or positive.
 */

static int provision_order_cmp(const void *a, const void *b, void *ctx)
{
	return spv_cmp(provision_order(static_cast<const struct provision_record*>(a)), provision_order(static_cast<const struct provision_record*>(b)));
}

/**
 * @brief Selects the records the normative pass's answer cites, in document order.
 *
 * Cited by printed label ("Rule 8.4.1.1-2") or by the source id the
 * citations name ("source std-650fe01d..."). Only those: an answer that cites
 * nothing identifiable cites nothing, and never the provisions retrieval
 * happened to return.
 *
 * @param records  Map from a printed key to its struct provision_record *.
 * @param answer   Answer of the normative pass.
 * @return Vector of struct provision_record *.
 */

struct sp_vec *normative_constraints_cited(const struct sp_map *records, const char *answer)
{
	struct sp_set *named = requirement_set_citations_in(answer);
	struct sp_strv *found = sp_re_findall_p("std-[0-9a-f]{12,}", 0, sp_or(answer, ""));
	struct sp_strv *sources = sp_strv_new();
	struct sp_vec *chosen = sp_vec_new();
	size_t i, j;

	for (i = 0; i < found->len; i++) {
		const char *item = sp_lower(found->items[i]);

		if (!sp_strv_contains(sources, item))
			sp_strv_push(sources, item);
	}

	for (i = 0; records && i < records->len; i++) {
		const struct provision_record *record = static_cast<const struct provision_record*>(records->entries[i].value);
		const char *label = sp_lower(records->entries[i].key);
		const char *bare = *label ? sp_strv_at(sp_split(label, NULL), -1) : "";
		const char *source = sp_lower(sp_or(record->source_id, ""));
		bool cites = sp_set_has(named, label) || sp_set_has(named, sp_or(bare, ""));

		for (j = 0; !cites && j < sources->len; j++) {
			const char *item = sources->items[j];

			if (*source && (sp_startswith(source, item) || sp_startswith(item, source)))
				cites = true;
		}

		if (cites)
			sp_vec_push(chosen, (void *)record);
	}

	sp_vec_sort(chosen, provision_order_cmp, NULL);

	return chosen;
}

/**
 * @brief Builds the packet of the cited provisions alone, without structural closure.
 *
 * The coverage is what the answer happened to cite, and says so.
 *
 * @param records      Map from a printed key to its struct provision_record *.
 * @param answer       Answer of the normative pass.
 * @param standard_id  Bound standard.
 * @param revision     Bound revision.
 * @param objective    The change being asked for.
 * @param limit        Most constraints to carry; NORMATIVE_CONSTRAINTS_CARRY_LIMIT
 *                     by default.
 * @return The packet; NULL with a pending error on failure.
 */

struct normative_constraint_set *normative_constraints_build(const struct sp_map *records,
							     const char *answer,
							     const char *standard_id,
							     const char *revision,
							     const char *objective, int64_t limit)
{
	struct coverage *coverage = coverage_new();
	struct sp_vec *chosen = normative_constraints_cited(records, answer);
	size_t i;

	for (i = 0; i < chosen->len; i++) {
		struct coverage_entry *entry = coverage_entry_new();

		entry->record = static_cast<const struct provision_record*>(chosen->items[i]);
		entry->origin = NORMATIVE_COVERAGE_CITED;
		entry->coverage_reason = "cited by the normative pass";
		sp_vec_push(coverage->entries, entry);
	}

	coverage->complete = false;
	coverage->incomplete_reason = "no structural closure was run";

	return normative_constraints_from_coverage(coverage, NULL, standard_id, revision,
						   objective, limit);
}

/**
 * @brief Builds the packet from a coverage set.
 *
 * Every normative provision of the coverage set that is not established as
 * inapplicable, with how it came to be there and whether it applies. More
 * active provisions than the limit leave the coverage incomplete.
 *
 * @param coverage     Coverage set.
 * @param decisions    Map from an instance id to its struct applicability *;
 *                     an instance not given is unresolved. May be NULL.
 * @param standard_id  Bound standard.
 * @param revision     Bound revision.
 * @param objective    The change being asked for.
 * @param limit        Most constraints to carry; NORMATIVE_CONSTRAINTS_CARRY_LIMIT
 *                     by default.
 * @return The packet; NULL with a pending error on failure.
 */

struct normative_constraint_set *normative_constraints_from_coverage(
	const struct coverage *coverage, const struct sp_map *decisions, const char *standard_id,
	const char *revision, const char *objective, int64_t limit)
{
	struct normative_constraint_set *packet = normative_constraint_set_new();
	struct sp_strv *reasons = sp_strv_new(), *identities;
	struct sp_vec *active = sp_vec_new(), *decided = sp_vec_new(), *carried;
	bool complete = coverage->complete;
	char *digest;
	size_t i;

	if (!sp_empty(coverage->incomplete_reason))
		sp_strv_push(reasons, coverage->incomplete_reason);

	for (i = 0; i < coverage->entries->len; i++) {
		const struct coverage_entry *entry = static_cast<const struct coverage_entry*>(coverage->entries->items[i]);
		struct applicability *decision =
			static_cast<struct applicability*>(decisions ? sp_map_get(decisions, coverage_entry_instance(entry)) : NULL);

		if (!decision) {
			decision = applicability_new();
			decision->status = NORMATIVE_COVERAGE_UNRESOLVED;
			decision->basis = "not assessed";
		}

		if (!sp_streq(decision->status, NORMATIVE_COVERAGE_NOT_APPLICABLE)) {
			sp_vec_push(active, (void *)entry);
			sp_vec_push(decided, decision);
		}
	}

	if ((int64_t)active->len > limit) {
		complete = false;
		sp_strv_push(reasons, sp_fmt("%zu provisions apply or may apply; the packet carries "
					     "%lld",
					     active->len, (long long)limit));
	}

	carried = sp_vec_slice(active, 0, limit);

	for (i = 0; i < carried->len; i++) {
		const struct coverage_entry *entry = static_cast<const struct coverage_entry*>(carried->items[i]);
		const struct applicability *decision = static_cast<const struct applicability*>(decided->items[i]);
		struct constraint *item;

		item = normative_constraints_constraint_from(
			entry->record, sp_fmt("C%zu", packet->constraints->len + 1));

		if (!item)
			continue;

		item->origin = entry->origin;
		item->coverage_reason = entry->coverage_reason;
		item->source_relation = entry->source_relation;
		item->originating = entry->originating;
		item->applicability = decision->status;
		item->applicability_basis = decision->basis;
		item->applicability_advisory = decision->advisory;
		sp_vec_push(packet->constraints, item);
	}

	identities = sp_strv_new();

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(packet->constraints->items[i]);

		sp_strv_push(identities, sp_empty(item->instance_id) ? item->provision :
								       item->instance_id);
	}

	sp_strv_sort(identities);
	sp_strv_insert(identities, 0, revision);
	sp_strv_insert(identities, 0, standard_id);
	digest = sp_sha256_hex(sp_join("\n", identities));

	packet->set_id = sp_fmt("ncs-%.16s", digest);
	packet->standard_id = standard_id;
	packet->revision = revision;
	packet->objective = objective;
	packet->coverage_complete = complete;
	packet->coverage_reason = sp_join("; ", reasons);
	packet->retrieved = (int64_t)coverage->retrieved->len;

	return packet;
}

/**
 * @brief Writes the coding core's request: the objective and the constraints, compactly.
 *
 * @param packet  Packet.
 * @return The request text; NULL with a pending error on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

char *normative_constraints_brief(const struct normative_constraint_set *packet)
{
	struct sp_strv *lines = sp_strv_new(), *references = sp_strv_new();
	size_t i;

	sp_strv_push(lines, "Objective:");
	sp_strv_push(lines, sp_strip(sp_or(packet->objective, "")));
	sp_strv_push(lines, "");
	sp_strv_push(lines, sp_fmt("Normative constraints (%s %s, constraint set %s). They come "
				   "from the bound standard; satisfy each one exactly as stated "
				   "-- its force, its condition and its counts:",
				   packet->standard_id, packet->revision, packet->set_id));

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(packet->constraints->items[i]);
		char *head = sp_fmt("%s [%s, %s", item->constraint_id, item->provision,
				    item->modality);
		char *implication;

		head = sp_empty(item->condition) ? sp_fmt("%s]", head) :
						   sp_fmt("%s, %s]", head, item->condition);
		sp_strv_push(lines, sp_fmt("%s %s", head, item->requirement));
		implication = constraint_implication(item);

		if (!implication)
			return NULL;

		sp_strv_push(lines, sp_fmt("   %s", implication));

		if (item->values->len)
			sp_strv_push(lines, sp_fmt("   Values as stated: %s.",
						   sp_join("; ", item->values)));

		sp_strv_push(references, sp_fmt("%s = %s", item->constraint_id, item->provision));
	}

	sp_strv_push(lines, "");
	sp_strv_push(lines, sp_fmt("Evidence references: %s", sp_join("; ", references)));

	return sp_join("\n", lines);
}

/**
 * @brief Numbers the lines of a text.
 *
 * @param text  Source text.
 * @return Each line prefixed by its number, right-aligned on five columns, and "| ".
 */

char *normative_constraints_numbered(const char *text)
{
	struct sp_strv *lines = sp_splitlines(sp_or(text, ""), false);
	struct sp_strv *shown = sp_strv_new();
	size_t i;

	for (i = 0; i < lines->len; i++)
		sp_strv_push(shown, sp_fmt("%5zu| %s", i + 1, lines->items[i]));

	return sp_join("\n", shown);
}

/**
 * @brief Keeps the listed keys of a constraint's dict and adds its questions.
 *
 * @param item  Constraint.
 * @param keys  Keys to keep, NULL-terminated, in the dict's own order.
 * @return The dict with "checks" last; NULL with a pending error.
 */

static sp_val *stated_of(const struct constraint *item, const char *const *keys)
{
	sp_val *full = constraint_to_val(item), *stated = spv_dict();
	const char *key;
	sp_val *value;
	size_t i;

	if (!full)
		return NULL;

	SPV_DICT_FOREACH(full, key, value) {
		for (i = 0; keys[i]; i++) {
			if (sp_streq(keys[i], key))
				spv_set(stated, key, value);
		}
	}

	spv_set(stated, "checks", spv_from_strv(normative_constraints_questions(item)));

	return stated;
}

/**
 * @brief Builds the check's request: the packet and the final text of the given files.
 *
 * The files are shown numbered, in order, within a fixed budget of characters.
 *
 * @param packet  Packet.
 * @param files   Final text of the source files (path -> const char *).
 * @return List of a system and a user message dict; NULL with a pending error
 *         on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *normative_constraints_verifier_messages(const struct normative_constraint_set *packet,
						const struct sp_map *files)
{
	static const char *const keys[] = { "id",     "provision",   "modality",
					    "requirement", "condition", "cardinality",
					    "values", "identifiers", "implication", NULL };
	struct sp_strv *shown = sp_strv_new();
	sp_val *constraints = spv_list();
	int64_t budget = SOURCE_CHARS;
	const char *joined;
	size_t i;

	for (i = 0; files && i < files->len; i++) {
		char *body = normative_constraints_numbered(static_cast<const char*>(files->entries[i].value));

		if ((int64_t)sp_cplen(body) > budget)
			body = sp_fmt("%s\n... [truncated]", sp_cpslice(body, 0, budget));

		sp_strv_push(shown, sp_fmt("=== %s\n%s", files->entries[i].key, body));
		budget -= (int64_t)sp_cplen(body);

		if (budget <= 0)
			break;
	}

	for (i = 0; i < packet->constraints->len; i++) {
		sp_val *stated = stated_of(static_cast<const struct constraint*>(packet->constraints->items[i]), keys);

		if (!stated)
			return NULL;

		spv_append(constraints, stated);
	}

	joined = sp_join("\n\n", shown);

	return spv_list_of(
		2,
		spv_dict_of("role", spv_str("system"),
			    "content", spv_str(normative_constraints_verifier_system), NULL),
		spv_dict_of("role", spv_str("user"),
			    "content",
			    spv_str(sp_fmt("Constraints:\n%s\n\nFinal source:\n%s",
					   sp_json_dumps_ex(constraints, SP_JSON_UNICODE, 1),
					   *joined ? joined : "(no files)")),
			    NULL));
}

/**
 * @brief Lists what the check must answer for a constraint, from its own fields.
 *
 * The questions name each part of what the provision states (that it is
 * optional, its condition, each count, each value) so none of it is read past.
 *
 * @param item  Constraint.
 * @return The questions.
 */

struct sp_strv *normative_constraints_questions(const struct constraint *item)
{
	struct sp_strv *asked = sp_strv_new();
	size_t i;

	if (sp_streq(item->modality, "MAY"))
		sp_strv_push(asked, "Is this left optional everywhere -- is there no code path "
				    "that requires it, rejects its absence or always forces it? "
				    "If something makes it mandatory: VIOLATED.");

	if (!sp_empty(item->condition))
		sp_strv_push(asked, sp_fmt("Does the code apply this only %s? If it also applies "
					   "it when that condition does not hold, it has dropped "
					   "the condition: VIOLATED.",
					   item->condition));

	for (i = 0; i < item->cardinality->len; i++)
		sp_strv_push(asked, sp_fmt("Does every place that builds, checks or accepts this "
					   "keep '%s' exactly? A different bound anywhere (more, "
					   "fewer, 'at least', 'at most', '>=', '<='): VIOLATED.",
					   item->cardinality->items[i]));

	for (i = 0; i < item->values->len; i++)
		sp_strv_push(asked, sp_fmt("Is the value or position exactly as stated ('%s')? "
					   "Any other value: VIOLATED.",
					   item->values->items[i]));

	return asked;
}

/**
 * @brief Builds the request for a second reading of one possible violation.
 *
 * Advisory only: the same model asked twice is not independent.
 *
 * @param constraint  Constraint said to be violated.
 * @param claim       The first check's reading, with the facts it quoted.
 * @param files       Final text of the source files (path -> const char *).
 * @return List of a system and a user message dict; NULL with a pending error
 *         on failure.
 * @exception KeyError when a resolved constraint has an unknown modality.
 */

sp_val *normative_constraints_confirmation_messages(const struct constraint *constraint,
						    const char *claim,
						    const struct sp_map *files)
{
	static const char *const keys[] = { "provision", "modality",    "requirement",
					    "condition", "cardinality", "values",
					    "identifiers", NULL };
	struct sp_strv *shown = sp_strv_new();
	int64_t budget = SOURCE_CHARS;
	sp_val *stated;
	size_t i;

	for (i = 0; files && i < files->len; i++) {
		char *body = sp_cpslice(normative_constraints_numbered(static_cast<const char*>(files->entries[i].value)), 0,
					budget);

		sp_strv_push(shown, sp_fmt("=== %s\n%s", files->entries[i].key, body));
		budget -= (int64_t)sp_cplen(body);

		if (budget <= 0)
			break;
	}

	stated = stated_of(constraint, keys);

	if (!stated)
		return NULL;

	return spv_list_of(
		2,
		spv_dict_of("role", spv_str("system"),
			    "content", spv_str(normative_constraints_confirm_system), NULL),
		spv_dict_of("role", spv_str("user"),
			    "content",
			    spv_str(sp_fmt("Constraint:\n%s\n\nClaimed violation:\n%s\n\nSource:\n%s",
					   sp_json_dumps_ex(stated, SP_JSON_UNICODE, 1),
					   sp_or(claim, "None"), sp_join("\n\n", shown))),
			    NULL));
}

/**
 * @brief Creates a candidate finding with the defaults.
 *
 * @return A finding of NORMATIVE_CONSTRAINTS_NO_FINDING, without facts, with ""
 *         for its texts; constraint_id is left to the caller.
 */

struct candidate_finding *candidate_finding_new(void)
{
	struct candidate_finding *self = SP_NEW(struct candidate_finding);

	self->candidate = NORMATIVE_CONSTRAINTS_NO_FINDING;
	self->interpretation = "";
	self->facts = sp_vec_new();
	self->advisory = "";

	return self;
}

/**
 * @brief Renders a candidate finding as a dict.
 *
 * @param self  Candidate finding.
 * @return Dict with "candidate", "interpretation", "facts" (list of dicts),
 *         "ungrounded" and "advisory".
 */

sp_val *candidate_finding_to_val(const struct candidate_finding *self)
{
	sp_val *facts = spv_list();
	size_t i;

	for (i = 0; i < self->facts->len; i++)
		spv_append(facts, source_fact_to_val(static_cast<const struct source_fact*>(self->facts->items[i])));

	return spv_dict_of("candidate", spv_str(self->candidate),
			   "interpretation", spv_str(self->interpretation),
			   "facts", facts,
			   "ungrounded", spv_int(self->ungrounded),
			   "advisory", spv_str(self->advisory), NULL);
}

/**
 * @brief Creates a constraint status with the defaults.
 *
 * @return A status with "" as reason, an empty evidence list and "none" as
 *         authority; constraint_id and status are left to the caller.
 */

struct constraint_status *constraint_status_new(void)
{
	struct constraint_status *self = SP_NEW(struct constraint_status);

	self->reason = "";
	self->evidence = spv_list();
	self->authority = "none";

	return self;
}

/**
 * @brief Creates a constraint status from its fields.
 *
 * @param constraint_id  Constraint.
 * @param status         Its status.
 * @param reason         Why.
 * @param evidence       List of [path, line, excerpt] lists.
 * @param authority      What it rests on.
 * @param candidate      The check's finding; may be NULL.
 * @param predicate      The predicate's evidence; may be NULL.
 * @return The status.
 */

static struct constraint_status *status_of(const char *constraint_id, const char *status,
					   const char *reason, sp_val *evidence,
					   const char *authority,
					   struct candidate_finding *candidate,
					   struct normative_evidence_evidence *predicate)
{
	struct constraint_status *self = constraint_status_new();

	self->constraint_id = constraint_id;
	self->status = status;
	self->reason = reason;
	self->evidence = evidence;
	self->authority = authority;
	self->candidate = candidate;
	self->predicate = predicate;

	return self;
}

/**
 * @brief Reads the JSON object a model's answer holds.
 *
 * @param text  Answer; may be NULL.
 * @return The object between the first "{" and the last "}"; an empty dict
 *         when there is none or it does not parse.
 */

sp_val *normative_constraints_json_of(const char *text)
{
	ssize_t start, end;
	sp_val *parsed;

	text = sp_strip(sp_or(text, ""));
	start = sp_find(text, "{");
	end = sp_rfind(text, "}");

	if (start == -1 || end <= start)
		return spv_dict();

	parsed = sp_json_loads(sp_slice(text, start, end + 1));

	if (!parsed && sp_err()) {
		sp_err_clear();

		return spv_dict();
	}

	return spv_is_dict(parsed) ? parsed : spv_dict();
}

/**
 * @brief Tells whether the final text of a file holds a quote at or near a line.
 *
 * Whitespace is not the claim: a quote may span lines and be re-indented.
 * Its words, in order, must be there, within a few lines of where it says.
 *
 * @param files  Final text of the source files.
 * @param path   File the quote names.
 * @param line   Line it names, an int, or NULL when it names none.
 * @param quote  The quoted text, as given.
 * @return True when the file holds it.
 */

static bool quoted(const struct sp_map *files, const char *path, const sp_val *line,
		   const sp_val *quote)
{
	struct sp_strv *lines = sp_splitlines(sp_or(static_cast<const char*>(sp_map_get(files, path)), ""), false);
	const char *text = spv_to_str(quote);
	char *wanted = collapse(text);

	if (!*wanted || !lines->len)
		return false;

	if (spv_is_int(line)) {
		int64_t at = spv_as_int(line, 0);
		int64_t span = (int64_t)sp_count(text, "\n") + 1;

		lines = sp_strv_slice(lines, at - 6 > 0 ? at - 6 : 0, at + span + 5);
	}

	return sp_contains(collapse(sp_join(" ", lines)), wanted);
}

/**
 * @brief Gives the items an iteration over a value visits, a falsy value visiting none.
 *
 * Only dicts matter to the callers, so a dict or a string, whose items are
 * strings, visits nothing they could use.
 *
 * @param value  Any value.
 * @return The list itself, or an empty list; NULL with a pending error.
 * @exception TypeError when the value cannot be iterated.
 */

static const sp_val *iterated(const sp_val *value)
{
	if (spv_is_list(value))
		return value;

	if (!spv_truthy(value) || spv_is_dict(value) || spv_is_str(value))
		return spv_list();

	return static_cast<const sp_val*>(sp_raise(&TypeError, "'%s' object is not iterable",
			spv_is_bool(value) ? "bool" : spv_is_int(value) ? "int" : "float"));
}

/**
 * @brief Reads the line number a quote gives, as an integer conversion would.
 *
 * @param value  The quote's "line".
 * @return The line as an int, NULL when it is not a number.
 */

static sp_val *line_of(const sp_val *value)
{
	int64_t number;

	if (spv_is_bool(value))
		return spv_int(spv_truthy(value) ? 1 : 0);

	if (spv_is_int(value))
		return (sp_val *)value;

	if (spv_is_float(value)) {
		double f = spv_as_float(value, 0);

		return f == f && f > -9.2e18 && f < 9.2e18 ? spv_int((int64_t)f) : NULL;
	}

	if (spv_is_str(value) && sp_parse_int(spv_as_str(value), &number))
		return spv_int(number);

	return NULL;
}

/**
 * @brief Maps a status the check gave onto the candidate it stands for.
 *
 * @param status  Status in upper case.
 * @return The candidate; NORMATIVE_CONSTRAINTS_NO_FINDING for any other status.
 */

static const char *candidate_of(const char *status)
{
	if (sp_streq(status, NORMATIVE_CONSTRAINTS_SATISFIED))
		return NORMATIVE_CONSTRAINTS_POSSIBLE_SATISFACTION;

	if (sp_streq(status, NORMATIVE_CONSTRAINTS_VIOLATED))
		return NORMATIVE_CONSTRAINTS_POSSIBLE_VIOLATION;

	if (sp_streq(status, NORMATIVE_CONSTRAINTS_NOT_APPLICABLE))
		return NORMATIVE_CONSTRAINTS_POSSIBLE_NOT_APPLICABLE;

	if (sp_streq(status, NORMATIVE_CONSTRAINTS_AMBIGUOUS))
		return NORMATIVE_CONSTRAINTS_POSSIBLE_AMBIGUITY;

	return NORMATIVE_CONSTRAINTS_NO_FINDING;
}

/**
 * @brief Reads the check's answer as candidate findings.
 *
 * Its quotes are held to the final source: a quote the final tree does not
 * hold, within a few lines of where it says, is counted and is not a fact.
 *
 * @param packet  Packet.
 * @param answer  The check's answer.
 * @param files   Final text of the source files (path -> const char *).
 * @return Map from a constraint id to its struct candidate_finding *, one per
 *         constraint of the packet; NULL with a pending error on failure.
 */

struct sp_map *normative_constraints_read_candidates(const struct normative_constraint_set *packet,
						     const char *answer,
						     const struct sp_map *files)
{
	const sp_val *listed = iterated(spv_get(normative_constraints_json_of(answer),
						 "constraints"));
	struct sp_map *given = sp_map_new(), *found = sp_map_new();
	size_t i, q;

	if (!listed)
		return NULL;

	for (i = 0; i < spv_len(listed); i++) {
		sp_val *item = spv_at(listed, (int64_t)i);

		if (spv_is_dict(item))
			sp_map_set(given, spv_to_str(spv_get(item, "id")), item);
	}

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *constraint = static_cast<const struct constraint*>(packet->constraints->items[i]);
		const sp_val *item = static_cast<const sp_val*>(sp_map_get(given, constraint->constraint_id));
		struct candidate_finding *finding = candidate_finding_new();
		const sp_val *quotes;

		finding->constraint_id = constraint->constraint_id;
		sp_map_set(found, constraint->constraint_id, finding);

		if (!item)
			continue;

		quotes = iterated(spv_get(item, "evidence"));

		if (!quotes)
			return NULL;

		for (q = 0; q < spv_len(quotes); q++) {
			const sp_val *quote = spv_at(quotes, (int64_t)q);
			sp_val *line;
			const char *path;

			if (!spv_is_dict(quote))
				continue;

			line = line_of(spv_get(quote, "line"));
			path = spv_truthy(spv_get(quote, "file")) ?
				       spv_to_str(spv_get(quote, "file")) : "";

			if (quoted(files, path, line, spv_get(quote, "text")))
				sp_vec_push(finding->facts,
					    normative_predicates_fact(
						    path, line, spv_to_str(spv_get(quote, "text")),
						    NULL, NULL));
			else
				finding->ungrounded++;
		}

		finding->candidate = candidate_of(sp_upper(
			spv_truthy(spv_get(item, "status")) ? spv_to_str(spv_get(item, "status")) :
							      ""));
		finding->interpretation = sp_cpslice(
			spv_truthy(spv_get(item, "reason")) ? spv_to_str(spv_get(item, "reason")) :
							      "",
			0, 300);
	}

	return found;
}

/**
 * @brief Decides each constraint's authoritative status.
 *
 * SATISFIED and VIOLATED come only from decisive evidence of an authoritative
 * provider on the final source epoch: a deterministic predicate, or a project
 * check bound to the provision. Decisive evidence that disagrees is an
 * EVIDENCE_CONFLICT, never whichever ran last. The check's findings are
 * candidates and decide nothing; an unresolved provision is AMBIGUOUS.
 *
 * @param packet      Packet.
 * @param candidates  Map from a constraint id to its struct candidate_finding *.
 * @param files       Final text of the source files (path -> const char *).
 * @param evidence    Vector of struct normative_evidence_evidence * the
 *                    providers returned; NULL consults the source predicates
 *                    alone.
 * @param epoch       Final source epoch; NULL reads as "".
 * @return Vector of struct constraint_status *, one per constraint of the
 *         packet; NULL with a pending error on failure.
 */

struct sp_vec *normative_constraints_adjudicate(const struct normative_constraint_set *packet,
						const struct sp_map *candidates,
						const struct sp_map *files,
						const struct sp_vec *evidence, const char *epoch)
{
	struct sp_map *by_constraint = sp_map_new();
	struct sp_vec *statuses = sp_vec_new();
	size_t i, j, k;

	epoch = sp_or(epoch, "");

	if (!evidence) {
		evidence = source_predicate_provider_evidence(source_predicate_provider_new(),
							      packet, files, epoch);

		if (!evidence)
			return NULL;
	}

	for (i = 0; i < evidence->len; i++) {
		const struct normative_evidence_evidence *item = static_cast<const struct normative_evidence_evidence*>(evidence->items[i]);
		struct sp_vec *list = static_cast<struct sp_vec*>(sp_map_get(by_constraint, item->constraint_id));

		if (!list) {
			list = sp_vec_new();
			sp_map_set(by_constraint, item->constraint_id, list);
		}

		sp_vec_push(list, (void *)item);
	}

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *constraint = static_cast<const struct constraint*>(packet->constraints->items[i]);
		struct candidate_finding *candidate =
			static_cast<struct candidate_finding*>(candidates ? sp_map_get(candidates, constraint->constraint_id) : NULL);
		struct sp_vec *found, *fresh = sp_vec_new(), *stale = sp_vec_new();
		struct sp_set *said = sp_set_new(), *authorities = sp_set_new();
		struct sp_strv *reasons = sp_strv_new(), *notes = sp_strv_new();
		struct normative_evidence_evidence *predicate = NULL;
		sp_val *facts = spv_list(), *quoted_facts;
		const char *reason;

		if (!candidate) {
			candidate = candidate_finding_new();
			candidate->constraint_id = constraint->constraint_id;
		}

		if (!constraint->resolved) {
			sp_vec_push(statuses, status_of(constraint->constraint_id,
							NORMATIVE_CONSTRAINTS_AMBIGUOUS,
							constraint->unresolved_reason, spv_list(),
							"packet", candidate, NULL));
			continue;
		}

		found = static_cast<struct sp_vec*>(sp_map_get(by_constraint, constraint->constraint_id));

		if (!found)
			found = sp_vec_new();

		for (j = 0; j < found->len; j++) {
			struct normative_evidence_evidence *item = static_cast<struct normative_evidence_evidence*>(found->items[j]);

			if (item->decisive && sp_streq(item->source_epoch, epoch))
				sp_vec_push(fresh, item);
			else if (item->decisive)
				sp_vec_push(stale, item);
		}

		for (j = 0; j < fresh->len; j++) {
			struct normative_evidence_evidence *item = static_cast<struct normative_evidence_evidence*>(fresh->items[j]);

			sp_set_add(said, item->status);

			for (k = 0; k < spv_len(item->facts); k++)
				spv_append(facts, spv_at(item->facts, (int64_t)k));

			sp_set_add(authorities, normative_evidence_evidence_authority(item));
			sp_strv_push(reasons, item->reason);

			if (!predicate && sp_streq(item->provider, "predicate"))
				predicate = item;
		}

		reason = sp_join("; ", reasons);

		if (sp_set_len(said) == 1 && (sp_set_has(said, NORMATIVE_CONSTRAINTS_SATISFIED) ||
					      sp_set_has(said, NORMATIVE_CONSTRAINTS_VIOLATED))) {
			sp_vec_push(statuses,
				    status_of(constraint->constraint_id,
					      sp_set_items(said)->items[0], reason, facts,
					      sp_join("+", sp_set_sorted(authorities)), candidate,
					      predicate));
			continue;
		}

		if (sp_set_len(said) > 1) {
			sp_vec_push(statuses,
				    status_of(constraint->constraint_id,
					      NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT,
					      sp_fmt("authoritative evidence disagrees: %s", reason),
					      facts, sp_join("+", sp_set_sorted(authorities)),
					      candidate, predicate));
			continue;
		}

		for (j = 0; j < found->len; j++) {
			const struct normative_evidence_evidence *item = static_cast<const struct normative_evidence_evidence*>(found->items[j]);

			if (!item->decisive)
				sp_strv_push(notes, item->reason);
		}

		for (j = 0; j < stale->len; j++) {
			const struct normative_evidence_evidence *item = static_cast<const struct normative_evidence_evidence*>(stale->items[j]);

			sp_strv_push(notes, sp_fmt("%s -- on an earlier source state, stale",
						   item->reason));
		}

		if (!sp_streq(candidate->candidate, NORMATIVE_CONSTRAINTS_NO_FINDING)) {
			char *what = sp_lower(sp_replace(
				sp_removeprefix(candidate->candidate, "POSSIBLE_"), "_", " "));

			sp_strv_push(notes,
				     sp_fmt("not independently established (the model check found "
					    "a possible %s%s)",
					    what,
					    sp_empty(candidate->interpretation) ?
						    "" :
						    sp_fmt(": %s", sp_cpslice(candidate->interpretation,
									     0, 160))));
		}

		quoted_facts = spv_list();

		for (j = 0; j < candidate->facts->len; j++) {
			const struct source_fact *fact = static_cast<const struct source_fact*>(candidate->facts->items[j]);

			spv_append(quoted_facts, spv_list_of(3, spv_str(fact->path), fact->line,
							     spv_str(fact->excerpt)));
		}

		reason = sp_join("; ", notes);
		sp_vec_push(statuses,
			    status_of(constraint->constraint_id,
				      NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED,
				      *reason ? reason :
						"nothing in the final source establishes it either way",
				      quoted_facts, "none", candidate, NULL));
	}

	return statuses;
}

/**
 * @brief Tells whether a status rests on an authoritative provider.
 *
 * @param status  Constraint status.
 * @return True when one part of its authority is a predicate or a check.
 */

static bool decisive(const struct constraint_status *status)
{
	struct sp_strv *parts = sp_split(sp_or(status->authority, ""), "+");
	size_t i;

	for (i = 0; i < parts->len; i++) {
		char *provider;

		sp_partition(parts->items[i], ":", &provider, NULL);

		if (sp_streq(provider, "predicate") || sp_streq(provider, "check"))
			return true;
	}

	return false;
}

/**
 * @brief Selects the violations a repair may act on.
 *
 * An applicable requirement, violated on decisive evidence. A model's finding
 * never enters the coding core as a fact, and neither does a requirement
 * whose applicability is unresolved.
 *
 * @param packet    Packet.
 * @param statuses  Vector of struct constraint_status *.
 * @return Vector of the struct constraint_status * that qualify.
 */

struct sp_vec *normative_constraints_repairable(const struct normative_constraint_set *packet,
						const struct sp_vec *statuses)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; statuses && i < statuses->len; i++) {
		const struct constraint_status *item = static_cast<const struct constraint_status*>(statuses->items[i]);
		const struct constraint *constraint =
			normative_constraint_set_get(packet, item->constraint_id);

		if (sp_streq(item->status, NORMATIVE_CONSTRAINTS_VIOLATED) && decisive(item) &&
		    constraint && sp_streq(constraint->modality, "SHALL") &&
		    sp_streq(constraint->applicability, "APPLICABLE"))
			sp_vec_push(found, (void *)item);
	}

	return found;
}

/**
 * @brief Indexes statuses by constraint, the last one for an id winning.
 *
 * @param statuses  Vector of struct constraint_status *; may be NULL.
 * @return Map from a constraint id to its status text.
 */

static struct sp_map *status_by_id(const struct sp_vec *statuses)
{
	struct sp_map *by_id = sp_map_new();
	size_t i;

	for (i = 0; statuses && i < statuses->len; i++) {
		const struct constraint_status *item = static_cast<const struct constraint_status*>(statuses->items[i]);

		sp_map_set(by_id, item->constraint_id, (void *)item->status);
	}

	return by_id;
}

/**
 * @brief Gives the status of a constraint, NOT_DEMONSTRATED when none was given.
 *
 * @param by_id  Map from a constraint id to its status text.
 * @param item   Constraint.
 * @return The status.
 */

static const char *state_of(const struct sp_map *by_id, const struct constraint *item)
{
	const char *state = static_cast<const char*>(sp_map_get(by_id, item->constraint_id));

	return state ? state : NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED;
}

/**
 * @brief Gives the packet's verdict from its required constraints.
 *
 * SATISFIED only when the coverage is complete and every applicable
 * requirement is established to hold. A requirement whose applicability is
 * unresolved holds the verdict at NOT_DEMONSTRATED. MAY and SHOULD
 * constraints neither hold the verdict back nor make it.
 *
 * @param packet    Packet.
 * @param statuses  Vector of struct constraint_status *.
 * @return One of the NORMATIVE_CONSTRAINTS_* statuses.
 */

const char *normative_constraints_normative_status(const struct normative_constraint_set *packet,
						   const struct sp_vec *statuses)
{
	struct sp_map *by_id = status_by_id(statuses);
	struct sp_vec *required = sp_vec_new();
	bool all_satisfied = true;
	size_t i;

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(packet->constraints->items[i]);

		if (sp_streq(item->modality, "SHALL") &&
		    !sp_streq(item->applicability, "NOT_APPLICABLE"))
			sp_vec_push(required, (void *)item);
	}

	for (i = 0; i < required->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(required->items[i]);

		if (sp_streq(item->applicability, "APPLICABLE") &&
		    sp_streq(state_of(by_id, item), NORMATIVE_CONSTRAINTS_VIOLATED))
			return NORMATIVE_CONSTRAINTS_VIOLATED;
	}

	for (i = 0; i < required->len; i++) {
		if (sp_streq(state_of(by_id, static_cast<const struct constraint*>(required->items[i])),
			     NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT))
			return NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT;
	}

	for (i = 0; i < required->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(required->items[i]);

		if (sp_streq(item->applicability, "APPLICABLE") &&
		    sp_streq(state_of(by_id, item), NORMATIVE_CONSTRAINTS_AMBIGUOUS))
			return NORMATIVE_CONSTRAINTS_AMBIGUOUS;
	}

	for (i = 0; i < required->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(required->items[i]);

		if (!sp_streq(item->applicability, "APPLICABLE") ||
		    !sp_streq(state_of(by_id, item), NORMATIVE_CONSTRAINTS_SATISFIED))
			all_satisfied = false;
	}

	if (packet->coverage_complete && required->len && all_satisfied)
		return NORMATIVE_CONSTRAINTS_SATISFIED;

	return NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED;
}

/**
 * @brief Counts the constraints of a list in one state.
 *
 * @param by_id  Map from a constraint id to its status text.
 * @param items  Vector of struct constraint *.
 * @param state  Status to count.
 * @return How many are in it.
 */

static int64_t count_in(const struct sp_map *by_id, const struct sp_vec *items, const char *state)
{
	int64_t count = 0;
	size_t i;

	for (i = 0; i < items->len; i++) {
		if (sp_streq(state_of(by_id, static_cast<const struct constraint*>(items->items[i])), state))
			count++;
	}

	return count;
}

/**
 * @brief Counts what is behind the verdict.
 *
 * @param packet    Packet.
 * @param statuses  Vector of struct constraint_status *.
 * @param excluded  Provisions left out as not applicable; 0 by default.
 * @return Dict with "coverage", "coverage_reason", "cited", "closure_added",
 *         "not_applicable_excluded", "required", "required_applicable",
 *         "satisfied", "violated", "not_demonstrated", "ambiguous",
 *         "conflicts" and "unresolved_applicability".
 */

sp_val *normative_constraints_coverage_report(const struct normative_constraint_set *packet,
					      const struct sp_vec *statuses, int64_t excluded)
{
	struct sp_map *by_id = status_by_id(statuses);
	struct sp_vec *required = sp_vec_new(), *applicable = sp_vec_new();
	int64_t cited = 0, added = 0, unresolved = 0;
	size_t i;

	for (i = 0; i < packet->constraints->len; i++) {
		const struct constraint *item = static_cast<const struct constraint*>(packet->constraints->items[i]);

		if (sp_streq(item->origin, "CITED"))
			cited++;

		if (sp_streq(item->origin, "CLOSURE"))
			added++;

		if (!sp_streq(item->modality, "SHALL"))
			continue;

		sp_vec_push(required, (void *)item);

		if (sp_streq(item->applicability, "APPLICABLE"))
			sp_vec_push(applicable, (void *)item);

		if (sp_streq(item->applicability, "UNRESOLVED"))
			unresolved++;
	}

	return spv_dict_of(
		"coverage", spv_str(packet->coverage_complete ? "COMPLETE" : "INCOMPLETE"),
		"coverage_reason", spv_str(packet->coverage_reason),
		"cited", spv_int(cited),
		"closure_added", spv_int(added),
		"not_applicable_excluded", spv_int(excluded),
		"required", spv_int((int64_t)required->len),
		"required_applicable", spv_int((int64_t)applicable->len),
		"satisfied", spv_int(count_in(by_id, applicable, NORMATIVE_CONSTRAINTS_SATISFIED)),
		"violated", spv_int(count_in(by_id, applicable, NORMATIVE_CONSTRAINTS_VIOLATED)),
		"not_demonstrated",
		spv_int(count_in(by_id, applicable, NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED)),
		"ambiguous", spv_int(count_in(by_id, applicable, NORMATIVE_CONSTRAINTS_AMBIGUOUS)),
		"conflicts",
		spv_int(count_in(by_id, required, NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT)),
		"unresolved_applicability", spv_int(unresolved), NULL);
}

/**
 * @brief Gives the user-facing status of a mixed turn: two dimensions, not one boolean.
 *
 * @param implementation  Implementation verdict, e.g. "VERIFIED" or "NO_CHANGE".
 * @param normative       Normative verdict of the packet.
 * @return The composite status line.
 */

const char *normative_constraints_composite(const char *implementation, const char *normative)
{
	if (sp_streq(normative, NORMATIVE_CONSTRAINTS_VIOLATED))
		return "NOT COMPLIANT";

	if (sp_streq(normative, NORMATIVE_CONSTRAINTS_EVIDENCE_CONFLICT))
		return "EVIDENCE CONFLICT";

	if (sp_streq(normative, NORMATIVE_CONSTRAINTS_AMBIGUOUS))
		return "NORMATIVE AMBIGUITY";

	if (sp_streq(normative, NORMATIVE_CONSTRAINTS_NOT_DEMONSTRATED))
		return "COMPLIANCE NOT DEMONSTRATED";

	if (sp_streq(implementation, "VERIFIED"))
		return "VERIFIED + COMPLIANT";

	if (sp_streq(implementation, "NO_CHANGE"))
		return "COMPLIANT, NO CHANGE MADE";

	return "COMPLIANT BUT IMPLEMENTATION UNVERIFIED";
}

/**
 * @brief Marks one sentence when it claims compliance without a hedge.
 *
 * Headings, table rows and code fences are left alone.
 *
 * @param sentence  One piece of the answer.
 * @return The sentence, its claim followed by " *(compliance not established)*"
 *         when it makes one.
 */

static char *mark(const char *sentence)
{
	char *stripped = sp_strip(sentence);
	char *body;

	if (*stripped && sp_re_search_p(COMPLIANCE, SP_RE_I, stripped) &&
	    !sp_re_search_p(HEDGED, SP_RE_I, stripped) && !sp_startswith(stripped, "#") &&
	    !sp_startswith(stripped, "|") && !sp_startswith(stripped, "```")) {
		body = sp_replace(sp_replace(sp_replace(stripped, "✓", ""), "✔", ""), "  ",
				  " ");

		return sp_replace(sentence, stripped,
				  sp_fmt("%s *(compliance not established)*", body));
	}

	return sp_strdup(sentence);
}

/**
 * @brief Marks every unhedged compliance claim the normative verdict does not support.
 *
 * @param answer     Answer text.
 * @param normative  Normative verdict of the packet.
 * @return answer itself when the verdict is SATISFIED; else the answer with
 *         " *(compliance not established)*" after each such claim.
 */

const char *normative_constraints_qualify(const char *answer, const char *normative)
{
	struct sp_buf *pieces;
	struct sp_vec *splits;
	ssize_t last = 0;
	size_t i;

	if (sp_streq(normative, NORMATIVE_CONSTRAINTS_SATISFIED))
		return answer;

	answer = sp_or(answer, "");
	pieces = sp_buf_new();
	splits = sp_re_finditer_p(SPLIT, 0, answer);

	for (i = 0; splits && i < splits->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(splits->items[i]);

		sp_buf_add(pieces, mark(sp_slice(answer, last, sp_match_start(match, 0))));
		sp_buf_add(pieces, sp_match_group(match, 0));
		last = sp_match_end(match, 0);
	}

	sp_buf_add(pieces, mark(sp_slice(answer, last, SP_END)));

	return sp_buf_str(pieces);
}

/**
 * @brief Runs one git command in the working tree.
 *
 * @param argv    The command.
 * @param result  Receives its result, NULL when it could not run.
 * @return 0, also when it could not run; -1 with a pending error that is not
 *         a failure to run it.
 */

static int run_git(const struct sp_strv *argv, struct sp_proc_result **result)
{
	struct sp_proc_opts opts = {
		.timeout = 60, .capture_output = true };

	*result = sp_proc_run(argv, &opts);

	if (!*result) {
		if (!sp_err_is(&Exception))
			return -1;

		sp_err_clear();

		return 0;
	}

	if ((*result)->timed_out)
		*result = NULL;

	return 0;
}

/**
 * @brief Fingerprints the delivered source as it stands.
 *
 * Tracked changes and untracked files, as git reports them. What a build or a
 * check writes into its own output areas is not source and is left out.
 *
 * @param root  Root of the working tree.
 * @return Hex SHA-256 digest; "" when git cannot be run.
 */

char *normative_constraints_source_fingerprint(const char *root)
{
	struct sp_hash *digest = sp_hash_new(SP_HASH_SHA256);
	struct sp_proc_result *done;
	struct sp_strv *lines, *names = sp_strv_new();
	char *buffer;
	size_t i;

	if (run_git(sp_strv_of("git", "-C", root, "diff", "HEAD", NULL), &done) < 0)
		return NULL;

	if (!done)
		return sp_strdup("");

	sp_hash_update(digest, done->out, done->out_len);

	if (run_git(sp_strv_of("git", "-C", root, "ls-files", "-o", "--exclude-standard", NULL),
		    &done) < 0)
		return NULL;

	if (!done)
		return sp_strdup("");

	lines = sp_splitlines(sp_utf8_replace(done->out, done->out_len), false);

	for (i = 0; i < lines->len; i++) {
		if (!verdict_generated_path(lines->items[i]))
			sp_strv_push(names, lines->items[i]);
	}

	sp_hash_update_str(digest, sp_join("\n", names));
	buffer = static_cast<char*>(sp_alloc_atomic(1 << 20));

	for (i = 0; i < names->len; i++) {
		FILE *handle = fopen(sp_path_join(root, names->items[i], NULL), "rb");
		size_t got;

		if (!handle)
			continue;

		got = fread(buffer, 1, 1 << 20, handle);
		fclose(handle);
		sp_hash_update(digest, buffer, got);
	}

	return sp_hash_hexdigest(digest);
}
