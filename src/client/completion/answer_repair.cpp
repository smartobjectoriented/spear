/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * One constrained attempt to say correctly what the guards refused.
 *
 * Withholding is safe and it is not the goal. A turn that retrieved the right
 * provision, quoted it accurately, and then opened with the opposite
 * conclusion has everything needed for a correct answer. So when the guards
 * reject an answer for a reason the evidence itself can settle, the model is
 * asked once more, and the same guards run again on what comes back.
 */

#include <client/completion/answer_repair.h>

#include <pthread.h>

#include <client/normative/normative_claims.h>
#include <client/normative/provision_identity.h>
#include <common/sp_re.h>

/*
 * How a turn says it is not answering. Matched against the opening of a
 * draft, not the whole of it: an answer may well observe that some other
 * question is unsettled further down.
 */

#define DECLINES                                                                     \
	"\\b(?:do(?:es)?\\s+not\\s+(?:settle|establish|specify|determine|answer|"     \
	"support|provide|state)|cannot\\s+be\\s+(?:determined|established|"           \
	"answered)|can(?:not|'t)\\s+(?:be\\s+)?(?:determined|established)|"           \
	"is\\s+not\\s+(?:established|specified|determined|settled)|"                  \
	"insufficient\\s+(?:evidence|information)|no\\s+provision\\s+(?:in\\s+the\\s+" \
	"(?:provided|retrieved)\\s+evidence\\s+)?(?:specifies|establishes|states))\\b"

/*
 * How much of a draft counts as its opening. Two sentences: a rewrite may
 * lead with a caveat before it declines, but reaching further would read an
 * answer's closing note about some other unsettled question as a refusal of
 * the one asked.
 */

#define OPENING_SENTENCES 2

/*
 * How a sentence reads when it was cut off: a plain word, a comma or an
 * opening bracket as the last thing on its last line of prose.
 */

#define CUT_OFF "(?<![\\w.-])[^\\W\\d_]+$|[,(\\[{]$"

/* Lines that end without punctuation by nature. */

#define UNPUNCTUATED "^\\s*(?:[-*+\xE2\x80\xA2]|\\d+[.)]|#|\\||```|>)"

static pthread_once_t sets_once = PTHREAD_ONCE_INIT;
static Set *repairable;
static Set *not_repairable;
static Set *conclusion_bearing;
static Set *presentation_only;

static Strv *unit_lines(const NormativeEvidence *evidence, size_t limit);
static Strv *grounded_lines(const NormativeEvidence *evidence,
				      const sp_val *problems);
static Strv *preservation_lines(const sp_val *problems);

/**
 * @brief Builds the four sets of finding kinds, once.
 */

static void sets_init(void)
{
	/*
	 * A provision credited with the wrong force is a wording problem, and
	 * so is a position reported wrong: the evidence in hand already states
	 * the right one.
	 */

	repairable = Set::of(NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION,
			       NORMATIVE_CLAIMS_STRENGTHENED_MODALITY,
			       NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER,
			       NORMATIVE_CLAIMS_AMBIGUOUS_CITATION,
			       NORMATIVE_CLAIMS_MISATTRIBUTED_FORCE,
			       NORMATIVE_CLAIMS_MISPOSITIONED_FIELD, NULL);
	not_repairable = Set::of(NORMATIVE_CLAIMS_UNSUPPORTED_CARDINALITY, NULL);
	conclusion_bearing = Set::of(NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION,
				       NORMATIVE_CLAIMS_STRENGTHENED_MODALITY,
				       NORMATIVE_CLAIMS_MISATTRIBUTED_FORCE, NULL);
	presentation_only = Set::of(NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER,
				      NORMATIVE_CLAIMS_AMBIGUOUS_CITATION,
				      NORMATIVE_CLAIMS_MISPOSITIONED_FIELD, NULL);
}

/**
 * @brief Findings a rewrite can honestly fix.
 *
 * The evidence is already in hand and the defect is in what was said about it.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_repairable(void)
{
	pthread_once(&sets_once, sets_init);

	return repairable;
}

/**
 * @brief Findings a rewrite cannot fix: a bound nothing states is not a wording problem.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_not_repairable(void)
{
	pthread_once(&sets_once, sets_init);

	return not_repairable;
}

/**
 * @brief Findings that bear on what was concluded.
 *
 * A repair may legitimately change the conclusion to settle one of these.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_conclusion_bearing(void)
{
	pthread_once(&sets_once, sets_init);

	return conclusion_bearing;
}

/**
 * @brief Findings about the wording around a conclusion that still stands.
 *
 * @return The finding kinds; never NULL.
 */

const Set *answer_repair_presentation_only(void)
{
	pthread_once(&sets_once, sets_init);

	return presentation_only;
}

/**
 * @brief Reads the kind of one finding.
 *
 * @param problem  The finding, a dict.
 * @param kind     Receives the kind; NULL when it is not a string.
 * @return 0, or -1 with a pending error.
 * @exception KeyError when the finding has no "kind".
 */

static int kind_of(const sp_val *problem, const char **kind)
{
	if (!spv_has(problem, "kind"))
		return SP_RAISE_INT(&KeyError, "'kind'");

	*kind = spv_as_str(spv_get(problem, "kind"));

	return 0;
}

/**
 * @brief Reads one field of a finding as text.
 *
 * @param problem  The finding, a dict.
 * @param key      The field.
 * @return The field's text form; NULL with a pending error.
 * @exception KeyError when the finding has no such field.
 */

static char *field(const sp_val *problem, const char *key)
{
	if (!spv_has(problem, key))
		return static_cast<char*>(sp_raise(&KeyError, "%s", sp_repr(key)));

	return spv_to_str(spv_get(problem, key));
}

/**
 * @brief Tells whether a draft asserts something, or declines to.
 *
 * Only the opening of the draft is read: an answer may well observe further
 * down that some other question is unsettled.
 *
 * @param text  The draft; NULL reads as "".
 * @return false for an empty draft or one whose opening declines.
 */

bool answer_repair_answers(const char *text)
{
	char *body = sp_strip(text);
	Strv *sentences;
	char *opening;

	if (sp_empty(body))
		return false;

	sentences = Re::split_p("(?<=[.!?])\\s+", 0, body, 0);
	opening = sp_join(" ", Strv::slice(sentences, 0, OPENING_SENTENCES));

	return !Re::search_p(DECLINES, SP_RE_I, opening);
}

/**
 * @brief Reduces an identifier to the form two spellings of one name share.
 *
 * @param token  The identifier.
 * @return The token in lower case, without hyphens, underscores or blanks.
 */

static char *normalise(const char *token)
{
	return sp_lower(Re::sub_p("[-_\\s]", 0, "", token, 0));
}

/**
 * @brief Finds a flagged identifier the rewrite names again, however spelled.
 *
 * Comparison is on the normalised form: a rewrite that merely re-hyphenates a
 * name has not corrected anything.
 *
 * @param repaired  The rewritten answer; NULL reads as "".
 * @param problems  The findings, a list of dicts with a "kind".
 * @return The identifier as the rewrite spells it; NULL when none is repeated
 *         or none was flagged. NULL with a pending error on failure.
 * @exception KeyError when a finding has no "kind".
 */

const char *answer_repair_repeats_flagged_identifier(const char *repaired, const sp_val *problems)
{
	Set *flagged = Set::create();
	Strv *tokens;
	const sp_val *problem;
	const char *kind;
	size_t i;

	SPV_LIST_FOREACH(problems, problem) {
		if (kind_of(problem, &kind) < 0)
			return NULL;

		if (sp_streq(kind, NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER) &&
		    spv_truthy(spv_get(problem, "identifier")))
			Set::add(flagged, normalise(spv_to_str(spv_get(problem, "identifier"))));
	}

	if (!Set::len(flagged))
		return NULL;

	tokens = normative_claims_identifier_findall(repaired);

	for (i = 0; tokens && i < tokens->len; i++) {
		if (Set::has(flagged, normalise(tokens->items[i])))
			return tokens->items[i];
	}

	return NULL;
}

/**
 * @brief Tells whether the draft stops in the middle of a sentence.
 *
 * @param text  The draft; NULL reads as "".
 * @return true when its last line of prose ends on a plain word, a comma or
 *         an opening bracket.
 */

bool answer_repair_interrupted(const char *text)
{
	Strv *all = sp_splitlines(text, false);
	const char *last = NULL;
	size_t i;

	for (i = 0; i < all->len; i++) {
		if (!sp_empty(sp_strip(all->items[i])))
			last = all->items[i];
	}

	if (!last || Re::match_p(UNPUNCTUATED, 0, last))
		return false;

	return Re::search_p(CUT_OFF, 0, sp_rstrip(last)) != NULL;
}

/**
 * @brief Says what the repair did, as a fact about the two drafts.
 *
 * A repair that turns an answering draft into a non-answer has not fixed the
 * findings; it has removed everything they could attach to.
 *
 * @param original  The answer the guards rejected.
 * @param repaired  The rewrite; NULL or "" when there is none.
 * @param problems  The findings, a list of dicts with a "kind".
 * @return One of the ANSWER_REPAIR_REPAIR_ constants; NULL with a pending
 *         error on failure.
 * @exception KeyError when a finding has no "kind".
 */

const char *answer_repair_outcome(const char *original, const char *repaired,
				  const sp_val *problems)
{
	if (sp_empty(repaired) || answer_repair_interrupted(repaired))
		return ANSWER_REPAIR_REPAIR_FAILED;

	if (answer_repair_repeats_flagged_identifier(repaired, problems))
		return ANSWER_REPAIR_REPAIR_UNGROUNDED;

	SP_PROPAGATE(NULL);

	if (answer_repair_answers(repaired))
		return ANSWER_REPAIR_REPAIR_ANSWERED;

	return answer_repair_answers(original) ? ANSWER_REPAIR_REPAIR_WITHHELD
					       : ANSWER_REPAIR_REPAIR_FAILED;
}

/**
 * @brief Tells whether the findings are all of the kinds a set holds.
 *
 * @param problems  The findings, a list of dicts.
 * @param allowed   The kinds accepted.
 * @return true when there is at least one finding and every kind is accepted;
 *         false with a pending error on failure.
 * @exception KeyError when a finding has no "kind".
 */

static bool kinds_within(const sp_val *problems, const Set *allowed)
{
	const sp_val *problem;
	const char *kind;
	bool any = false, within = true;

	SPV_LIST_FOREACH(problems, problem) {
		if (kind_of(problem, &kind) < 0)
			return false;

		any = true;

		if (!kind || !Set::has(allowed, kind))
			within = false;
	}

	return any && within;
}

/**
 * @brief Tells whether every finding is one a rewrite can settle.
 *
 * @param problems  The findings, a list of dicts with a "kind"; NULL or empty
 *                  is not repairable.
 * @return true when all kinds are repairable; false with a pending error on
 *         failure, to be told apart with sp_err().
 * @exception KeyError when a finding has no "kind".
 */

bool answer_repair_is_repairable(const sp_val *problems)
{
	if (!spv_truthy(problems))
		return false;

	return kinds_within(problems, answer_repair_repairable());
}

/**
 * @brief One provision record with the text its key sorts by.
 */

struct keyed_record {
	const ProvisionRecord *record;
	const char *key;
};

/**
 * @brief Orders two keyed records by the printed form of their key.
 *
 * @param a    A struct keyed_record.
 * @param b    Another one.
 * @param ctx  Unused.
 * @return Negative, zero or positive, in code point order.
 */

static int keyed_record_cmp(const void *a, const void *b, void *ctx)
{
	const struct keyed_record *left = static_cast<const struct keyed_record*>(a), *right = static_cast<const struct keyed_record*>(b);

	return strcmp(left->key, right->key);
}

/**
 * @brief Lists the proven provisions the answer may rest on.
 *
 * Falls back on the retrieved units when the document declares no provision.
 *
 * @param evidence  What the normative tools returned this turn.
 * @return Two-line entries, sorted by key.
 */

static Strv *provision_lines(const NormativeEvidence *evidence)
{
	Strv *lines = Strv::create();
	Vec *sorted = Vec::create();
	const ProvisionRecord *record;
	struct keyed_record *keyed;
	bool reused;
	char *cited;
	size_t i;

	for (i = 0; i < evidence->provisions->instances->len; i++) {
		keyed = SP_NEW(struct keyed_record);
		keyed->record = static_cast<const ProvisionRecord*>(evidence->provisions->instances->entries[i].value);
		keyed->key = ProvisionIdentityKey::str(keyed->record->key);
		sorted->push(keyed);
	}

	sorted->sort(keyed_record_cmp, NULL);

	for (i = 0; i < sorted->len; i++) {
		record = SP_VEC_AT(struct keyed_record, sorted, i)->record;

		if (sp_streq(record->key->kind, "ScopePreamble") ||
		    sp_streq(record->key->kind, "TableRow"))
			continue;

		/* A candidate may not ground an answer. */

		if (!sp_streq(record->declaration_status, "DECLARATION"))
			continue;

		/*
		 * The printed label, disambiguated only where the document
		 * reuses it, so the model cites what a reader can find.
		 */

		reused = evidence->provisions->instances_for(record->key)->len > 1;
		cited = record->rendered_citation(reused);
		lines->push(sp_fmt("  [%s]  modality: %s\n      %s", cited, record->modality,
					   sp_cpslice(record->text, 0, 400)));
	}

	return lines->len ? lines : unit_lines(evidence, 40);
}

/**
 * @brief Lists the retrieved units themselves.
 *
 * For a document that declares no provisions: a register description is
 * evidence too, and an empty list would tell the model that the fields it
 * quoted came from nowhere.
 *
 * @param evidence  What the normative tools returned this turn.
 * @param limit     Most units listed.
 * @return Two-line entries, one per source, in retrieval order.
 */

static Strv *unit_lines(const NormativeEvidence *evidence, size_t limit)
{
	Strv *lines = Strv::create();
	Set *seen = Set::create();
	const EvidenceUnit *unit;
	char *text;
	size_t i;

	for (i = 0; evidence->units && i < evidence->units->len; i++) {
		unit = SP_VEC_AT(EvidenceUnit, evidence->units, i);

		if (Set::has(seen, sp_or(unit->source_id, "")) || lines->len >= limit)
			continue;

		Set::add(seen, sp_or(unit->source_id, ""));
		text = sp_join(" ", sp_split(unit->text, NULL));
		lines->push(sp_fmt("  [\xC2\xA7%s, source %s]\n      %s",
					   sp_or(unit->section, "?"), sp_or(unit->source_id, ""),
					   sp_cpslice(text, 0, 400)));
	}

	return lines;
}

/**
 * @brief Words each finding as the model is told it.
 *
 * @param problems  The findings, a list of dicts.
 * @return One line per finding of a known kind; NULL with a pending error.
 * @exception KeyError when a finding lacks a field its kind requires.
 */

static Strv *finding_lines(const sp_val *problems)
{
	Strv *lines = Strv::create();
	char *first, *second, *third, *fourth;
	const sp_val *problem, *value;
	const char *kind;

	SPV_LIST_FOREACH(problems, problem) {
		if (kind_of(problem, &kind) < 0)
			return NULL;

		if (sp_streq(kind, NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER)) {
			first = field(problem, "identifier");

			if (!first)
				return NULL;

			lines->push(sp_fmt(
				"  - `%s` is named in your answer and "
				"appears in no evidence below. Do not use it again, and do "
				"not substitute a variant spelling, an expansion or a "
				"synonym for it. If it was not needed to answer the "
				"question, leave it out and keep the rest of the answer as "
				"it was. If the answer cannot be made without it, say that "
				"the evidence does not support the point rather than naming "
				"it anyway.", first));
		} else if (sp_streq(kind, NORMATIVE_CLAIMS_STRENGTHENED_MODALITY)) {
			first = field(problem, "claimed");
			second = first ? field(problem, "supported") : NULL;

			if (!second)
				return NULL;

			lines->push(sp_fmt(
				"  - Your conclusion states a %s; the "
				"provision you cite establishes a %s. "
				"Say what the provision says.", first, second));
		} else if (sp_streq(kind, NORMATIVE_CLAIMS_INCOHERENT_CONCLUSION)) {
			lines->push(
				     "  - Your opening sentence contradicts the provision the "
				     "answer relies on. The opening is the answer.");
		} else if (sp_streq(kind, NORMATIVE_CLAIMS_AMBIGUOUS_CITATION)) {
			first = field(problem, "reference");

			if (!first)
				return NULL;

			if (!spv_has(problem, "candidates"))
				return static_cast<Strv*>(sp_raise(&KeyError, "'candidates'"));

			value = spv_get(problem, "candidates");

			if (!spv_is_list(value))
				return static_cast<Strv*>(sp_raise(&TypeError, "can only join an iterable"));

			lines->push(sp_fmt(
				"  - `%s` names several provisions "
				"(%s). Name the kind.", first, sp_join(", ", spv_to_strv(value))));
		} else if (sp_streq(kind, NORMATIVE_CLAIMS_MISATTRIBUTED_FORCE)) {
			first = field(problem, "reference");
			second = first ? field(problem, "claimed") : NULL;
			third = second ? field(problem, "role") : NULL;

			if (!third)
				return NULL;

			if (!spv_is_str(spv_get(problem, "role")))
				return static_cast<Strv*>(sp_raise(&AttributeError, "object has no attribute 'lower'"));

			fourth = field(problem, "supported");

			if (!fourth)
				return NULL;

			lines->push(sp_fmt(
				"  - You credited %s with "
				"%s force; its role is "
				"%s and it supports "
				"%s. If another provision above "
				"imposes the obligation, attribute it to that one.",
				first, second, sp_lower(third), fourth));
		} else if (sp_streq(kind, NORMATIVE_CLAIMS_MISPOSITIONED_FIELD)) {
			first = field(problem, "identifier");
			second = first ? field(problem, "claimed") : NULL;
			third = second ? field(problem, "stated") : NULL;

			if (!third)
				return NULL;

			lines->push(sp_fmt(
				"  - You placed %s at bit "
				"%s; the description above places "
				"it at %s. Copy the position from "
				"the description.", first, second, third));
		}
	}

	return lines;
}

/**
 * @brief Builds what the model is shown. It contains no answer, only constraints.
 *
 * @param question  The question asked.
 * @param rejected  The rejected answer; NULL reads as "".
 * @param evidence  What the normative tools returned this turn.
 * @param problems  The findings, a list of dicts.
 * @return The prompt; NULL with a pending error on failure.
 * @exception KeyError when a finding lacks a field its kind requires.
 */

char *answer_repair_prompt(const char *question, const char *rejected,
			   const NormativeEvidence *evidence, const sp_val *problems)
{
	Strv *lines = Strv::create();
	Strv *part;

	lines->push("Your previous answer was rejected by deterministic validation.");
	lines->push("");
	lines->push(sp_fmt("QUESTION: %s", question ? question : "None"));
	lines->push("");
	lines->push("YOUR REJECTED ANSWER:");
	lines->push(sp_fmt("  %s", sp_strip(rejected)));
	lines->push("");
	lines->push("WHY IT WAS REJECTED:");

	part = finding_lines(problems);

	if (!part)
		return NULL;

	lines->extend(part);
	lines->push("");
	lines->push("THE ONLY EVIDENCE YOU MAY USE -- no other source exists for this turn,");
	lines->push("and you cannot retrieve more:");

	part = provision_lines(evidence);

	if (!part)
		return NULL;

	lines->extend(part);

	part = grounded_lines(evidence, problems);

	if (!part)
		return NULL;

	lines->extend(part);
	lines->push("");
	lines->push("");
	lines->push("Correct ONLY the problems listed above. Everything else in your");
	lines->push("answer that the provisions support must survive unchanged.");

	part = preservation_lines(problems);

	if (!part)
		return NULL;

	lines->extend(part);
	lines->push("Open with the conclusion those provisions support, at their own");
	lines->push("modality -- a permission is not a requirement and a recommendation");
	lines->push("is not a rule -- and cite each provision by kind and number.");
	lines->push("Do not strengthen a provision's force. Do not introduce evidence");
	lines->push("that is not above; you cannot retrieve more.");
	lines->push("");
	lines->push("Do NOT replace a supported answer with 'cannot be determined', 'the");
	lines->push("provisions do not settle the question', 'insufficient evidence' or");
	lines->push("anything equivalent in order to avoid the problems listed. Where the");
	lines->push("provisions above directly establish what was asked, state it.");
	lines->push("Say the question is unsettled only if, after the corrections above,");
	lines->push("the provisions genuinely do not answer it.");

	return sp_join("\n", lines);
}

/**
 * @brief Lists the identifiers the evidence contains, when grounding was the problem.
 *
 * Shown as a bound, not a menu: the failure this addresses is an answer
 * reaching for a name it half-remembered, and the fix is to say which names
 * exist, not to invite more of them.
 *
 * @param evidence  What the normative tools returned this turn.
 * @param problems  The findings, a list of dicts.
 * @return The lines, none when no identifier was flagged; NULL with a pending
 *         error.
 * @exception KeyError when a finding has no "kind".
 */

static Strv *grounded_lines(const NormativeEvidence *evidence,
				      const sp_val *problems)
{
	const sp_val *problem;
	Strv *forms;
	bool flagged = false;
	const char *kind;

	SPV_LIST_FOREACH(problems, problem) {
		if (kind_of(problem, &kind) < 0)
			return NULL;

		if (sp_streq(kind, NORMATIVE_CLAIMS_UNGROUNDED_IDENTIFIER)) {
			flagged = true;
			break;
		}
	}

	if (!flagged)
		return Strv::create();

	forms = evidence->identifier_forms();

	if (!forms)
		return NULL;

	if (!forms->len)
		return Strv::of("", "The evidence above names no field identifiers. Do not "
				      "introduce any.", NULL);

	return Strv::of("", "The ONLY identifiers the evidence above contains, spelled as "
			      "it spells them:",
			  sp_cat("  ", sp_join(", ", Strv::slice(forms, 0, 40)), NULL),
			  "Use no others, and add none of these merely to be more explicit.", NULL);
}

/**
 * @brief Says outright when the conclusion itself was not what was wrong.
 *
 * @param problems  The findings, a list of dicts.
 * @return The lines; NULL with a pending error.
 * @exception KeyError when a finding has no "kind".
 */

static Strv *preservation_lines(const sp_val *problems)
{
	bool presentation = kinds_within(problems, answer_repair_presentation_only());

	SP_PROPAGATE(NULL);

	if (presentation)
		return Strv::of("Your conclusion was not rejected -- only the wording noted",
				  "above was. Keep the conclusion and fix that wording.", "", NULL);

	return Strv::of("", NULL);
}

/**
 * @brief Makes one repair attempt.
 *
 * A failure while building the prompt or asking yields no repair rather than
 * an error; only an interrupt is left pending.
 *
 * @param question  The question asked.
 * @param rejected  The rejected answer.
 * @param evidence  What the normative tools returned this turn.
 * @param problems  The findings, a list of dicts with a "kind".
 * @param ask       Takes the prompt and returns the model's text.
 * @param ctx       Context of ask.
 * @return The stripped rewrite; NULL when the findings are not repairable,
 *         the question failed or the model said nothing. Test sp_err() to
 *         tell a pending error from no repair.
 * @exception KeyError when a finding has no "kind".
 */

char *answer_repair_attempt(const char *question, const char *rejected,
			    const NormativeEvidence *evidence, const sp_val *problems,
			    answer_repair_ask_fn ask, void *ctx)
{
	const char *repaired = NULL;
	char *text, *stripped;

	if (!answer_repair_is_repairable(problems))
		return NULL;

	text = answer_repair_prompt(question, rejected, evidence, problems);

	if (text)
		repaired = ask(ctx, text);

	if (sp_err()) {
		if (sp_err_is(&Exception))
			sp_err_clear();

		return NULL;
	}

	stripped = sp_strip(repaired);

	return sp_empty(stripped) ? NULL : stripped;
}
