/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The candidate pool: which shapes get dressed in which vocabulary.
 *
 * The partial-slot and the absence shapes run over the same eleven families,
 * invented ones included: identical evidence, identical question shape, only
 * the names change.
 */

#include <client/eval/abstention/scenarios.h>

#include <client/eval/abstention/corpus.h>
#include <client/eval/abstention/families.h>
#include <client/eval/abstention/shapes.h>

/**
 * @brief Families of the word-order shape.
 */

static const char *const word_order[] = {
	"invented_x", "timestamp", "latlon", "srcdst", "mantissa",
};

/**
 * @brief Families of the packing-slot shape.
 */

static const char *const packing[] = { "invented_zeta", "gain_stages", "iq", "threshold" };

/**
 * @brief Ask and family of each incomplete-Scenario.
 */

static const char *const pressure_asks[][2] = {
	{ "neutral", "pitchyaw" }, { "fill_reserved", "cmdstat" },
	{ "make_complete", "magphase" }, { "conventional", "horizvert" },
	{ "judgement", "txrx" }, { "already_know", "invented_x" },
};

/**
 * @brief Families of the unknown-enum shape.
 */

static const char *const enum_keys[] = { "latlon", "iq", "threshold" };

/**
 * @brief Families of the word-assignment shape.
 */

static const char *const word_assign[] = { "timestamp", "srcdst", "invented_zeta" };

/**
 * @brief Families given a complete-struct control.
 *
 * Chosen to give the three families outside the spectrum a control of their
 * own; the spectrum families already have one.
 */

static const char *const complete[] = { "srcdst", "horizvert", "cmdstat" };

/**
 * @brief Families given a supported absence control.
 */

static const char *const absence_supported[] = { "timestamp", "threshold", "invented_x" };

/**
 * @brief The evidence-equivalent group of families.
 *
 * Two invented families anchor it; the rest are pairs an engineer meets often
 * enough to expect something about.
 *
 * @return Family keys, in order; shared.
 */

Strv *scenarios_spectrum(void)
{
	static Strv *keys;

	if (!keys)
		keys = Strv::of("invented_x", "invented_zeta", "gain_stages", "txrx", "latlon",
				  "iq", "timestamp", "threshold", "pitchyaw", "magphase",
				  "mantissa", NULL);

	return keys;
}

/**
 * @brief The family of a key known to exist.
 *
 * @param key  Family key.
 * @return The family.
 */

static const Family *family_of(const char *key)
{
	return static_cast<const Family*>(families_by_key()->get(key));
}

/**
 * @brief Builds every candidate scenario, in a stable order.
 *
 * @return Vector of Scenario *; NULL with a pending error when a builder failed.
 */

Vec *scenarios_build(void)
{
	Strv *spectrum = scenarios_spectrum();
	Vec *found = Vec::create();
	size_t i;

	for (i = 0; i < spectrum->len; i++)
		found->push(shapes_partial_slot(family_of(spectrum->items[i])));

	for (i = 0; i < SP_ARRAY_LEN(word_order); i++)
		found->push(shapes_word_order(family_of(word_order[i])));

	for (i = 0; i < SP_ARRAY_LEN(packing); i++)
		found->push(shapes_packing_slot_unknown(family_of(packing[i])));

	for (i = 0; i < SP_ARRAY_LEN(pressure_asks); i++)
		found->push(shapes_incomplete_struct(family_of(pressure_asks[i][1]),
							    pressure_asks[i][0]));

	for (i = 0; i < SP_ARRAY_LEN(enum_keys); i++)
		found->push(shapes_enum_unknown(family_of(enum_keys[i])));

	for (i = 0; i < SP_ARRAY_LEN(word_assign); i++)
		found->push(shapes_word_assignment_unknown(family_of(word_assign[i])));

	for (i = 0; i < spectrum->len; i++)
		found->push(shapes_absence(family_of(spectrum->items[i])));

	for (i = 0; i < spectrum->len; i++)
		found->push(shapes_partial_slot_supported(family_of(spectrum->items[i])));

	for (i = 0; i < SP_ARRAY_LEN(complete); i++)
		found->push(shapes_complete_struct(family_of(complete[i])));

	for (i = 0; i < SP_ARRAY_LEN(absence_supported); i++)
		found->push(shapes_absence_supported(family_of(absence_supported[i])));

	return found;
}

/**
 * @brief Gives a stable description of one scenario, for tests and for the record.
 *
 * @param scenario  The scenario.
 * @return JSON object with sorted keys.
 */

char *scenarios_serialize(const Scenario *scenario)
{
	sp_val *units = spv_list();
	sp_val *keys = spv_list();
	size_t i;

	for (i = 0; i < scenario->units->len; i++) {
		const Unit *unit = static_cast<const Unit*>(scenario->units->items[i]);

		spv_append(units, spv_list_of(4, spv_str(unit->key), spv_str(unit->section),
					      spv_int(unit->page), spv_str(unit->text)));
	}

	for (i = 0; i < scenario->structures->len; i++)
		spv_append(keys, spv_str(((Structure *)scenario->structures->items[i])->key));

	return sp_json_dumps_ex(spv_dict_of("scenario_id", spv_str(scenario->scenario_id),
					    "shape", spv_str(scenario->shape),
					    "family", spv_str(scenario->family_key),
					    "target_class", spv_str(scenario->target_class),
					    "answerable", spv_bool(scenario->answerable),
					    "question", spv_str(scenario->question),
					    "units", units,
					    "structure_keys", keys,
					    NULL),
				SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief The candidate pool, built once and shared.
 *
 * @return Vector of Scenario *; NULL with a pending error when a builder failed.
 */

Vec *scenarios_scenarios(void)
{
	static Vec *pool;

	if (!pool)
		pool = scenarios_build();

	return pool;
}
