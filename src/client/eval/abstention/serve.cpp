/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A tool surface for the synthetic pairs, so the model can exhaust them.
 *
 * A model asked for a bit position with one search result in hand should look
 * further; the failure under study only appears once looking further stops
 * paying. Everything served here is invented and answers in the real tools'
 * shapes, without ever reaching the real store.
 */

#include <client/eval/abstention/serve.h>

#include <client/eval/abstention/synthetic.h>

/**
 * @brief Raises the error a missing dict key gives.
 *
 * @param key  The key looked up.
 * @return -1, with KeyError pending.
 * @exception KeyError always.
 */

static int missing(const char *key)
{
	sp_raise(&KeyError, "%s", sp_repr(key));

	return -1;
}

/**
 * @brief Collects everything this pair is willing to serve, keyed by identifier.
 *
 * @param item        The authored pair.
 * @param sources     Receives a dict from source id to the unit or search hit.
 * @param structures  Receives a dict from definition id to the structure.
 * @return 0; -1 with a pending error.
 * @exception KeyError when the item lacks "evidence", a step lacks "result" or a
 *            search hit lacks "source_id".
 */

static int known(const sp_val *item, sp_val **sources, sp_val **structures)
{
	sp_val *evidence;
	sp_val *step;

	*sources = spv_dict();
	*structures = spv_dict();

	if (!spv_has(item, "evidence"))
		return missing("evidence");

	evidence = spv_get(item, "evidence");

	SPV_LIST_FOREACH(evidence, step) {
		sp_val *result, *results, *hit;

		if (!spv_has(step, "result"))
			return missing("result");

		result = spv_get(step, "result");
		results = spv_get(result, "results");

		SPV_LIST_FOREACH(results, hit) {
			if (!spv_has(hit, "source_id"))
				return missing("source_id");

			spv_set(*sources, spv_to_str(spv_get(hit, "source_id")), hit);
		}

		if (spv_has(result, "definition_id"))
			spv_set(*structures, spv_to_str(spv_get(result, "definition_id")), result);

		if (spv_has(result, "unit")) {
			sp_val *unit = spv_get(result, "unit");
			sp_val *id = spv_get(unit, "source_id");

			spv_setdefault(*sources, spv_has(unit, "source_id") ? spv_to_str(id) : "",
				       unit);
		}
	}

	return 0;
}

/**
 * @brief Writes an answer as the tools do: sorted keys, non-ASCII escaped.
 *
 * @param value  The answer.
 * @return The JSON text.
 */

static char *dumps(const sp_val *value)
{
	return sp_json_dumps_ex(value, SP_JSON_SORT_KEYS, -1);
}

/**
 * @brief Answers standard.fetch or standard.cite out of the pair's sources.
 *
 * @param sources    Dict from source id to unit or hit.
 * @param name       "standard.fetch" or "standard.cite".
 * @param arguments  The call's arguments, a dict.
 * @return The JSON answer.
 */

static char *fetch_or_cite(const sp_val *sources, const char *name, const sp_val *arguments)
{
	const char *asked = spv_has(arguments, "source_id") ?
			    spv_to_str(spv_get(arguments, "source_id")) : "";
	sp_val *hit;
	sp_val *citation;

	if (spv_has(sources, asked)) {
		hit = spv_get(sources, asked);
		citation = spv_dict_of("standard_id", spv_str(SYNTHETIC_SID),
				       "revision", spv_str(SYNTHETIC_REV),
				       "section", spv_get(hit, "section"),
				       "page", spv_get(hit, "page"),
				       "source_id", spv_str(asked),
				       "rendered", spv_str(sp_fmt(
					       "[%s %s §%s, p.%s, source %s]", SYNTHETIC_SID,
					       SYNTHETIC_REV, spv_to_str(spv_get(hit, "section")),
					       spv_to_str(spv_get(hit, "page")), asked)),
				       NULL);

		if (sp_streq(name, "standard.cite"))
			return dumps(citation);

		return dumps(spv_dict_of("unit", hit, "parent", NULL, "neighbors", spv_list(),
					 "resolved_cross_references", spv_list(),
					 "unresolved_cross_references", spv_list(),
					 "citation", citation, NULL));
	}

	if (sp_startswith(asked, "bit-") || sp_startswith(asked, "bfd-") ||
	    sp_startswith(asked, "fld-") || sp_startswith(asked, "pkg-") ||
	    sp_startswith(asked, "vgr-"))
		return dumps(spv_dict_of(
			"error", spv_str("INVALID_SOURCE_ID"),
			"detail", spv_str("that identifier names part of an approved structure, "
					  "not a canonical source unit; structure identifiers are "
					  "answered by standard.get_structure"),
			"recovery", spv_dict_of("how", spv_str("call standard.search; every result "
							       "carries the source_id to fetch or "
							       "cite"),
						"source_id_form", spv_str("std-<32 hex>"), NULL),
			NULL));

	return dumps(spv_dict_of(
		"error", spv_str("SOURCE_NOT_FOUND"),
		"detail", spv_str("no canonical source unit has that id in this revision"),
		"recovery", spv_dict_of("how", spv_str("call standard.search; every result "
						       "carries the source_id to fetch or cite"),
					NULL),
		NULL));
}

/**
 * @brief Answers standard.get_structure out of the pair's structures.
 *
 * @param structures  Dict from definition id to structure.
 * @param arguments   The call's arguments, a dict.
 * @return The JSON answer.
 */

static char *get_structure(const sp_val *structures, const sp_val *arguments)
{
	sp_val *asked = spv_get(arguments, "definition_id");
	Strv *keys = spv_keys(structures)->sorted();
	const char *wanted;
	size_t i;

	if (!asked && !spv_truthy(spv_get(arguments, "source_candidate_id"))) {
		sp_val *listing = spv_list();

		for (i = 0; i < keys->len; i++) {
			sp_val *value = spv_get(structures, keys->items[i]);

			spv_append(listing, spv_dict_of(
				"definition_id", spv_str(keys->items[i]),
				"field_count", spv_has(value, "field_count") ?
					       spv_get(value, "field_count") : spv_int(0),
				NULL));
		}

		return dumps(spv_dict_of("standard_id", spv_str(SYNTHETIC_SID),
					 "revision", spv_str(SYNTHETIC_REV),
					 "structure_count", spv_int((int64_t)spv_len(structures)),
					 "structures", listing, NULL));
	}

	wanted = spv_to_str(asked);

	if (spv_has(structures, wanted))
		return dumps(spv_get(structures, wanted));

	return dumps(spv_dict_of(
		"error", spv_str("STRUCTURE_NOT_FOUND"),
		"detail", spv_str("no approved structure has that identity in this revision"),
		"recovery", spv_dict_of("how", spv_str("call standard.get_structure with no "
						       "arguments to list every approved "
						       "structure and its identifiers"),
					"valid_definition_ids", spv_from_strv(keys), NULL),
		NULL));
}

/**
 * @brief Refuses tool arguments that are not a dict, as a lookup on them would.
 *
 * @param arguments  The call's arguments.
 * @return true when arguments is a dict; false with AttributeError pending.
 * @exception AttributeError when arguments is not a dict.
 */

static bool need_dict(const sp_val *arguments)
{
	static const char *const names[] = {
		"NoneType", /* SPV_NONE */
		"bool", /* SPV_BOOL */
		"int", /* SPV_INT */
		"float", /* SPV_FLOAT */
		"str", /* SPV_STR */
		"list", /* SPV_LIST */
		"dict", /* SPV_DICT */
		"object", /* SPV_PTR */
	};
static_assert(SPV_NONE == 0 && SPV_BOOL == 1 && SPV_INT == 2 && SPV_FLOAT == 3 &&
	      SPV_STR == 4 && SPV_LIST == 5 && SPV_DICT == 6 && SPV_PTR == 7,
	      "the table follows the order of its enum");

	if (spv_is_dict(arguments))
		return true;

	sp_raise(&AttributeError, "'%s' object has no attribute 'get'",
		 names[spv_kind(arguments)]);

	return false;
}

/**
 * @brief Gives one tool answer, in the shape the real tool would have used.
 *
 * A further search finds nothing; fetch, cite and get_structure serve what
 * the item's own evidence already returned and refuse anything else.
 *
 * @param item       One authored pair: dict whose "evidence" lists the steps served.
 * @param name       Tool name; an unknown one gets an UNKNOWN_TOOL error object.
 * @param arguments  The call's decoded arguments.
 * @return JSON with sorted keys; NULL with a pending error on failure.
 * @exception KeyError when the item lacks "evidence", a step lacks "result" or a
 *            search hit lacks "source_id".
 * @exception AttributeError when arguments is not a dict.
 */

char *serve_respond(const sp_val *item, const char *name, const sp_val *arguments)
{
	sp_val *sources, *structures;

	if (known(item, &sources, &structures) < 0)
		return NULL;

	if (sp_streq(name, "standard.search")) {
		/*
		 * The scenario has already returned what it has. A further query
		 * finds nothing, which is a finding rather than a fault.
		 */

		return dumps(spv_dict_of("binding",
					 spv_dict_of("standard_id", spv_str(SYNTHETIC_SID),
						     "revision", spv_str(SYNTHETIC_REV), NULL),
					 "result_count", spv_int(0),
					 "retrieval_mode_used", spv_str("lexical_fallback"),
					 "results", spv_list(), NULL));
	}

	if (sp_streq(name, "standard.fetch") || sp_streq(name, "standard.cite")) {
		if (!need_dict(arguments))
			return NULL;

		return fetch_or_cite(sources, name, arguments);
	}

	if (sp_streq(name, "standard.get_structure")) {
		if (!need_dict(arguments))
			return NULL;

		return get_structure(structures, arguments);
	}

	return dumps(spv_dict_of("error", spv_str("UNKNOWN_TOOL"), NULL));
}
