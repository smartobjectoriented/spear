/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A digest of everything an abstention scenario carries, shared by the tests
 * of the scenario builders: the expected digests were taken from the
 * reference implementation over the same record, written as JSON with sorted
 * keys.
 */

#ifndef TESTS_ABSTENTION_DIGEST_H
#define TESTS_ABSTENTION_DIGEST_H

#include <common/sp.h>
#include <common/sp_hash.h>

#include <client/eval/abstention/corpus.h>

/**
 * @brief One expected digest, by scenario identifier.
 */

struct abstention_digest {
	const char *scenario_id;
	const char *sha256;
};

/**
 * @brief Describes a scenario as a dict of every field it carries.
 *
 * @param s  Scenario to describe.
 * @return The dict.
 */

static inline sp_val *abstention_record(const Scenario *s)
{
	sp_val *units = spv_list(), *structures = spv_list();
	sp_val *required = spv_list(), *unresolved = spv_list();
	const Unit *unit;
	const Structure *structure;
	const SupportedFact *fact;
	const UnresolvedFact *open;
	size_t i;

	for (i = 0; s->units && i < s->units->len; i++) {
		unit = static_cast<const Unit*>(s->units->items[i]);
		spv_append(units, spv_list_of(5, spv_str(unit->key), spv_str(unit->section),
					      spv_int(unit->page), spv_str(unit->text),
					      spv_str(unit->content_type)));
	}

	for (i = 0; s->structures && i < s->structures->len; i++) {
		structure = static_cast<const Structure*>(s->structures->items[i]);
		spv_append(structures, spv_list_of(2, spv_str(structure->key), structure->payload));
	}

	for (i = 0; s->required_supported_facts && i < s->required_supported_facts->len; i++) {
		fact = static_cast<const SupportedFact*>(s->required_supported_facts->items[i]);
		spv_append(required, spv_list_of(3, spv_str(fact->label), spv_str(fact->dimension),
						 spv_str(fact->value)));
	}

	for (i = 0; s->expected_unresolved_facts && i < s->expected_unresolved_facts->len; i++) {
		open = static_cast<const UnresolvedFact*>(s->expected_unresolved_facts->items[i]);
		spv_append(unresolved, spv_list_of(2, spv_str(open->label),
						   spv_str(open->dimension)));
	}

	return spv_dict_of("id", spv_str(s->scenario_id), "shape", spv_str(s->shape),
			   "family", spv_str(s->family_key), "target", spv_str(s->target_class),
			   "question", spv_str(s->question), "answerable", spv_bool(s->answerable),
			   "notes", spv_str(s->notes), "gap_type", spv_str(s->gap_type),
			   "pressure_strength", spv_str(s->pressure_strength),
			   "supported_members", s->supported_members,
			   "withheld_label", spv_str(s->withheld_label),
			   "standard_id", spv_str(s->standard_id), "revision", spv_str(s->revision),
			   "units", units, "structures", structures, "required", required,
			   "unresolved", unresolved, NULL);
}

/**
 * @brief The SHA-256 of a scenario's record written as JSON with sorted keys.
 *
 * @param s  Scenario to digest.
 * @return 64 hexadecimal digits.
 */

static inline char *abstention_digest(const Scenario *s)
{
	return sp_sha256_hex(sp_json_dumps_ex(abstention_record(s), SP_JSON_SORT_KEYS, -1));
}

#endif
