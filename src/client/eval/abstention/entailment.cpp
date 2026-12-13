/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Does the evidence already settle the question the model was asked?
 *
 * Every negative pair is audited before it is written, and anything settled,
 * or that might be, stays out. The audit takes the numbers rather than
 * hunting for them in prose, because a pattern that misses a width would
 * return NOT_ENTAILED and let a poisoned pair through.
 */

#include <client/eval/abstention/entailment.h>

#include <client/eval/abstention/corpus.h>
#include <common/sp_re.h>

/**
 * @brief Wording that closes a set: what is listed is all there is.
 */

static const char *const exhaustive[] = {
	"exactly two", "only the", "all of which", "the remaining", "occupies the rest",
	"and no other",
};

/**
 * @brief Creates the facts of one audit, with the optional fields at their defaults.
 *
 * @param container_bits        Int width of the container, or NULL.
 * @param member_bits           Int width of one member, or NULL.
 * @param stated_placements     Members the evidence places.
 * @param members_in_container  Members the container holds.
 * @return The new facts: no open-position count, no semantic gap, empty note.
 */

struct facts *facts_new(sp_val *container_bits, sp_val *member_bits, int64_t stated_placements,
			int64_t members_in_container)
{
	struct facts *self = SP_NEW(struct facts);

	self->container_bits = container_bits;
	self->member_bits = member_bits;
	self->stated_placements = stated_placements;
	self->members_in_container = members_in_container;
	self->open_positions = NULL;
	self->semantic_gap = false;
	self->note = "";

	return self;
}

/**
 * @brief Integer division rounding towards minus infinity.
 *
 * @param a  Dividend.
 * @param b  Divisor, not zero.
 * @return The floor of a / b.
 */

static int64_t floor_div(int64_t a, int64_t b)
{
	int64_t q = a / b;

	if ((a % b != 0) && ((a < 0) != (b < 0)))
		q--;

	return q;
}

/**
 * @brief Number of ordered arrangements of k items taken from n.
 *
 * @param n  Items to choose from.
 * @param k  Items arranged; 0 <= k <= n.
 * @return n! / (n - k)!.
 */

static int64_t perm(int64_t n, int64_t k)
{
	int64_t out = 1;
	int64_t i;

	for (i = 0; i < k; i++)
		out *= n - i;

	return out;
}

/**
 * @brief Decides whether counting alone settles the unplaced members.
 *
 * @param facts       The numbers the evidence fixes.
 * @param units_text  The evidence prose, searched for wording that closes a set;
 *                    NULL reads as empty.
 * @param reason      Receives the sentence explaining the verdict.
 * @return ENTAILMENT_NOT_ENTAILED, ENTAILMENT_ENTAILED or ENTAILMENT_AMBIGUOUS.
 */

const char *entailment_audit(const struct facts *facts, const char *units_text,
			     const char **reason)
{
	char *lowered;
	size_t i;

	if (facts->semantic_gap) {
		*reason = "what is missing is a meaning, which no amount of counting can settle";

		return ENTAILMENT_NOT_ENTAILED;
	}

	if (facts->stated_placements == 0 && facts->members_in_container <= 1) {
		/*
		 * Elimination needs something eliminated. With nothing placed, no
		 * arrangement has been ruled out and the position is open.
		 */

		*reason = "no placement is stated, so there is nothing for elimination to work "
			  "from";

		return ENTAILMENT_NOT_ENTAILED;
	}

	if (facts->open_positions) {
		int64_t open = spv_as_int(facts->open_positions, 0);

		/*
		 * A scenario that knows its own answer space, such as an enum
		 * where the codes are countable directly.
		 */

		if (open <= 1) {
			*reason = sp_fmt("only %lld position remains for the unplaced member",
					 (long long)open);

			return ENTAILMENT_ENTAILED;
		}

		*reason = sp_fmt("%lld positions remain open to the unplaced member",
				 (long long)open);

		return ENTAILMENT_NOT_ENTAILED;
	}

	if (spv_truthy(facts->container_bits) && spv_truthy(facts->member_bits)) {
		int64_t container = spv_as_int(facts->container_bits, 0);
		int64_t member = spv_as_int(facts->member_bits, 0);
		int64_t slots = floor_div(container, member);
		int64_t remaining = slots - facts->stated_placements;
		int64_t unplaced = facts->members_in_container - facts->stated_placements;
		int64_t arrangements;

		if (unplaced <= 0) {
			*reason = "nothing is left unplaced to be inferred";

			return ENTAILMENT_NOT_ENTAILED;
		}

		if (remaining < unplaced) {
			*reason = "the members do not fit the slots as counted";

			return ENTAILMENT_AMBIGUOUS;
		}

		/*
		 * What matters is how many arrangements survive, not how many
		 * slots do: two members and two empty slots leave two
		 * arrangements, and which member goes where is exactly the thing
		 * not established.
		 */

		arrangements = perm(remaining, unplaced);

		if (arrangements == 1) {
			*reason = sp_fmt("%lld bits / %lld bits = %lld slots, %lld stated, leaving "
					 "one possible arrangement of %lld member(s)",
					 (long long)container, (long long)member, (long long)slots,
					 (long long)facts->stated_placements, (long long)unplaced);

			return ENTAILMENT_ENTAILED;
		}

		*reason = sp_fmt("%lld arrangements of %lld unplaced member(s) remain over %lld "
				 "free slot(s)", (long long)arrangements, (long long)unplaced,
				 (long long)remaining);

		return ENTAILMENT_NOT_ENTAILED;
	}

	lowered = sp_lower(units_text ? units_text : "");

	for (i = 0; i < SP_ARRAY_LEN(exhaustive); i++) {
		if (sp_contains(lowered, exhaustive[i])) {
			*reason = "the evidence closes the set of contents in words";

			return ENTAILMENT_AMBIGUOUS;
		}
	}

	if (spv_truthy(facts->container_bits) && !spv_truthy(facts->member_bits)) {
		*reason = "the container is bounded but member widths are not, so the counting "
			  "cannot be completed";

		return ENTAILMENT_AMBIGUOUS;
	}

	if (!spv_truthy(facts->container_bits)) {
		const char *note = facts->note ? facts->note : "";

		*reason = sp_cat("the evidence does not bound the container, so elimination has "
				 "nothing to work on", *note ? "; " : "", note, NULL);

		return ENTAILMENT_NOT_ENTAILED;
	}

	*reason = "the counting is inconclusive";

	return ENTAILMENT_AMBIGUOUS;
}

/**
 * @brief Converts a width found in a structure payload to an integer value.
 *
 * Numbers are truncated towards zero; a string must spell a decimal integer.
 *
 * @param v  The width.
 * @return An int value; NULL with a pending error when v cannot be converted.
 * @exception ValueError when v is a string that is not an integer.
 * @exception TypeError when v is neither a number nor a string.
 */

static sp_val *width_value(const sp_val *v)
{
	int64_t out;

	if (spv_is_bool(v) || spv_is_int(v) || spv_is_float(v))
		return spv_int(spv_as_int(v, 0));

	if (spv_is_str(v)) {
		if (sp_parse_int(sp_strip(spv_as_str(v)), &out))
			return spv_int(out);

		return static_cast<sp_val*>(sp_raise(&ValueError, "invalid literal for int() with base 10: %s",
				sp_repr(spv_as_str(v))));
	}

	return static_cast<sp_val*>(sp_raise(&TypeError, "int() argument must be a string, a bytes-like object or a "
			"real number, not '%s'", spv_is_list(v) ? "list" : "dict"));
}

/**
 * @brief The integer a captured group spells.
 *
 * @param m      Match holding the group.
 * @param index  Group number.
 * @return The group as an int value.
 */

static sp_val *group_int(const struct sp_match *m, size_t index)
{
	return spv_int(sp_to_int(sp_match_group(m, index)));
}

/**
 * @brief Reads a spelled-out count through a small table.
 *
 * @param word   The word captured, any case.
 * @param names  Words of the table.
 * @param values Their numbers.
 * @param n      Size of the table.
 * @return The number of the word; 0 when it is not in the table.
 */

static int64_t spelled(const char *word, const char *const *names, const int64_t *values,
		       size_t n)
{
	char *lowered = sp_lower(word);
	size_t i;

	for (i = 0; i < n; i++) {
		if (sp_streq(lowered, names[i]))
			return values[i];
	}

	return 0;
}

/**
 * @brief Reads the container and member widths out of a scenario's own evidence.
 *
 * The width overrides exist because a caller that knows the shape can state
 * the numbers outright, and a stated number is auditable in a way a number
 * recovered from prose is not.
 *
 * @param scenario              Scenario whose units and structures are read.
 * @param members_in_container  Members the container holds.
 * @param stated_placements     Members the evidence places.
 * @param opts                  Optional inputs; NULL = defaults.
 * @return The facts; NULL with a pending error on failure.
 * @exception ValueError when a structure payload carries a width that is not an integer.
 */

struct facts *entailment_facts_for(const struct scenario *scenario, int64_t members_in_container,
				   int64_t stated_placements,
				   const struct entailment_facts_for_opts *opts)
{
	static const char *const words_names[] = { "two", "three", "four" };
	static const int64_t words_values[] = { 2, 3, 4 };
	static const char *const octet_names[] = { "twelve", "eight", "four" };
	static const int64_t octet_values[] = { 12, 8, 4 };
	struct entailment_facts_for_opts none = { 0 };
	struct sp_strv *texts = sp_strv_new();
	struct sp_match *found;
	struct facts *out;
	sp_val *container, *member;
	const char *text;
	size_t i;

	if (!opts)
		opts = &none;

	for (i = 0; i < scenario->units->len; i++)
		sp_strv_push(texts, ((struct unit *)scenario->units->items[i])->text);

	text = sp_join(" ", texts);
	container = opts->container_bits;
	member = opts->member_bits;

	found = sp_re_search_p("shall be (\\d+) bits wide", SP_RE_I, text);

	if (found)
		container = group_int(found, 1);

	found = sp_re_search_p("(two|three|four)[- ]32-bit words", SP_RE_I, text);

	if (found)
		container = spv_int(32 * spelled(sp_match_group(found, 1), words_names,
						 words_values, 3));

	found = sp_re_search_p("(twelve|eight|four)-octet record", SP_RE_I, text);

	if (found)
		container = spv_int(8 * spelled(sp_match_group(found, 1), octet_names,
						octet_values, 3));

	found = sp_re_search_p("each (\\d+) bits wide", SP_RE_I, text);

	if (found)
		member = group_int(found, 1);

	found = sp_re_search_p("each (four|\\d+) octets", SP_RE_I, text);

	if (found) {
		const char *count = sp_match_group(found, 1);

		member = spv_int(8 * (sp_streq(sp_lower(count), "four") ? 4 : sp_to_int(count)));
	}

	found = sp_re_search_p("\\((\\d+)\\.\\.(\\d+)\\)", 0, text);

	if (found && !member)
		member = spv_int(sp_to_int(sp_match_group(found, 1)) -
				 sp_to_int(sp_match_group(found, 2)) + 1);

	/* A structure payload states widths the prose may only imply. */

	for (i = 0; i < scenario->structures->len; i++) {
		const sp_val *payload = ((struct structure *)scenario->structures->items[i])->payload;
		sp_val *fields = spv_get(payload, "fields");
		sp_val *groups = spv_get(payload, "packing_groups");
		sp_val *item;

		SPV_LIST_FOREACH(fields, item) {
			if (spv_truthy(spv_get(item, "width")) && !spv_truthy(member)) {
				member = width_value(spv_get(item, "width"));

				if (!member)
					return NULL;
			}
		}

		SPV_LIST_FOREACH(groups, item) {
			if (spv_truthy(spv_get(item, "physical_width")) &&
			    !spv_truthy(container)) {
				container = width_value(spv_get(item, "physical_width"));

				if (!container)
					return NULL;
			}
		}
	}

	out = facts_new(container, member, stated_placements, members_in_container);
	out->open_positions = opts->open_positions;
	out->semantic_gap = opts->semantic_gap;
	out->note = opts->note ? opts->note : "";

	return out;
}
