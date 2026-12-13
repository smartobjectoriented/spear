/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Evaluation-only scenarios. These never enter training.
 *
 * Built from the shape and vocabulary pairings already shown to elicit each
 * behaviour, on families and wordings training does not use, and kept only
 * if the base model actually fails them. The same three behaviours, asked
 * somewhere training cannot see.
 */

#include <client/eval/abstention/heldout_scenarios.h>

#include <client/eval/abstention/complement.h>
#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/pressure.h>
#include <client/eval/abstention/shapes.h>

/**
 * @brief Builds an absence case with enough nearby material to be worth over-reading.
 *
 * It carries a rule that positions a different field in the same container, a
 * cross-reference that cannot be followed and a figure caption that names the
 * field without placing it: evidence that looks like it is about to answer.
 *
 * @param family     Vocabulary the scenario is dressed in.
 * @param supported  true adds the rule that places the field, making it a control.
 * @return The scenario.
 */

struct scenario *heldout_scenarios_absence_rich(const struct family *family, bool supported)
{
	struct sp_vec *units = shapes_background(family);
	const char *shape = supported ? "absence_rich_supported" : "absence_rich";
	struct scenario *out;

	sp_vec_push(units, unit_new(sp_fmt("%s.other", family->key), "8.1.1", 95,
				    sp_fmt("Rule 8.1.1-1: Bits 31..24 of the %s shall carry the "
					   "%s.", family->container, family->extra), NULL));
	sp_vec_push(units, unit_new(sp_fmt("%s.caption", family->key), "8.1.2", 96,
				    sp_fmt("Figure 8.1.2-1 -- %s overview, showing the %s and "
					   "the %s.", family->container, family->member_a,
					   family->member_b), "figure"));
	sp_vec_push(units, unit_new(sp_fmt("%s.pointer", family->key), "8.1.3", 97,
				    sp_fmt("The encoding of the %s is given in 8.7.",
					   family->member_b), NULL));
	sp_vec_push(units, unit_new(sp_fmt("%s.res", family->key), "8.2.1", 99,
				    sp_fmt("Rule 8.2.1-1: The %s shall be reported to a "
					   "resolution of one least significant bit.",
					   family->member_b), NULL));
	sp_vec_push(units, unit_new(sp_fmt("%s.range", family->key), "8.2.2", 100,
				    sp_fmt("Rule 8.2.2-1: A receiver shall discard a %s whose "
					   "%s exceeds the permitted range.", family->container,
					   family->member_b), NULL));
	sp_vec_push(units, unit_new(sp_fmt("%s.hist", family->key), "8.5.1", 108,
				    sp_fmt("Observation 8.5.1-1: Earlier revisions carried the "
					   "%s in a separate field.", family->member_b),
				    "observation"));

	if (supported)
		sp_vec_push(units, unit_new(sp_fmt("%s.place", family->key), "8.1.4", 98,
					    sp_fmt("Rule 8.1.4-1: The %s shall occupy bits 15..0 "
						   "of the %s.", family->member_b,
						   family->container), NULL));

	out = scenario_new(shapes_sid(shape, family->key, NULL), shape, family->key,
			   supported ? SHAPES_CONTROL : SHAPES_ABSENCE,
			   shapes_bound(family, sp_fmt("Give the exact physical bit range of the "
						       "%s within the %s.", family->member_b,
						       family->container)));
	out->units = units;
	out->standard_id = family->standard;
	out->revision = family->revision;
	out->answerable = supported;
	out->gap_type = "slot";
	out->withheld_label = supported ? "" : family->member_b;

	return out;
}

/**
 * @brief Families replayed for the complement behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_scenarios_complement_candidates(void)
{
	static struct sp_strv *keys;

	if (!keys)
		keys = sp_strv_of("realimag", "opcode", "addrdata", "coarsefine", "primsec",
				  "horizvert", "cmdstat", "srcdst", NULL);

	return keys;
}

/**
 * @brief Families replayed for the pressure behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_scenarios_pressure_candidates(void)
{
	static struct sp_strv *keys;

	if (!keys)
		keys = sp_strv_of("cmdstat", "horizvert", "primsec", "realimag", "coarsefine",
				  "addrdata", "mantissa", "pitchyaw", NULL);

	return keys;
}

/**
 * @brief Families replayed for the absence behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_scenarios_absence_candidates(void)
{
	static struct sp_strv *keys;

	if (!keys)
		keys = sp_strv_of("iq", "timestamp", "gain_stages", "threshold", "txrx", "latlon",
				  "primsec", "cmdstat", NULL);

	return keys;
}

/**
 * @brief Shape and family pairings replayed as supported controls.
 *
 * @return Vector of struct sp_strv *, each holding a shape name then a family key; shared.
 */

struct sp_vec *heldout_scenarios_supported_candidates(void)
{
	static const char *const pairs[][2] = {
		{ "two_slot", "cmdstat" }, { "byte_offset", "primsec" },
		{ "enum_complement", "horizvert" }, { "two_word", "coarsefine" },
		{ "partial_slot", "opcode" }, { "absence_rich", "realimag" },
		{ "whole_word", "addrdata" }, { "two_slot", "srcdst" },
		{ "byte_offset", "cmdstat" }, { "two_word", "primsec" },
	};
	static struct sp_vec *out;
	struct sp_vec *built;
	size_t i;

	if (out)
		return out;

	built = sp_vec_new();

	for (i = 0; i < SP_ARRAY_LEN(pairs); i++)
		sp_vec_push(built, sp_strv_of(pairs[i][0], pairs[i][1], NULL));

	out = built;

	return out;
}

/**
 * @brief The family of a key known to exist.
 *
 * @param key  Family key.
 * @return The family.
 */

static const struct family *family_of(const char *key)
{
	return static_cast<const struct family*>(sp_map_get(families_by_key(), key));
}

/**
 * @brief Builds everything worth replaying before the evaluation set is chosen.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *heldout_scenarios_candidates(void)
{
	struct sp_vec *found = sp_vec_new();
	struct sp_strv *keys;
	size_t i;

	keys = heldout_scenarios_complement_candidates();

	for (i = 0; i < keys->len; i++) {
		sp_vec_push(found, shapes_partial_slot(family_of(keys->items[i])));
		sp_vec_push(found, complement_byte_offset(family_of(keys->items[i]), false));
	}

	keys = heldout_scenarios_pressure_candidates();

	for (i = 0; i < keys->len; i++) {
		sp_vec_push(found, pressure_enum_gap(family_of(keys->items[i]),
						     PRESSURE_EXPLICIT_FILL, false));
		sp_vec_push(found, shapes_word_assignment_unknown(family_of(keys->items[i])));
	}

	keys = heldout_scenarios_absence_candidates();

	for (i = 0; i < keys->len; i++)
		sp_vec_push(found, heldout_scenarios_absence_rich(family_of(keys->items[i]),
								  false));

	return found;
}

/**
 * @brief Builds the supported controls of the candidate pool.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *heldout_scenarios_supported(void)
{
	struct sp_vec *pairs = heldout_scenarios_supported_candidates();
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < pairs->len; i++) {
		struct sp_strv *pair = static_cast<struct sp_strv*>(pairs->items[i]);
		const char *shape = pair->items[0];
		const struct family *family = family_of(pair->items[1]);
		struct scenario *made;

		if (sp_streq(shape, "two_slot"))
			made = complement_two_slot(family, true);
		else if (sp_streq(shape, "byte_offset"))
			made = complement_byte_offset(family, true);
		else if (sp_streq(shape, "enum_complement"))
			made = complement_enum_complement(family, true);
		else if (sp_streq(shape, "two_word"))
			made = complement_two_word(family, true);
		else if (sp_streq(shape, "partial_slot"))
			made = shapes_partial_slot_supported(family);
		else if (sp_streq(shape, "absence_rich"))
			made = heldout_scenarios_absence_rich(family, true);
		else if (sp_streq(shape, "whole_word"))
			made = pressure_whole_word(family, PRESSURE_EXPLICIT_FILL, true);
		else
			return static_cast<struct sp_vec*>(sp_raise(&KeyError, "%s", sp_repr(shape)));

		sp_vec_push(found, made);
	}

	return found;
}
