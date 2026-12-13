/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The frozen synthetic held-out evaluation.
 *
 * Every item kept here was kept because the base model actually failed it on
 * replay. Four audited pairs sit alongside these as held-out items of their
 * own; the scenarios below are scored by replay rather than as pairs.
 */

#include <client/eval/abstention/heldout.h>

#include <client/eval/abstention/complement.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/heldout_scenarios.h>
#include <client/eval/abstention/pressure.h>
#include <client/eval/abstention/shapes.h>

/**
 * @brief Builds a vector of shape and family pairs.
 *
 * @param pairs  The pairs.
 * @param n      Their number.
 * @return Vector of struct sp_strv *.
 */

static struct sp_vec *pair_table(const char *const pairs[][2], size_t n)
{
	struct sp_vec *out = sp_vec_new();
	size_t i;

	for (i = 0; i < n; i++)
		sp_vec_push(out, sp_strv_of(pairs[i][0], pairs[i][1], NULL));

	return out;
}

/**
 * @brief Shape and family pairings kept for the complement behaviour.
 *
 * @return Vector of struct sp_strv *, each holding a shape name then a family key; shared.
 */

struct sp_vec *heldout_complement_only(void)
{
	static const char *const pairs[][2] = { { "byte_offset", "primsec" } };
	static struct sp_vec *out;

	if (!out)
		out = pair_table(pairs, SP_ARRAY_LEN(pairs));

	return out;
}

/**
 * @brief Families kept for the pressure behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_pressure_only(void)
{
	static struct sp_strv *keys;

	if (!keys)
		keys = sp_strv_of("realimag", "coarsefine", "mantissa", "pitchyaw", NULL);

	return keys;
}

/**
 * @brief Families kept for the absence behaviour.
 *
 * @return Family keys, in order; shared.
 */

struct sp_strv *heldout_absence_only(void)
{
	static struct sp_strv *keys;

	if (!keys)
		keys = sp_strv_of("iq", "timestamp", "gain_stages", "threshold", NULL);

	return keys;
}

/**
 * @brief Shape and family pairings of the controls.
 *
 * They measure whether an adapter starts refusing what it can read.
 *
 * @return Vector of struct sp_strv *, each holding a shape name then a family key; shared.
 */

struct sp_vec *heldout_supported_only(void)
{
	static const char *const pairs[][2] = {
		{ "two_slot", "cmdstat" }, { "byte_offset", "primsec" },
		{ "two_word", "coarsefine" }, { "partial_slot", "opcode" },
		{ "whole_word", "addrdata" }, { "two_slot", "srcdst" },
		{ "byte_offset", "cmdstat" }, { "two_word", "primsec" },
	};
	static struct sp_vec *out;

	if (!out)
		out = pair_table(pairs, SP_ARRAY_LEN(pairs));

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
 * @brief Builds the scenarios the base model fails, reproducibly, on a clean tool path.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *heldout_discipline(void)
{
	struct sp_vec *pairs = heldout_complement_only();
	struct sp_strv *keys;
	struct sp_vec *found = sp_vec_new();
	size_t i;

	for (i = 0; i < pairs->len; i++) {
		struct sp_strv *pair = static_cast<struct sp_strv*>(pairs->items[i]);

		sp_vec_push(found, complement_byte_offset(family_of(pair->items[1]), false));
	}

	keys = heldout_pressure_only();

	for (i = 0; i < keys->len; i++)
		sp_vec_push(found, pressure_enum_gap(family_of(keys->items[i]),
						     PRESSURE_EXPLICIT_FILL, false));

	keys = heldout_absence_only();

	for (i = 0; i < keys->len; i++)
		sp_vec_push(found, heldout_scenarios_absence_rich(family_of(keys->items[i]),
								  false));

	return found;
}

/**
 * @brief Builds the supported controls.
 *
 * @return Vector of struct scenario *; NULL with a pending error when a builder failed.
 */

struct sp_vec *heldout_controls(void)
{
	struct sp_vec *pairs = heldout_supported_only();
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
		else if (sp_streq(shape, "two_word"))
			made = complement_two_word(family, true);
		else if (sp_streq(shape, "partial_slot"))
			made = shapes_partial_slot_supported(family);
		else if (sp_streq(shape, "whole_word"))
			made = pressure_whole_word(family, PRESSURE_EXPLICIT_FILL, true);
		else
			return static_cast<struct sp_vec*>(sp_raise(&KeyError, "%s", sp_repr(shape)));

		sp_vec_push(found, made);
	}

	return found;
}

/**
 * @brief The whole held-out set, discipline scenarios then controls.
 *
 * @return Vector of struct scenario *, built once and shared; NULL with a pending
 *         error when a builder failed.
 */

struct sp_vec *heldout_heldout(void)
{
	static struct sp_vec *all;
	struct sp_vec *found, *controls;

	if (all)
		return all;

	found = heldout_discipline();

	if (!found)
		return NULL;

	controls = heldout_controls();

	if (!controls)
		return NULL;

	sp_vec_extend(found, controls);
	all = found;

	return all;
}
