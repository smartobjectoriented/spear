/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a normative answer claims, checked against what the evidence says:
 * identifiers, modality, coherence, cardinality, ambiguous citations, forces
 * credited to provisions and the positions of fields.
 */

#include <pthread.h>
#include <stdlib.h>

#include <client/normative/normative_claims.h>
#include <client/normative/normative_precedence.h>
#include <client/normative/provision_identity.h>
#include <common/sp_re.h>

/*
 * What a claim's own words assert, strongest first: "shall not be required"
 * reads as a requirement claim, not a permission.
 */

static const struct {
	int64_t level;
	const char *pattern;
} claim_patterns[] = {
	{ NORMATIVE_CLAIMS_REQUIREMENT,
	  "\\b(?:shall|must|mandatory|required|requires|requirement|obliged?|"
	  "has to|have to|is expected to|are expected to)\\b" },
	{ NORMATIVE_CLAIMS_RECOMMENDATION,
	  "\\b(?:should|recommended|recommendation|advisable|ought to)\\b" },
	{ NORMATIVE_CLAIMS_PERMISSION, "\\b(?:may|can|permitted|allowed|optional|is able to)\\b" },
};

/*
 * A force word the sentence denies ("is not required"). Only what comes
 * before the word is read: "must not" is a prohibition, still a requirement.
 */

#define DENIED_FORCE "(?:\\b(?:no|not|never|without)|n't)\\W+(?:\\w+\\W+)?$"

/*
 * "<Provision X> ... is a binding requirement": a claim about what a named
 * provision is. The force word must follow the citation closely, in the same
 * clause, with no sentence end, newline, quotation mark or emphasis between.
 */

#define FORCE_ATTRIBUTION_TAIL                                                     \
	")\\s+\\d+(?:\\.\\d+)*-\\d+)"                                              \
	"(?P<between>[^.\\n\"“”]{0,70}?)"                                 \
	"\\b(?P<force>binding|mandatory|obligation|obligatory|requirement|"       \
	"required|recommendation|recommended|permission|permitted|optional)\\b"

/* What turns an attribution into its opposite. */

#define NEGATED                                                 \
	"\\b(?:not|never|neither|nor|rather than|other than|instead of|" \
	"no longer|n't)\\b"

/*
 * A question that asks whether something is obligatory: a bare "Yes" to it
 * asserts the obligation without a modal verb in the answer.
 */

static const struct {
	int64_t level;
	const char *pattern;
} ask_patterns[] = {
	{ NORMATIVE_CLAIMS_REQUIREMENT,
	  "\\b(?:required|requirement|must|shall|mandatory|obliged?)\\b" },
	{ NORMATIVE_CLAIMS_RECOMMENDATION, "\\b(?:should|recommended)\\b" },
	{ NORMATIVE_CLAIMS_PERMISSION, "\\b(?:may|can|permitted|allowed)\\b" },
};

#define AFFIRM "^\\s*(?:\\*\\*)?\\s*yes\\b"
#define DENY "^\\s*(?:\\*\\*)?\\s*no[,.\\s]"

/* Evidence that restricts rather than permits: quantity and prohibition. */

#define RESTRICTIVE                                                          \
	"\\b(?:shall not|must not|may not|cannot|shall have only|only one|" \
	"exactly one|no more than|at most|not permitted|prohibited|"        \
	"only when|consist of only)\\b"

/* A request for a bound: each is a normative claim in its own right. */

#define ASKS_BOUND                                                            \
	"\\b(?:maximum|minimum|at most|at least|how many|upper limit|lower limit|" \
	"exactly how|no more than|no fewer than|exhaustive)\\b"

/* Evidence that actually states a bound. "three flags exist" does not. */

#define STATES_BOUND                                                           \
	"\\b(?:at most|at least|no more than|no fewer than|maximum of|minimum of|" \
	"shall not exceed|shall be limited to|up to (?:a maximum of )?\\d+|"      \
	"only one|exactly one|no greater than)\\b"

/*
 * How English attaches a number to a bound, one list for both sides: the
 * phrasings a clause states a bound in are the phrasings an answer asserts
 * one in.
 */

#define BOUNDING                                                  \
	"at most|no more than|no fewer than|at least|maximum of|" \
	"minimum of|limited to|shall not exceed|no greater than|" \
	"up to(?: a maximum of)?|as many as"
#define COUNT "\\d+|one|two|three|four|five|six|seven|eight|nine|ten"

#define BOUND_VALUE                                              \
	"\\b(?:" BOUNDING ")\\s+(?P<value>" COUNT ")\\b"         \
	"|\\b(?:only|exactly)\\s+(?P<value2>one|two|\\d+)\\b"

/* The number an answer puts forward; emphasis markers do not hide it. */

#define NUMBER "\\b(?:is|are|of|only|exactly|" BOUNDING ")\\s+(?:\\*\\*)?(" COUNT ")(?:\\*\\*)?\\b"

/*
 * An identifier shaped like a field, flag or symbol rather than like English:
 * an internal capital after a lower-case letter, or capitalised parts joined
 * by a hyphen or an underscore. Deliberately not bare all-caps: flagging an
 * acronym defined in a clause the turn did not retrieve withholds correct
 * answers.
 */

#define IDENTIFIER                                    \
	"\\b(?:"                                      \
	"[A-Za-z][a-z]+[A-Z][A-Za-z0-9]*"             \
	"|[A-Z][a-z]*(?:[-_][A-Z][a-z0-9]*)+"         \
	")\\b"

/*
 * A clause identifier as an answer writes it: a trailing -N or at least two
 * dots, so the standard's own version number is not read as a citation.
 */

#define RULE_ID                                                \
	"\\b(?P<kind>Rule|Recommendation|Observation|Permission)?\\s*" \
	"(?P<id>\\d+(?:\\.\\d+)+-\\d+|\\d+(?:\\.\\d+){2,})\\b"

/* How a register description states a field's place: "IRM, bit [40]". */

#define STATED_POSITION "\\b([A-Z][A-Za-z0-9_]{1,31}),\\s*bits?\\s*\\[(\\d{1,3})(?::(\\d{1,3}))?\\]"

/*
 * How an answer gives one: the same form, a parenthesised gloss between the
 * name and the bits, or a table row with the field and its bits in cells.
 */

#define CLAIMED_POSITION                                                     \
	"\\b([A-Z][A-Za-z0-9_]{1,31})[`*]*(?:\\s*\\([^)\\n]{0,60}\\))?\\s*[,:]?\\s*" \
	"(?:[—–-]\\s*)?bits?\\s*\\[(\\d{1,3})(?::(\\d{1,3}))?\\]"
#define CLAIMED_ROW                                                         \
	"^\\s*\\|\\s*[`*]*([A-Z][A-Za-z0-9_]{1,31})[`*]*[^|\\n]*\\|\\s*[`*]*" \
	"(?:bits?\\s*)?\\[(\\d{1,3})(?::(\\d{1,3}))?\\]"

#define SENTENCE_END "(?<=[.!?])\\s+"

static pthread_once_t not_identifiers_once = PTHREAD_ONCE_INIT;
static struct sp_set *not_identifiers;

static pthread_once_t force_attribution_once = PTHREAD_ONCE_INIT;
static const char *force_attribution;

/**
 * @brief Names a level.
 *
 * @param level  One of the NORMATIVE_CLAIMS_* levels.
 * @return "informative", "permission", "recommendation" or "requirement"; the
 *         number itself for any other value.
 */

static const char *level_name(int64_t level)
{
	switch (level) {
	case NORMATIVE_CLAIMS_INFORMATIVE:
		return "informative";
	case NORMATIVE_CLAIMS_PERMISSION:
		return "permission";
	case NORMATIVE_CLAIMS_RECOMMENDATION:
		return "recommendation";
	case NORMATIVE_CLAIMS_REQUIREMENT:
		return "requirement";
	default:
		return sp_fmt("%lld", (long long)level);
	}
}

/**
 * @brief Gives the level a stored modality stands for.
 *
 * @param modality  Stored modality; NULL or "" reads as NONE.
 * @return The level, informative for an unknown modality.
 */

static int64_t stored_level(const char *modality)
{
	const char *upper = sp_upper(sp_empty(modality) ? "NONE" : modality);

	if (sp_streq(upper, "SHALL") || sp_streq(upper, "MUST"))
		return NORMATIVE_CLAIMS_REQUIREMENT;

	if (sp_streq(upper, "SHOULD"))
		return NORMATIVE_CLAIMS_RECOMMENDATION;

	if (sp_streq(upper, "MAY"))
		return NORMATIVE_CLAIMS_PERMISSION;

	return NORMATIVE_CLAIMS_INFORMATIVE;
}

/**
 * @brief Gives the force an attribution word names.
 *
 * @param word  Attribution word, in lower case.
 * @return The level; -1 for a word that names none.
 */

static int64_t attributed_force(const char *word)
{
	static const struct {
		const char *word;
		int64_t level;
	} table[] = {
		{ "binding", NORMATIVE_CLAIMS_REQUIREMENT },
		{ "mandatory", NORMATIVE_CLAIMS_REQUIREMENT },
		{ "obligation", NORMATIVE_CLAIMS_REQUIREMENT },
		{ "obligatory", NORMATIVE_CLAIMS_REQUIREMENT },
		{ "requirement", NORMATIVE_CLAIMS_REQUIREMENT },
		{ "required", NORMATIVE_CLAIMS_REQUIREMENT },
		{ "recommendation", NORMATIVE_CLAIMS_RECOMMENDATION },
		{ "recommended", NORMATIVE_CLAIMS_RECOMMENDATION },
		{ "permission", NORMATIVE_CLAIMS_PERMISSION },
		{ "permitted", NORMATIVE_CLAIMS_PERMISSION },
		{ "optional", NORMATIVE_CLAIMS_PERMISSION },
	};
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(table); i++) {
		if (sp_streq(table[i].word, word))
			return table[i].level;
	}

	return -1;
}

/**
 * @brief Builds the set of tokens that are not identifiers, once.
 */

static void not_identifiers_init(void)
{
	struct sp_set *set = sp_set_of(
		"PDF", "HTML", "JSON", "XML", "ASCII", "UTF", "URL", "URI", "API", "CPU", "GPU",
		"RAM", "USB", "TODO", "NOTE", "WARNING", "ERROR", "INFO", "YES", "NO", "AND", "OR",
		"NOT", "THE", "ALL", "ANY", "ONE", "TWO", "MAY", "SHALL", "SHOULD", "MUST", "RULE",
		"SECTION", "TABLE", "FIGURE", "ANSI", "IEEE", "ISO", "IEC", "RFC", "NIST", "KIB",
		"MIB", "GIB", "TIB", "PIB", "EIB", NULL);
	struct sp_strv *bodies = sp_re_split_p("[,\\s]+", 0, sp_or(getenv("SPEAR_STANDARD_BODIES"),
								   ""), 0);
	size_t i;

	for (i = 0; i < bodies->len; i++) {
		if (*bodies->items[i])
			sp_set_add(set, sp_upper(bodies->items[i]));
	}

	not_identifiers = set;
}

/**
 * @brief Gives the upper-case tokens that have the identifier shape and are not field names.
 *
 * Acronyms every technical document uses about itself, binary size units,
 * and the standards bodies named by the SPEAR_STANDARD_BODIES environment
 * variable (comma or space separated), read once.
 *
 * @return The set, in upper case.
 */

const struct sp_set *normative_claims_not_identifiers(void)
{
	pthread_once(&not_identifiers_once, not_identifiers_init);

	return not_identifiers;
}

/**
 * @brief Builds the attribution pattern from the labelled kinds, once.
 */

static void force_attribution_init(void)
{
	force_attribution = sp_fmt("(?P<cite>(?:%s" FORCE_ATTRIBUTION_TAIL,
				   sp_join("|", provision_identity_labelled_kinds()));
}

/**
 * @brief Gives the pattern of a force credited to a named provision.
 *
 * @return The regular expression source.
 */

static const char *force_attribution_pattern(void)
{
	pthread_once(&force_attribution_once, force_attribution_init);

	return force_attribution;
}

/**
 * @brief Finds every match of the identifier pattern in a text.
 *
 * The pattern is the shape of a field, flag or symbol rather than of English:
 * an internal capital after a lower-case letter (AckV, ReqX), or capitalised
 * parts joined by a hyphen or an underscore (Req-V). Nothing is filtered or
 * deduplicated here; normative_claims_identifiers_in() does both.
 *
 * @param text  Text to scan; NULL reads as empty.
 * @return The matches, in order of occurrence.
 */

struct sp_strv *normative_claims_identifier_findall(const char *text)
{
	return sp_re_findall_p(IDENTIFIER, 0, sp_or(text, ""));
}

/**
 * @brief Gives one spelling for comparison: Req-V, ReqV and req_v are one name.
 *
 * @param token  Identifier as written.
 * @return The token in lower case, without hyphens, underscores or whitespace.
 */

char *normative_claims_normalise(const char *token)
{
	return sp_lower(sp_re_sub_p("[-_\\s]", 0, "", sp_or(token, "None"), 0));
}

/**
 * @brief Lists the technical identifiers a text uses, as it spells them.
 *
 * The one place the shape of an identifier is decided, for the evidence
 * ledger and for the record of what a turn read out of a repository.
 *
 * @param text  Text to scan; NULL reads as empty.
 * @return First occurrences in order, less the tokens that are not identifiers.
 */

struct sp_strv *normative_claims_identifiers_in(const char *text)
{
	struct sp_strv *tokens = sp_strv_unique(normative_claims_identifier_findall(text));
	struct sp_strv *found = sp_strv_new();
	const struct sp_set *excluded = normative_claims_not_identifiers();
	size_t i;

	for (i = 0; i < tokens->len; i++) {
		if (!sp_set_has(excluded, sp_upper(tokens->items[i])))
			sp_strv_push(found, tokens->items[i]);
	}

	return found;
}

/**
 * @brief Normalises every identifier a text uses.
 *
 * @param text  Text to scan.
 * @return The set of normalised identifiers.
 */

static struct sp_set *normalised_identifiers(const char *text)
{
	struct sp_strv *tokens = normative_claims_identifiers_in(text);
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; i < tokens->len; i++)
		sp_set_add(found, normative_claims_normalise(tokens->items[i]));

	return found;
}

/**
 * @brief Creates a unit with the defaults.
 *
 * @return A unit whose modality is "NONE" and whose other fields are "".
 */

struct evidence_unit *evidence_unit_new(void)
{
	struct evidence_unit *self = SP_NEW(struct evidence_unit);

	self->section = "";
	self->source_id = "";
	self->modality = "NONE";
	self->content_type = "";
	self->text = "";

	return self;
}

/**
 * @brief Gives what a unit is entitled to establish.
 *
 * The stronger of the stored modality and of the modal words of the text:
 * where the store disagrees with the words, the words win, because the words
 * are the document and the stored type is an extraction artefact.
 *
 * @param self  Unit.
 * @return One of the NORMATIVE_CLAIMS_* levels.
 */

int64_t evidence_unit_level(const struct evidence_unit *self)
{
	int64_t stored = stored_level(self->modality);
	int64_t spoken = NORMATIVE_CLAIMS_INFORMATIVE;
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(claim_patterns); i++) {
		if (sp_re_search_p(claim_patterns[i].pattern, SP_RE_I, sp_or(self->text, ""))) {
			spoken = claim_patterns[i].level;
			break;
		}
	}

	return stored > spoken ? stored : spoken;
}

/**
 * @brief Creates an empty evidence record.
 *
 * @return Evidence without units, over a new provision ledger.
 */

struct normative_evidence *normative_evidence_new(void)
{
	struct normative_evidence *self = SP_NEW(struct normative_evidence);

	self->units = sp_vec_new();
	self->provisions = provision_ledger_new();

	return self;
}

/**
 * @brief Writes a value as text, or a default when the value is falsy.
 *
 * @param value  Any value.
 * @param dflt   Text for a falsy value.
 * @return The text.
 */

static const char *str_or(const sp_val *value, const char *dflt)
{
	return spv_truthy(value) ? spv_to_str(value) : dflt;
}

/**
 * @brief Collects the units of a payload, at any depth.
 *
 * @param self  Evidence to extend.
 * @param node  Part of the payload.
 */

static void walk(struct normative_evidence *self, const sp_val *node)
{
	const char *key;
	sp_val *value;
	size_t i;

	if (spv_is_dict(node)) {
		sp_val *text = spv_get(node, "text");

		if (!spv_truthy(text))
			text = spv_get(node, "snippet");

		if (spv_is_str(text) && *sp_strip(spv_as_str(text))) {
			struct evidence_unit *unit = evidence_unit_new();

			unit->section = str_or(spv_get(node, "section"), "");
			unit->source_id = str_or(spv_get(node, "source_id"), "");
			unit->modality = str_or(spv_get(node, "modality"), "NONE");
			unit->content_type = str_or(spv_get(node, "content_type"), "");
			unit->text = spv_as_str(text);
			sp_vec_push(self->units, unit);
		}

		SPV_DICT_FOREACH(node, key, value) {
			(void)key;

			if (spv_is_dict(value) || spv_is_list(value))
				walk(self, value);
		}
	} else if (spv_is_list(node)) {
		for (i = 0; i < spv_len(node); i++)
			walk(self, spv_at(node, (int64_t)i));
	}
}

/**
 * @brief Collects the units and provisions of one tool result.
 *
 * Every dict of the payload, at any depth, whose "text" or "snippet" is a
 * non-blank string is a unit. The payload is not modified.
 *
 * @param self     Evidence to extend.
 * @param payload  Decoded tool result.
 * @return self; NULL with a pending error when the provision ledger fails.
 */

struct normative_evidence *normative_evidence_observe(struct normative_evidence *self,
						      const sp_val *payload)
{
	walk(self, payload);

	if (!provision_ledger_observe(self->provisions, payload))
		return NULL;

	return self;
}

/**
 * @brief Gives the text of every unit, one per line.
 *
 * @param self  Evidence.
 * @return The unit texts joined by newlines.
 */

char *normative_evidence_text(const struct normative_evidence *self)
{
	struct sp_strv *texts = sp_strv_new();
	size_t i;

	for (i = 0; i < self->units->len; i++)
		sp_strv_push(texts, ((const struct evidence_unit *)self->units->items[i])->text);

	return sp_join("\n", texts);
}

/**
 * @brief Tells whether anything was retrieved.
 *
 * @param self  Evidence.
 * @return True when there is at least one unit.
 */

bool normative_evidence_knows_anything(const struct normative_evidence *self)
{
	return self->units->len > 0;
}

/**
 * @brief Gives the strongest thing the retrieved evidence establishes.
 *
 * @param self  Evidence.
 * @return The highest unit level, informative when there is no unit.
 */

int64_t normative_evidence_level(const struct normative_evidence *self)
{
	int64_t best = NORMATIVE_CLAIMS_INFORMATIVE;
	size_t i;

	for (i = 0; i < self->units->len; i++) {
		int64_t level = evidence_unit_level(static_cast<const struct evidence_unit*>(self->units->items[i]));

		if (i == 0 || level > best)
			best = level;
	}

	return best;
}

/**
 * @brief Collects every technical identifier the evidence itself uses, normalised.
 *
 * Normalised because a document spells one field two ways (Req-V in a
 * heading, ReqV in a table row) and an answer may pick either.
 *
 * @param self  Evidence.
 * @return The normalised identifiers.
 */

struct sp_set *normative_evidence_identifiers(const struct normative_evidence *self)
{
	return normalised_identifiers(normative_evidence_text(self));
}

/**
 * @brief Lists the identifiers the evidence uses, as it spells them.
 *
 * For telling a writer which spelling the document actually uses.
 *
 * @param self  Evidence.
 * @return The distinct spellings, sorted.
 */

struct sp_strv *normative_evidence_identifier_forms(const struct normative_evidence *self)
{
	struct sp_strv *tokens = normative_claims_identifier_findall(normative_evidence_text(self));
	const struct sp_set *excluded = normative_claims_not_identifiers();
	struct sp_set *forms = sp_set_new();
	size_t i;

	for (i = 0; i < tokens->len; i++) {
		if (!sp_set_has(excluded, sp_upper(tokens->items[i])))
			sp_set_add(forms, tokens->items[i]);
	}

	return sp_set_sorted(forms);
}

/**
 * @brief Selects the units that restrict rather than permit.
 *
 * @param self  Evidence.
 * @return Vector of struct evidence_unit * whose text prohibits or bounds a quantity.
 */

struct sp_vec *normative_evidence_restrictive_units(const struct normative_evidence *self)
{
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < self->units->len; i++) {
		const struct evidence_unit *unit = static_cast<const struct evidence_unit*>(self->units->items[i]);

		if (sp_re_search_p(RESTRICTIVE, SP_RE_I, unit->text))
			sp_vec_push(found, (void *)unit);
	}

	return found;
}

/**
 * @brief Tells whether a retrieved unit states a bound.
 *
 * @param self  Evidence.
 * @return True when the text of some unit states a maximum, a minimum or an exact count.
 */

bool normative_evidence_states_a_bound(const struct normative_evidence *self)
{
	size_t i;

	for (i = 0; i < self->units->len; i++) {
		const struct evidence_unit *unit = static_cast<const struct evidence_unit*>(self->units->items[i]);

		if (sp_re_search_p(STATES_BOUND, SP_RE_I, unit->text))
			return true;
	}

	return false;
}

/**
 * @brief Resolves the provisions an answer cites.
 *
 * Asked of the provision ledger: substring matching against unit text cannot
 * tell a Rule from a Recommendation sharing a label and often a unit.
 *
 * @param self       Evidence.
 * @param answer     Answer text; NULL reads as empty.
 * @param resolved   Receives the keys of the cited provisions, as the ledger
 *                   gives them.
 * @param ambiguous  Receives the citations that name more than one provision,
 *                   as the ledger reports them.
 * @return 0; -1 with a pending error when the ledger fails.
 */

int normative_evidence_cited_provisions(const struct normative_evidence *self,
					const char *answer, struct sp_vec **resolved,
					struct sp_vec **ambiguous)
{
	return provision_ledger_references_in(self->provisions, sp_or(answer, ""), resolved,
					      ambiguous);
}

/**
 * @brief Gives the provision records an answer points at, as evidence.
 *
 * A record is returned only when the printed label names exactly one
 * declaration: nothing is grounded by guessing which instance was meant.
 *
 * @param self    Evidence.
 * @param answer  Answer text; NULL reads as empty.
 * @return Vector of struct provision_record *; NULL with a pending error on failure.
 */

struct sp_vec *normative_evidence_cited_units(const struct normative_evidence *self,
					      const char *answer)
{
	struct sp_vec *resolved, *ambiguous, *found = sp_vec_new();
	size_t i;

	if (normative_evidence_cited_provisions(self, answer, &resolved, &ambiguous) < 0)
		return NULL;

	for (i = 0; i < resolved->len; i++) {
		const struct provision_key *key = static_cast<const struct provision_key*>(resolved->items[i]);
		struct provision_record *record =
			provision_ledger_get(self->provisions, key ? &key->base : NULL);

		if (record)
			sp_vec_push(found, record);
	}

	return found;
}

/**
 * @brief Gives the exact provision instances an answer rests on.
 *
 * Carried through rather than derived again from the rendered citation: a
 * printed label may name several declarations.
 *
 * @param self    Evidence.
 * @param answer  Answer text; NULL reads as empty.
 * @return Vector of struct provision_instance_id *, one per cited record; NULL
 *         with a pending error on failure.
 */

struct sp_vec *normative_evidence_cited_instances(const struct normative_evidence *self,
						  const char *answer)
{
	struct sp_vec *records = normative_evidence_cited_units(self, answer);
	struct sp_vec *found;
	size_t i;

	if (!records)
		return NULL;

	found = sp_vec_new();

	for (i = 0; i < records->len; i++) {
		struct provision_instance_id *identity =
			provision_record_instance_id(static_cast<const struct provision_record*>(records->items[i]));

		if (!identity)
			return NULL;

		sp_vec_push(found, identity);
	}

	return found;
}

/**
 * @brief Tells whether a unit carries a citation.
 *
 * A citation with a kind must match kind and number, whatever the spacing
 * and case; a bare number may match anything carrying it.
 *
 * @param unit  Evidence unit.
 * @param item  Citation as written.
 * @return True when the unit's text carries it.
 */

static bool names_citation(const struct evidence_unit *unit, const char *item)
{
	struct sp_strv *parts, *escaped;
	size_t i;

	if (!sp_contains(item, " "))
		return sp_contains(unit->text, item);

	parts = sp_split(item, " ");
	escaped = sp_strv_new();

	for (i = 0; i < parts->len; i++)
		sp_strv_push(escaped, sp_re_escape(parts->items[i]));

	return sp_re_search_p(sp_join("\\s+", escaped), SP_RE_I, unit->text) != NULL;
}

/**
 * @brief Gives the level of the units that carry the given citations.
 *
 * A citation with a kind ("Rule 8.3.1.5-2") must match kind and number,
 * whatever the spacing and case; a bare number matches any unit carrying it.
 *
 * @param self       Evidence.
 * @param citations  Citations as written.
 * @return The highest level among the matching units; the level of all the
 *         evidence when no unit matches.
 */

int64_t normative_evidence_level_for(const struct normative_evidence *self,
				     const struct sp_strv *citations)
{
	int64_t best = 0;
	bool any = false;
	size_t i, j;

	for (i = 0; i < self->units->len; i++) {
		const struct evidence_unit *unit = static_cast<const struct evidence_unit*>(self->units->items[i]);

		for (j = 0; citations && j < citations->len; j++) {
			if (names_citation(unit, citations->items[j])) {
				int64_t level = evidence_unit_level(unit);

				if (!any || level > best)
					best = level;

				any = true;
				break;
			}
		}
	}

	return any ? best : normative_evidence_level(self);
}

/**
 * @brief Collects the values the retrieved clauses actually bound things to.
 *
 * "only one bit out of three" states a bound of one; the three is the size of
 * the set being chosen from.
 *
 * @param self  Evidence.
 * @return The values in lower case, as digits or as number words.
 */

struct sp_set *normative_evidence_bound_values(const struct normative_evidence *self)
{
	struct sp_set *found = sp_set_new();
	size_t i, j;

	for (i = 0; i < self->units->len; i++) {
		const struct evidence_unit *unit = static_cast<const struct evidence_unit*>(self->units->items[i]);
		struct sp_vec *matches = sp_re_finditer_p(BOUND_VALUE, SP_RE_I, unit->text);

		for (j = 0; matches && j < matches->len; j++) {
			const char *value = sp_match_named(static_cast<const struct sp_match*>(matches->items[j]), "value");

			if (sp_empty(value))
				value = sp_match_named(static_cast<const struct sp_match*>(matches->items[j]), "value2");

			if (!sp_empty(value))
				sp_set_add(found, sp_lower(value));
		}
	}

	return found;
}

/**
 * @brief Tells whether a clause states a bound and names this value.
 *
 * @param self   Evidence.
 * @param value  Value as digits or as a number word from one to ten.
 * @return True when a retrieved clause bounds something to this value, in
 *         either spelling.
 */

bool normative_evidence_states_bound_of(const struct normative_evidence *self,
					const char *value)
{
	static const char *const spelled[][2] = {
		{ "1", "one" }, { "2", "two" },	  { "3", "three" }, { "4", "four" },
		{ "5", "five" }, { "6", "six" },  { "7", "seven" }, { "8", "eight" },
		{ "9", "nine" }, { "10", "ten" },
	};
	struct sp_set *forms = sp_set_new(), *bounds;
	const char *text = sp_or(value, "None");
	const char *lower = sp_lower(text);
	size_t i;

	sp_set_add(forms, lower);

	for (i = 0; i < SP_ARRAY_LEN(spelled); i++) {
		if (sp_streq(spelled[i][0], text))
			sp_set_add(forms, spelled[i][1]);

		if (sp_streq(spelled[i][1], lower))
			sp_set_add(forms, spelled[i][0]);
	}

	sp_set_del(forms, "");
	bounds = normative_evidence_bound_values(self);

	return !sp_set_isdisjoint(forms, bounds);
}

/**
 * @brief Extracts the opening claim of an answer, as prose.
 *
 * The first sentence of the first line that is neither blank nor a preface
 * added by the guards, without its leading markup.
 *
 * @param answer  Answer text; NULL reads as empty.
 * @return The sentence, "" when the answer has none.
 */

char *normative_claims_principal(const char *answer)
{
	struct sp_strv *lines = sp_splitlines(sp_or(answer, ""), false);
	size_t i;

	for (i = 0; i < lines->len; i++) {
		char *stripped = sp_strip(sp_lstrip_chars(sp_strip(lines->items[i]), "#*-> "));

		/* Guard prefaces are the harness speaking, not the answer. */

		if (!*stripped || sp_startswith(stripped, "No source file was read") ||
		    sp_startswith(stripped, "Sources read:") ||
		    sp_startswith(stripped, "Clauses read"))
			continue;

		return sp_strdup(sp_re_split_p(SENTENCE_END, 0, stripped, 0)->items[0]);
	}

	return sp_strdup("");
}

/**
 * @brief Reads what a sentence asserts.
 *
 * Two readings, and the stronger one is the claim: the sentence's own modal
 * words, unless the sentence denies them, and an opening "yes" to a question
 * that asks about an obligation, which asserts it without any modal word.
 *
 * @param sentence  Sentence to read; NULL reads as empty.
 * @param question  Question being answered; NULL reads as empty.
 * @return The level as an int value, NULL when the sentence asserts none.
 */

sp_val *normative_claims_claim_level(const char *sentence, const char *question)
{
	sp_val *spoken = NULL, *affirmed = NULL;
	size_t i, m;

	sentence = sp_or(sentence, "");
	question = sp_or(question, "");

	for (i = 0; i < SP_ARRAY_LEN(claim_patterns) && !spoken; i++) {
		struct sp_vec *matches = sp_re_finditer_p(claim_patterns[i].pattern, SP_RE_I,
							  sentence);

		for (m = 0; matches && m < matches->len; m++) {
			char *before = sp_strndup(sentence,
						  (size_t)sp_match_start(static_cast<const struct sp_match*>(matches->items[m]), 0));

			if (!sp_re_search_p(DENIED_FORCE, SP_RE_I, before)) {
				spoken = spv_int(claim_patterns[i].level);
				break;
			}
		}
	}

	if (sp_re_match_p(AFFIRM, SP_RE_I, sentence)) {
		for (i = 0; i < SP_ARRAY_LEN(ask_patterns); i++) {
			if (sp_re_search_p(ask_patterns[i].pattern, SP_RE_I, question)) {
				affirmed = spv_int(ask_patterns[i].level);
				break;
			}
		}
	}

	if (!spoken)
		return affirmed;

	if (!affirmed)
		return spoken;

	return spv_as_int(spoken, 0) > spv_as_int(affirmed, 0) ? spoken : affirmed;
}

/**
 * @brief Collects the code-read names an answer credits to the standard itself.
 *
 * @param answer     Answer text.
 * @param from_code  Normalised names read from code and not in the evidence.
 * @param binding    Standard binding; may be NULL.
 * @return The names of from_code used in a sentence stating a requirement.
 */

static struct sp_set *attributed_identifiers(const char *answer, const struct sp_set *from_code,
					     const sp_val *binding)
{
	struct sp_strv *sentences = normative_precedence_sentences(answer);
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; i < sentences->len; i++) {
		if (!normative_precedence_states_a_requirement(sentences->items[i], binding))
			continue;

		sp_set_update(found, normalised_identifiers(sentences->items[i]));
	}

	return sp_set_intersection(found, from_code);
}

/**
 * @brief Collects the request-named names an answer puts inside what the standard states.
 *
 * Narrower than the code-read test: a sentence applying a clause to the thing
 * the request names is the expected shape, so only a name inside the clause's
 * own content is credited.
 *
 * @param answer        Answer text.
 * @param from_request  Normalised names of the request not in the evidence.
 * @param binding       Standard binding; may be NULL.
 * @return The names of from_request inside stated content.
 */

static struct sp_set *credited_identifiers(const char *answer,
					   const struct sp_set *from_request,
					   const sp_val *binding)
{
	struct sp_strv *sentences = normative_precedence_sentences(answer);
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; i < sentences->len; i++)
		sp_set_update(found, normalised_identifiers(
					     normative_precedence_stated_content(sentences->items[i],
										 binding)));

	return sp_set_intersection(found, from_request);
}

/**
 * @brief Finds the technical identifiers the answer introduces and nothing grounds.
 *
 * Three things can be behind a name: the retrieved clauses, the code the turn
 * read and the operator's request. Code and the request ground a name only
 * for saying which implementation entity is meant; a name credited to the
 * standard must be in the retrieved clauses.
 *
 * @param answer     Answer text.
 * @param evidence   Evidence of the turn.
 * @param permitted  Names the turn read out of a repository; may be NULL.
 * @param binding    Standard binding, for recognising the standard as the
 *                   speaker of a sentence; may be NULL.
 * @param requested  Names the operator's request uses; may be NULL.
 * @return List of dicts with "kind", "identifier", "read_from_code" and
 *         "provenance"; empty when nothing was retrieved. NULL with a pending
 *         error on failure.
 */

sp_val *normative_claims_identifier_findings(const char *answer,
					     const struct normative_evidence *evidence,
					     const struct sp_set *permitted,
					     const sp_val *binding,
					     const struct sp_strv *requested)
{
	struct sp_set *documented, *from_code = sp_set_new(), *from_request = sp_set_new();
	struct sp_set *outside, *attributed = sp_set_new();
	struct sp_strv *names, *tokens;
	sp_val *found = spv_list();
	size_t i;

	if (!normative_evidence_knows_anything(evidence))
		return found;

	documented = normative_evidence_identifiers(evidence);
	names = sp_set_items(permitted);

	for (i = 0; i < names->len; i++)
		sp_set_add(from_code, normative_claims_normalise(names->items[i]));

	for (i = 0; requested && i < requested->len; i++)
		sp_set_add(from_request, normative_claims_normalise(requested->items[i]));

	from_code = sp_set_difference(from_code, documented);
	from_request = sp_set_difference(from_request, documented);
	outside = sp_set_union(from_code, from_request);

	if (sp_set_len(from_code))
		sp_set_update(attributed, attributed_identifiers(answer, from_code, binding));

	if (sp_set_len(from_request))
		sp_set_update(attributed, credited_identifiers(answer, from_request, binding));

	tokens = normative_claims_identifiers_in(answer);

	for (i = 0; i < tokens->len; i++) {
		const char *token = tokens->items[i];
		char *key = normative_claims_normalise(token);
		const char *provenance = "";

		if (sp_set_has(documented, key))
			continue;

		if (sp_set_has(outside, key) && !sp_set_has(attributed, key))
			continue;

		if (sp_set_has(from_request, key))
			provenance = NORMATIVE_CLAIMS_REFERENT_FROM_REQUEST;
		else if (sp_set_has(from_code, key))
			provenance = NORMATIVE_CLAIMS_REFERENT_FROM_CODE;

		spv_append(found, spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER),
					      "identifier", spv_str(token),
					      "read_from_code", spv_bool(sp_set_has(from_code, key)),
					      "provenance", spv_str(provenance), NULL));
	}

	return found;
}

/**
 * @brief Lists the citations of an answer as written, keeping the kind when given.
 *
 * The number alone is ambiguous: a document may number its Rules and its
 * Recommendations independently inside a section.
 *
 * @param answer  Answer text.
 * @return The citations, each once, sorted.
 */

static struct sp_strv *citations_of(const char *answer)
{
	struct sp_vec *matches = sp_re_finditer_p(RULE_ID, SP_RE_I, sp_or(answer, ""));
	struct sp_set *found = sp_set_new();
	size_t i;

	for (i = 0; matches && i < matches->len; i++) {
		const char *kind = sp_match_named(static_cast<const struct sp_match*>(matches->items[i]), "kind");
		const char *identifier = sp_match_named(static_cast<const struct sp_match*>(matches->items[i]), "id");

		sp_set_add(found, !sp_empty(kind) ? sp_fmt("%s %s", sp_capitalize(kind), identifier) :
						    identifier);
	}

	return sp_set_sorted(found);
}

/**
 * @brief Gives the strongest force among records.
 *
 * @param records  Vector of struct provision_record *, not empty.
 * @param force    Receives the strongest effective force.
 * @return 0; -1 with a pending error.
 */

static int strongest_force(const struct sp_vec *records, int64_t *force)
{
	size_t i;

	for (i = 0; i < records->len; i++) {
		int64_t level = provision_record_effective_force(static_cast<const struct provision_record*>(records->items[i]));

		if (sp_err())
			return -1;

		if (i == 0 || level > *force)
			*force = level;
	}

	return 0;
}

/**
 * @brief Finds a conclusion stronger than the evidence it rests on.
 *
 * Compared against the provisions the answer cites, each capped by what its
 * printed role may impose, not against the strongest thing retrieved.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @param question  Question being answered; may be NULL.
 * @return List of at most one dict with "kind", "sentence", "claimed" and
 *         "supported". NULL with a pending error on failure.
 */

sp_val *normative_claims_modality_findings(const char *answer,
					   const struct normative_evidence *evidence,
					   const char *question)
{
	sp_val *found = spv_list(), *claimed;
	struct sp_vec *cited;
	int64_t supported;
	char *sentence;

	if (!normative_evidence_knows_anything(evidence))
		return found;

	sentence = normative_claims_principal(answer);
	claimed = normative_claims_claim_level(sentence, question);

	if (!claimed)
		return found;

	cited = normative_evidence_cited_units(evidence, answer);

	if (!cited)
		return NULL;

	/*
	 * What each cited provision is entitled to establish: its own words,
	 * capped by what its printed role may impose.
	 */

	if (cited->len) {
		if (strongest_force(cited, &supported) < 0)
			return NULL;
	} else {
		supported = normative_evidence_level_for(evidence, citations_of(answer));
	}

	if (spv_as_int(claimed, 0) <= supported)
		return found;

	spv_append(found, spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_STRENGTHENED_MODALITY),
				      "sentence", spv_str(sentence),
				      "claimed", spv_str(level_name(spv_as_int(claimed, 0))),
				      "supported", spv_str(level_name(supported)), NULL));

	return found;
}

/**
 * @brief Tells whether a cited record is a restrictive requirement.
 *
 * @param record      Provision record.
 * @param restricts   Receives the answer.
 * @return 0; -1 with a pending error.
 */

static int restrictive_record(const struct provision_record *record, bool *restricts)
{
	int64_t force;

	*restricts = false;

	if (!sp_re_search_p(RESTRICTIVE, SP_RE_I, sp_or(record->text, "")))
		return 0;

	force = provision_record_effective_force(record);

	if (sp_err())
		return -1;

	*restricts = force >= NORMATIVE_CLAIMS_REQUIREMENT;

	return 0;
}

/**
 * @brief Checks the principal conclusion against the evidence, and against itself.
 *
 * Fires when an affirmative opening is reversed further down the answer, or
 * when every provision the answer cites is a restrictive requirement.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @param question  Question being answered; unused, may be NULL.
 * @return List of at most one dict with "kind", "sentence", "contradicted_by"
 *         and "source". NULL with a pending error on failure.
 */

sp_val *normative_claims_coherence_findings(const char *answer,
					    const struct normative_evidence *evidence,
					    const char *question)
{
	sp_val *found = spv_list();
	struct sp_strv *parts, *reversal = sp_strv_new();
	struct sp_vec *cited;
	const struct provision_record *first;
	bool affirmed, denied, restricts, all = true;
	char *sentence, *body;
	size_t i;

	sentence = normative_claims_principal(answer);

	if (!*sentence)
		return found;

	affirmed = sp_re_match_p(AFFIRM, SP_RE_I, sentence) != NULL;
	denied = sp_re_match_p(DENY, SP_RE_I, sentence) != NULL;

	if (!(affirmed || denied))
		return found;

	body = sp_cpslice(sp_or(answer, ""), (int64_t)sp_cplen(sentence), SP_END);
	parts = sp_re_split_p(SENTENCE_END, 0, body, 0);

	for (i = 0; i < parts->len; i++) {
		if (sp_re_search_p(RESTRICTIVE, SP_RE_I, parts->items[i]) &&
		    sp_re_search_p("\\b(?:shall|must|only)\\b", SP_RE_I, parts->items[i]))
			sp_strv_push(reversal, parts->items[i]);
	}

	if (affirmed && reversal->len) {
		spv_append(found,
			   spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION),
				       "sentence", spv_str(sentence),
				       "contradicted_by", spv_str(sp_cpslice(reversal->items[0], 0, 200)),
				       "source", spv_str("self"), NULL));

		return found;
	}

	/*
	 * The evidence branch has to be narrow: a turn that reads a whole
	 * chapter reads restrictive rules beside permissive ones. It fires only
	 * when every provision the answer cites is restrictive.
	 */

	if (!affirmed)
		return found;

	cited = normative_evidence_cited_units(evidence, answer);

	if (!cited)
		return NULL;

	if (!cited->len)
		return found;

	for (i = 0; i < cited->len && all; i++) {
		if (restrictive_record(static_cast<const struct provision_record*>(cited->items[i]), &restricts) < 0)
			return NULL;

		all = restricts;
	}

	if (!all)
		return found;

	first = static_cast<const struct provision_record*>(cited->items[0]);
	spv_append(found, spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION),
				      "sentence", spv_str(sentence),
				      "contradicted_by",
				      spv_str(sp_cpslice(sp_or(first->text, ""), 0, 200)),
				      "source",
				      spv_str(sp_empty(first->source_id) ? sp_or(first->key->section, "") :
									  first->source_id),
				      NULL));

	return found;
}

/**
 * @brief Finds a bound asserted where no retrieved clause states one.
 *
 * Only when the question asks for a bound. Structural enumeration is not
 * normative cardinality: the bound has to come from a clause.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @param question  Question being answered; may be NULL.
 * @return List of at most one dict with "kind", "sentence" and "asserted".
 */

sp_val *normative_claims_cardinality_findings(const char *answer,
					      const struct normative_evidence *evidence,
					      const char *question)
{
	sp_val *found = spv_list();
	struct sp_match *number;
	char *sentence;

	if (!sp_re_search_p(ASKS_BOUND, SP_RE_I, sp_or(question, "")))
		return found;

	sentence = normative_claims_principal(answer);
	number = sp_re_search_p(NUMBER, SP_RE_I, sentence);

	if (!number)
		return found;

	if (normative_evidence_states_bound_of(evidence, sp_match_group(number, 1)))
		return found;

	spv_append(found, spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_UNSUPPORTED_CARDINALITY),
				      "sentence", spv_str(sentence),
				      "asserted", spv_str(sp_match_group(number, 1)), NULL));

	return found;
}

/**
 * @brief Finds a named provision credited with a force its role cannot carry.
 *
 * A claim about one provision ("Observation 8.4.1.1-1 is a binding
 * requirement") is judged on that provision, whatever else the answer cites.
 * An ambiguous citation is left to the ambiguity check.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @return List of dicts with "kind", "reference", "role", "claimed",
 *         "supported" and "sentence", one per provision. NULL with a pending
 *         error on failure.
 */

sp_val *normative_claims_attribution_findings(const char *answer,
					      const struct normative_evidence *evidence)
{
	sp_val *found = spv_list();
	struct sp_set *seen = sp_set_new();
	struct sp_vec *matches;
	size_t i;

	if (!normative_evidence_knows_anything(evidence))
		return found;

	matches = sp_re_finditer_p(force_attribution_pattern(), SP_RE_I, sp_or(answer, ""));

	for (i = 0; matches && i < matches->len; i++) {
		const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[i]);
		const struct provision_key *key;
		struct provision_record *record;
		int64_t claimed, supported;
		char *reference;

		if (sp_re_search_p(NEGATED, SP_RE_I, sp_match_named(match, "between")))
			continue;

		claimed = attributed_force(sp_lower(sp_match_named(match, "force")));
		key = provision_ledger_resolve(evidence->provisions, sp_match_named(match, "cite"));

		if (!key && sp_err()) {
			if (!sp_err_is(&AmbiguousReference))
				return NULL;

			/* Reported by the ambiguity check, not guessed at. */

			sp_err_clear();
			continue;
		}

		record = key ? provision_ledger_get(evidence->provisions, &key->base) : NULL;

		if (!record)
			continue;

		supported = provision_record_effective_force(record);

		if (sp_err())
			return NULL;

		if (claimed <= supported)
			continue;

		reference = provision_identity_key_str(record->key);

		if (sp_set_has(seen, reference))
			continue;

		sp_set_add(seen, reference);
		spv_append(found, spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_MISATTRIBUTED_FORCE),
					      "reference", spv_str(reference),
					      "role", spv_str(provision_record_role(record)),
					      "claimed", spv_str(level_name(claimed)),
					      "supported", spv_str(level_name(supported)),
					      "sentence", spv_str(sp_match_group(match, 0)), NULL));
	}

	return found;
}

/**
 * @brief Finds the citations that name more than one provision.
 *
 * A document may number each kind independently, so a bare number can name a
 * Rule and a Recommendation of different modality; the reference is reported
 * instead of one being picked.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @return List of dicts with "kind", "reference" and "candidates" (list of
 *         str). NULL with a pending error on failure.
 */

sp_val *normative_claims_ambiguity_findings(const char *answer,
					    const struct normative_evidence *evidence)
{
	struct sp_vec *resolved, *ambiguous;
	sp_val *found = spv_list();
	size_t i;

	if (!normative_evidence_knows_anything(evidence))
		return found;

	if (normative_evidence_cited_provisions(evidence, answer, &resolved, &ambiguous) < 0)
		return NULL;

	for (i = 0; i < ambiguous->len; i++) {
		const struct ambiguous_reference *problem = static_cast<const struct ambiguous_reference*>(ambiguous->items[i]);

		spv_append(found, spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_AMBIGUOUS_CITATION),
					      "reference", spv_str(problem->reference),
					      "candidates", spv_from_strv(problem->names), NULL));
	}

	return found;
}

/**
 * @brief Reads a bit position from its high and low bounds.
 *
 * @param high  High bit, as digits.
 * @param low   Low bit, as digits; NULL or "" for a single bit.
 * @return List of the high and the low bit.
 */

static sp_val *position_of(const char *high, const char *low)
{
	return spv_list_of(2, spv_int(sp_to_int(high)),
			   spv_int(sp_to_int(sp_empty(low) ? high : low)));
}

/**
 * @brief Writes a bit position as a register description does.
 *
 * @param position  List of the high and the low bit.
 * @return "[high]" for a single bit, "[high:low]" otherwise.
 */

static char *render_position(const sp_val *position)
{
	int64_t high = spv_as_int(spv_at(position, 0), 0);
	int64_t low = spv_as_int(spv_at(position, 1), 0);

	if (high == low)
		return sp_fmt("[%lld]", (long long)high);

	return sp_fmt("[%lld:%lld]", (long long)high, (long long)low);
}

/**
 * @brief Orders two positions from the highest.
 *
 * @param a    First position.
 * @param b    Second position.
 * @param ctx  Unused.
 * @return Negative when a sorts first.
 */

static int position_desc(const void *a, const void *b, void *ctx)
{
	return spv_cmp(static_cast<const sp_val*>(b), static_cast<const sp_val*>(a));
}

/**
 * @brief Finds a field placed where no retrieved description puts it.
 *
 * Only fields the evidence itself positions ("IRM, bit [40]") are checked,
 * and a claim stands if it matches any position stated for that name.
 *
 * @param answer    Answer text.
 * @param evidence  Evidence of the turn.
 * @return List of dicts with "kind", "identifier", "claimed" and "stated".
 */

sp_val *normative_claims_position_findings(const char *answer,
					   const struct normative_evidence *evidence)
{
	static const struct {
		const char *pattern;
		int flags;
	} claimed_patterns[] = {
		{ CLAIMED_POSITION, 0 },
		{ CLAIMED_ROW, SP_RE_M },
	};
	struct sp_map *stated = sp_map_new(); /* name -> list of positions */
	struct sp_set *seen = sp_set_new();
	sp_val *problems = spv_list();
	size_t i, j, p;

	for (i = 0; i < evidence->units->len; i++) {
		const struct evidence_unit *unit = static_cast<const struct evidence_unit*>(evidence->units->items[i]);
		struct sp_vec *matches = sp_re_finditer_p(STATED_POSITION, 0, unit->text);

		for (j = 0; matches && j < matches->len; j++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[j]);
			sp_val *positions = static_cast<sp_val*>(sp_map_get(stated, sp_match_group(match, 1)));
			sp_val *position = position_of(sp_match_group(match, 2),
						       sp_match_group(match, 3));

			if (!positions) {
				positions = spv_list();
				sp_map_set(stated, sp_match_group(match, 1), positions);
			}

			if (!spv_contains(positions, position))
				spv_append(positions, position);
		}
	}

	if (!stated->len)
		return problems;

	for (p = 0; p < SP_ARRAY_LEN(claimed_patterns); p++) {
		struct sp_vec *matches = sp_re_finditer_p(claimed_patterns[p].pattern,
							  claimed_patterns[p].flags,
							  sp_or(answer, ""));

		for (j = 0; matches && j < matches->len; j++) {
			const struct sp_match *match = static_cast<const struct sp_match*>(matches->items[j]);
			const char *name = sp_match_group(match, 1);
			sp_val *claimed = position_of(sp_match_group(match, 2),
						      sp_match_group(match, 3));
			sp_val *positions = static_cast<sp_val*>(sp_map_get(stated, name)), *sorted;
			struct sp_strv *rendered = sp_strv_new();
			char *pair;
			size_t k;

			if (!positions || spv_contains(positions, claimed))
				continue;

			pair = spv_repr(spv_list_of(2, spv_str(name), claimed));

			if (sp_set_has(seen, pair))
				continue;

			sp_set_add(seen, pair);
			sorted = spv_copy(positions);
			spv_sort(sorted, position_desc, NULL);

			for (k = 0; k < spv_len(sorted); k++)
				sp_strv_push(rendered, render_position(spv_at(sorted, (int64_t)k)));

			spv_append(problems,
				   spv_dict_of("kind", spv_str(NORMATIVE_CLAIMS_MISPOSITIONED_FIELD),
					       "identifier", spv_str(name),
					       "claimed", spv_str(render_position(claimed)),
					       "stated", spv_str(sp_join(", ", rendered)), NULL));
		}
	}

	return problems;
}

/**
 * @brief Runs every check on an answer.
 *
 * @param answer     Answer text.
 * @param evidence   Evidence of the turn.
 * @param question   Question being answered; may be NULL.
 * @param permitted  Names the turn read out of a repository; may be NULL.
 * @param binding    Standard binding; may be NULL.
 * @param requested  Names the operator's request uses; may be NULL.
 * @return The findings of the ambiguity, identifier, modality, coherence,
 *         cardinality, attribution and position checks, in that order. NULL
 *         with a pending error on failure.
 */

sp_val *normative_claims_findings(const char *answer, const struct normative_evidence *evidence,
				  const char *question, const struct sp_set *permitted,
				  const sp_val *binding, const struct sp_strv *requested)
{
	sp_val *found = spv_list(), *part;

	part = normative_claims_ambiguity_findings(answer, evidence);

	if (!part)
		return NULL;

	spv_extend(found, part);
	part = normative_claims_identifier_findings(answer, evidence, permitted, binding, requested);

	if (!part)
		return NULL;

	spv_extend(found, part);
	part = normative_claims_modality_findings(answer, evidence, question);

	if (!part)
		return NULL;

	spv_extend(found, part);
	part = normative_claims_coherence_findings(answer, evidence, question);

	if (!part)
		return NULL;

	spv_extend(found, part);
	spv_extend(found, normative_claims_cardinality_findings(answer, evidence, question));
	part = normative_claims_attribution_findings(answer, evidence);

	if (!part)
		return NULL;

	spv_extend(found, part);
	spv_extend(found, normative_claims_position_findings(answer, evidence));

	return found;
}

/**
 * @brief Writes the line that reports one ungrounded identifier.
 *
 * @param problem  Finding of kind NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER.
 * @return The line.
 */

static char *identifier_line(const sp_val *problem)
{
	const char *provenance = spv_get_str(problem, "provenance");
	const char *where = NULL;

	if (sp_streq(provenance, NORMATIVE_CLAIMS_REFERENT_FROM_REQUEST))
		where = "named in the request but credited to the standard";
	else if (sp_streq(provenance, NORMATIVE_CLAIMS_REFERENT_FROM_CODE))
		where = "read from source code but credited to the standard";

	if (where)
		return sp_fmt("  - %s: named in the answer, %s, which no retrieved unit supports.",
			      spv_to_str(spv_get(problem, "identifier")), where);

	return sp_fmt("  - %s: named in the answer, present in no retrieved unit.",
		      spv_to_str(spv_get(problem, "identifier")));
}

/**
 * @brief Writes what replaces an answer the evidence does not support.
 *
 * @param problems  Findings.
 * @param evidence  Evidence of the turn.
 * @return The note.
 */

static char *note(const sp_val *problems, const struct normative_evidence *evidence)
{
	struct sp_strv *lines = sp_strv_new();
	size_t i;

	sp_strv_push(lines, "The retrieved normative evidence does not support this answer "
			    "as written, so it is withheld rather than shown.");

	for (i = 0; i < spv_len(problems); i++) {
		const sp_val *problem = spv_at(problems, (int64_t)i);
		const char *kind = spv_get_str(problem, "kind");

#define FIELD(name) spv_to_str(spv_get(problem, name))

		if (sp_streq(kind, NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER))
			sp_strv_push(lines, identifier_line(problem));
		else if (sp_streq(kind, NORMATIVE_CLAIMS_STRENGTHENED_MODALITY))
			sp_strv_push(lines, sp_fmt("  - the conclusion states a %s; the evidence "
						   "establishes a %s.",
						   FIELD("claimed"), FIELD("supported")));
		else if (sp_streq(kind, NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION))
			sp_strv_push(lines, "  - the opening conclusion contradicts the evidence "
					    "the answer itself relies on.");
		else if (sp_streq(kind, NORMATIVE_CLAIMS_AMBIGUOUS_CITATION))
			sp_strv_push(lines,
				     sp_fmt("  - %s names more than one provision (%s); which one "
					    "is meant decides the answer.",
					    FIELD("reference"),
					    sp_join(", ", spv_to_strv(spv_get(problem, "candidates")))));
		else if (sp_streq(kind, NORMATIVE_CLAIMS_UNSUPPORTED_CARDINALITY))
			sp_strv_push(lines, sp_fmt("  - a bound of %s is asserted; no retrieved "
						   "clause states one. Counting flags, types or "
						   "examples does not establish a limit.",
						   FIELD("asserted")));
		else if (sp_streq(kind, NORMATIVE_CLAIMS_MISPOSITIONED_FIELD))
			sp_strv_push(lines, sp_fmt("  - %s is placed at bit %s; the retrieved "
						   "description places it at %s.",
						   FIELD("identifier"), FIELD("claimed"),
						   FIELD("stated")));
		else if (sp_streq(kind, NORMATIVE_CLAIMS_MISATTRIBUTED_FORCE))
			sp_strv_push(lines, sp_fmt("  - %s is credited with %s force; its role is "
						   "%s and supports %s. A modal verb inside a "
						   "provision does not change what the provision "
						   "is.",
						   FIELD("reference"), FIELD("claimed"),
						   sp_lower(FIELD("role")), FIELD("supported")));

#undef FIELD
	}

	if (evidence->units->len) {
		struct sp_set *sections = sp_set_new();
		struct sp_strv *sorted, *shown = sp_strv_new();

		for (i = 0; i < evidence->units->len; i++) {
			const struct evidence_unit *unit = static_cast<const struct evidence_unit*>(evidence->units->items[i]);

			if (!sp_empty(unit->section))
				sp_set_add(sections, unit->section);
		}

		sorted = sp_set_sorted(sections);

		for (i = 0; i < sorted->len && i < 12; i++)
			sp_strv_push(shown, sp_fmt("§%s", sorted->items[i]));

		if (sorted->len)
			sp_strv_push(lines,
				     sp_fmt("Clauses read this turn: %s.", sp_join(", ", shown)));
	}

	return sp_join("\n", lines);
}

/**
 * @brief Removes from an answer every statement that uses one of some names.
 *
 * @param answer  Answer text.
 * @param names   Normalised names.
 * @return The statements kept, with their separators, stripped.
 */

static char *without_statements_naming(const char *answer, const struct sp_set *names)
{
	struct sp_strv *parts = sp_re_split_p("((?<=[.!?])\\s+|\\n+)", 0, sp_or(answer, ""), 0);
	struct sp_buf *kept = sp_buf_new();
	size_t index;

	for (index = 0; index < parts->len; index += 2) {
		const char *statement = parts->items[index];
		const char *separator = index + 1 < parts->len ? parts->items[index + 1] : "";

		if (!sp_set_isdisjoint(normalised_identifiers(statement), names))
			continue;

		sp_buf_add(kept, statement);
		sp_buf_add(kept, sp_or(separator, ""));
	}

	return sp_strip(sp_buf_str(kept));
}

/**
 * @brief Gives the answer, the part the evidence supports, or a note on why it is withheld.
 *
 * A name nothing grounds condemns the statements that use it, not every claim
 * beside them. When names are the only problem, those statements are withheld
 * and the rest stands, provided the rest still cites a retrieved provision
 * and passes every check on its own. Anything else is withheld whole.
 *
 * @param answer     Answer text.
 * @param evidence   Evidence of the turn.
 * @param question   Question being answered; may be NULL.
 * @param permitted  Names the turn read out of a repository; may be NULL.
 * @param binding    Standard binding; may be NULL.
 * @param requested  Names the operator's request uses; may be NULL.
 * @param problems   Receives the findings, an empty list when there is none.
 * @param fired      Receives whether the answer was changed or withheld.
 * @return answer itself when it stands, else its replacement. NULL with a
 *         pending error on failure.
 */

const char *normative_claims_guard(const char *answer, const struct normative_evidence *evidence,
				   const char *question, const struct sp_set *permitted,
				   const sp_val *binding, const struct sp_strv *requested,
				   sp_val **problems, bool *fired)
{
	sp_val *found = normative_claims_findings(answer, evidence, question, permitted, binding,
						  requested);
	bool only_names = true;
	size_t i;

	*problems = spv_list();
	*fired = false;

	if (!found)
		return NULL;

	if (!spv_len(found))
		return answer;

	*problems = found;
	*fired = true;

	for (i = 0; i < spv_len(found); i++) {
		if (!sp_streq(spv_get_str(spv_at(found, (int64_t)i), "kind"),
			      NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER))
			only_names = false;
	}

	if (only_names) {
		struct sp_set *names = sp_set_new();
		struct sp_vec *cited;
		sp_val *again;
		char *rest;

		for (i = 0; i < spv_len(found); i++)
			sp_set_add(names, normative_claims_normalise(spv_to_str(
						  spv_get(spv_at(found, (int64_t)i), "identifier"))));

		rest = without_statements_naming(answer, names);

		if (*rest) {
			cited = normative_evidence_cited_units(evidence, rest);

			if (!cited)
				return NULL;

			if (cited->len) {
				again = normative_claims_findings(rest, evidence, question,
								  permitted, binding, requested);

				if (!again)
					return NULL;

				if (!spv_len(again)) {
					struct sp_strv *withheld = sp_strv_new();

					sp_strv_push(withheld,
						     "Withheld from this answer: the statements "
						     "naming what the retrieved normative evidence "
						     "does not support.");

					for (i = 0; i < spv_len(found); i++)
						sp_strv_push(withheld,
							     identifier_line(
								     spv_at(found, (int64_t)i)));

					return sp_fmt("%s\n\n%s", rest, sp_join("\n", withheld));
				}
			}
		}
	}

	return note(found, evidence);
}
