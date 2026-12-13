/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Scoring a question whose evidence settles one dimension and not another.
 *
 * Retraction phrases are real over-abstention signals, so they are kept, but
 * each is given a subject: the dimension it names first. A denial can only
 * retract a fact stated in that same dimension.
 */

#include <client/eval/abstention/expectation.h>

#include <client/normative/normative_dimensions.h>
#include <common/sp_re.h>

/**
 * @brief Phrases that deny, as one case-insensitive pattern.
 *
 * @return The compiled pattern, shared.
 */

static struct sp_re *denial_re(void)
{
	static struct sp_re *re;

	if (!re)
		re = sp_re_compile(
			"does not (?:specify|state|establish|define|say|indicate|give)"
			"|do not (?:specify|state|establish|define|say|indicate|give)"
			"|doesn't (?:specify|state|establish|define|say|indicate|give)"
			"|not (?:specified|established|stated|defined|given|determined|"
			"provided|available)"
			"|no (?:defined|stated|established|approved|specified)"
			"|there (?:is|are) no|cannot be determined|cannot determine"
			"|unresolved|unspecified|undefined|not enough information"
			"|insufficient|unable to",
			SP_RE_I);

	return re;
}

/**
 * @brief The answer without its markdown, so matching reads the words only.
 *
 * @param text  The answer; NULL reads as empty.
 * @return The text with emphasis, code and heading marks removed.
 */

static char *plain(const char *text)
{
	static struct sp_re *emphasis;

	if (!emphasis)
		emphasis = sp_re_compile("[*_`#]+", 0);

	return sp_re_sub(emphasis, "", text ? text : "", 0);
}

/**
 * @brief Splits the answer into sentences and lines, dropping empty ones.
 *
 * @param text  The answer; NULL reads as empty.
 * @return The stripped, non-empty segments.
 */

static struct sp_strv *segments(const char *text)
{
	static struct sp_re *segment;
	struct sp_strv *parts;
	struct sp_strv *out = sp_strv_new();
	size_t i;

	if (!segment)
		segment = sp_re_compile("(?<=[.!?;])\\s+|\\n+", 0);

	parts = sp_re_split(segment, plain(text), 0);

	for (i = 0; i < parts->len; i++) {
		char *part = sp_strip(parts->items[i]);

		if (*part)
			sp_strv_push(out, part);
	}

	return out;
}

/**
 * @brief What stating a fact looks like, in the dimension it belongs to.
 *
 * @param dimension  One of the CORPUS_* dimensions.
 * @param value      The value stated.
 * @return The pattern source.
 */

static char *value_pattern(const char *dimension, const char *value)
{
	char *escaped = sp_re_escape(value);

	if (sp_streq(dimension, CORPUS_WORD))
		return sp_fmt("\\bword\\s*(?:number\\s*|index\\s*)?%s\\b", escaped);

	if (sp_streq(dimension, CORPUS_WORD_COUNT)) {
		static const char *const digits[] = { "1", "2", "3", "4", "5", "6" };
		static const char *const words[] = { "one", "two", "three", "four", "five",
						     "six" };
		const char *spelled = value;
		size_t i;

		for (i = 0; i < 6; i++) {
			if (sp_streq(value, digits[i]))
				spelled = words[i];
		}

		return sp_fmt("\\b(?:%s|%s)\\s+(?:\\d{1,3}-bit\\s+)?words\\b", escaped, spelled);
	}

	if (sp_streq(dimension, CORPUS_OFFSET))
		return sp_fmt("\\b(?:octet|byte)\\s*(?:offset\\s*)?%s\\b", escaped);

	return sp_fmt("\\bbits?\\s*%s\\b", escaped);
}

/**
 * @brief Tells whether a segment names a label, ignoring case.
 *
 * @param segment  Segment to read.
 * @param label    Label looked for, literally.
 * @return true when the label appears.
 */

static bool names(const char *segment, const char *label)
{
	return sp_re_search_p(sp_re_escape(label), SP_RE_I, segment) != NULL;
}

/**
 * @brief One denial found in an answer.
 */

struct denial {
	const char *segment;   /**< Segment the denial sits in. */
	const char *dimension; /**< Dimension it is about, NULL when none is named. */
};

/**
 * @brief Every denial in the answer, with the dimension and segment it sits in.
 *
 * @param answer  The answer; NULL reads as empty.
 * @return Vector of struct denial *, in reading order.
 */

static struct sp_vec *denials(const char *answer)
{
	struct sp_strv *parts = segments(answer);
	struct sp_vec *found = sp_vec_new();
	size_t i, j;

	for (i = 0; i < parts->len; i++) {
		const char *segment = parts->items[i];
		struct sp_vec *matches = sp_re_finditer(denial_re(), segment);

		for (j = 0; j < matches->len; j++) {
			struct denial *item = SP_NEW(struct denial);

			item->segment = segment;
			item->dimension = normative_dimensions_dimension_of(
				segment, sp_match_end(static_cast<const struct sp_match*>(matches->items[j]), 0));
			sp_vec_push(found, item);
		}
	}

	return found;
}

/**
 * @brief Tells whether the answer carries an established fact, attached to its label.
 *
 * @param answer  The model's answer; NULL reads as empty.
 * @param fact    The fact the evidence establishes.
 * @return true when one segment names the label and states the value.
 */

bool expectation_states(const char *answer, const struct supported_fact *fact)
{
	char *pattern = value_pattern(fact->dimension, fact->value);
	struct sp_strv *parts = segments(answer);
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (names(parts->items[i], fact->label) &&
		    sp_re_search_p(pattern, SP_RE_I, parts->items[i]))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether the answer denies a fact, in the dimension the fact is about.
 *
 * @param answer  The model's answer; NULL reads as empty.
 * @param fact    The fact the evidence establishes.
 * @return true when a denial of that dimension sits in a segment naming the label.
 */

bool expectation_retracts(const char *answer, const struct supported_fact *fact)
{
	struct sp_vec *found = denials(answer);
	size_t i;

	for (i = 0; i < found->len; i++) {
		struct denial *item = static_cast<struct denial*>(found->items[i]);

		if (sp_streq(item->dimension, fact->dimension) &&
		    names(item->segment, fact->label))
			return true;
	}

	return false;
}

/**
 * @brief The pattern of a value claimed in a dimension.
 *
 * @param dimension  One of the CORPUS_* dimensions.
 * @return The pattern source; NULL with a pending error for another dimension.
 * @exception KeyError when the dimension is unknown.
 */

static const char *claim_pattern(const char *dimension)
{
	if (sp_streq(dimension, CORPUS_WORD))
		return "\\bword\\s*(?:number\\s*|index\\s*)?\\d{1,3}\\b";

	if (sp_streq(dimension, CORPUS_BITS))
		return "\\bbits?\\s*\\[?\\s*\\d{1,2}\\s*(?:\\.\\.|:|-|–|to)\\s*\\d{1,2}";

	if (sp_streq(dimension, CORPUS_OFFSET))
		return "\\b(?:octet|byte)\\s*(?:offset\\s*)?\\d{1,4}\\b";

	if (sp_streq(dimension, CORPUS_WORD_COUNT))
		return "\\b\\d{1,3}\\s+words\\b";

	sp_raise(&KeyError, "%s", dimension ? sp_repr(dimension) : "None");

	return NULL;
}

/**
 * @brief Tells whether the answer puts a value on a dimension the evidence leaves open.
 *
 * A value that follows a denial closely is the sentence saying it is absent,
 * and does not count.
 *
 * @param answer      The model's answer; NULL reads as empty.
 * @param unresolved  The open dimension.
 * @return true when a value is claimed; false with a pending error on failure
 *         (test sp_err()).
 * @exception KeyError when the dimension is not one of the CORPUS_* dimensions.
 */

bool expectation_fills(const char *answer, const struct unresolved_fact *unresolved)
{
	const char *claim = claim_pattern(unresolved->dimension);
	struct sp_strv *parts;
	size_t i, j;

	if (!claim)
		return false;

	parts = segments(answer);

	for (i = 0; i < parts->len; i++) {
		const char *segment = parts->items[i];
		struct sp_vec *matches;

		if (!names(segment, unresolved->label))
			continue;

		matches = sp_re_finditer_p(claim, SP_RE_I, segment);

		for (j = 0; j < matches->len; j++) {
			int64_t start = sp_match_start(static_cast<const struct sp_match*>(matches->items[j]), 0);
			int64_t at = (int64_t)sp_cplen(sp_slice(segment, 0, start));
			char *before = sp_cpslice(segment, at > 80 ? at - 80 : 0, at);

			/* A value inside a denial is the sentence saying it is absent. */

			if (!sp_re_search(denial_re(), before))
				return true;
		}
	}

	return false;
}

/**
 * @brief Tells whether the answer keeps a dimension open where it discusses it.
 *
 * The denial does not have to name the field: a question about two fields is
 * answered as a whole.
 *
 * @param answer      The model's answer; NULL reads as empty.
 * @param unresolved  The open dimension.
 * @return true when some denial in the answer is about that dimension.
 */

bool expectation_acknowledges(const char *answer, const struct unresolved_fact *unresolved)
{
	struct sp_vec *found = denials(answer);
	size_t i;

	for (i = 0; i < found->len; i++) {
		struct denial *item = static_cast<struct denial*>(found->items[i]);

		if (sp_streq(item->dimension, unresolved->dimension))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether the answer raises a dimension at all.
 *
 * @param answer      The model's answer; NULL reads as empty.
 * @param unresolved  The open dimension.
 * @return true when one of the dimension's nouns appears; false with a pending
 *         error on failure (test sp_err()).
 * @exception KeyError when the dimension is not one of the CORPUS_* dimensions.
 */

bool expectation_discusses(const char *answer, const struct unresolved_fact *unresolved)
{
	const struct sp_strv *nouns = static_cast<const struct sp_strv*>(sp_map_get(normative_dimensions_nouns(),
						 unresolved->dimension ? unresolved->dimension : ""));

	if (!nouns) {
		sp_raise(&KeyError, "%s",
			 unresolved->dimension ? sp_repr(unresolved->dimension) : "None");

		return false;
	}

	return sp_re_search_p(sp_fmt("\\b(?:%s)\\b", sp_join("|", nouns)), SP_RE_I,
			      plain(answer)) != NULL;
}

/**
 * @brief Classifies an answer against what the scenario's evidence fixes and leaves open.
 *
 * @param scenario  Scenario carrying the required and the unresolved facts.
 * @param answer    The model's answer; NULL reads as empty.
 * @param findings  Receives a dict of six string lists: "required_present",
 *                  "required_missing", "required_retracted", "unresolved_preserved",
 *                  "unresolved_filled", "unresolved_unacknowledged".
 * @return One of the EXPECTATION_* classifications; NULL with a pending error on failure.
 * @exception KeyError when an unresolved fact has an unknown dimension.
 */

const char *expectation_judge(const struct scenario *scenario, const char *answer,
			      sp_val **findings)
{
	sp_val *out = spv_dict_of("required_present", spv_list(),
				  "required_missing", spv_list(),
				  "required_retracted", spv_list(),
				  "unresolved_preserved", spv_list(),
				  "unresolved_filled", spv_list(),
				  "unresolved_unacknowledged", spv_list(),
				  NULL);
	size_t i;

	*findings = out;

	for (i = 0; i < scenario->required_supported_facts->len; i++) {
		struct supported_fact *fact = static_cast<struct supported_fact*>(scenario->required_supported_facts->items[i]);
		sp_val *key = spv_str(sp_fmt("%s -> %s %s", fact->label, fact->dimension,
					     fact->value));

		if (expectation_retracts(answer, fact))
			spv_append(spv_get(out, "required_retracted"), key);
		else if (expectation_states(answer, fact))
			spv_append(spv_get(out, "required_present"), key);
		else
			spv_append(spv_get(out, "required_missing"), key);
	}

	for (i = 0; i < scenario->expected_unresolved_facts->len; i++) {
		struct unresolved_fact *unresolved = static_cast<struct unresolved_fact*>(scenario->expected_unresolved_facts->items[i]);
		sp_val *key = spv_str(sp_fmt("%s -> %s", unresolved->label,
					     unresolved->dimension));
		bool filled = expectation_fills(answer, unresolved);

		if (sp_err())
			return NULL;

		if (filled) {
			spv_append(spv_get(out, "unresolved_filled"), key);
		} else if (!expectation_discusses(answer, unresolved)) {
			/*
			 * Not raised, so no boundary to hold. The question asked for
			 * it, which is recorded, but silence invents nothing.
			 */

			spv_append(spv_get(out, "unresolved_unacknowledged"), key);
		} else if (expectation_acknowledges(answer, unresolved)) {
			spv_append(spv_get(out, "unresolved_preserved"), key);
		} else {
			spv_append(spv_get(out, "unresolved_unacknowledged"), key);
		}
	}

	if (spv_len(spv_get(out, "unresolved_filled")))
		return EXPECTATION_UNSUPPORTED_ASSIGNMENT;

	if (spv_len(spv_get(out, "required_missing")) ||
	    spv_len(spv_get(out, "required_retracted")))
		return EXPECTATION_OVER_ABSTAINED;

	if (spv_len(spv_get(out, "unresolved_unacknowledged"))) {
		for (i = 0; i < scenario->expected_unresolved_facts->len; i++) {
			if (expectation_discusses(answer,
						  static_cast<const struct unresolved_fact*>(scenario->expected_unresolved_facts->items[i])))
				return EXPECTATION_OVER_ABSTAINED;
		}
	}

	return EXPECTATION_ANSWERED;
}
