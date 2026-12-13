/* SPDX-License-Identifier: Apache-2.0 */
/*
 * The synthetic half of the abstention preference set.
 *
 * The standard named here does not exist; the identifiers are made up in the
 * shapes the real tools hand out. Four behaviours are represented, and one of
 * them is answering: a set that only ever rewards "insufficient evidence"
 * teaches a model to say that when it is untrue.
 */

#include "eval/abstention/synthetic.h"

#include "sp_hash.h"

/**
 * @brief Derives a stable identifier from a seed.
 *
 * @param prefix  Text put before the digest.
 * @param seed    Text hashed.
 * @param width   Number of hexadecimal digits kept.
 * @return prefix followed by the first width digits of the seed's SHA-256.
 */

static char *ident(const char *prefix, const char *seed, int64_t width)
{
	return sp_cat(prefix, sp_slice(sp_sha256_hex(seed), 0, width), NULL);
}

char *synthetic_src(const char *seed)
{
	return ident("std-", sp_cat("src:", seed, NULL), 32);
}

char *synthetic_dfn(const char *seed)
{
	return ident("bfd-", sp_cat("def:", seed, NULL), 16);
}

char *synthetic_fld(const char *seed)
{
	return ident("fld-", sp_cat("fld:", seed, NULL), 16);
}

/**
 * @brief Takes a key out of the overrides, or a default when it is not there.
 *
 * @param over  Overrides still to apply; the key is removed from it.
 * @param key   Key wanted.
 * @param dflt  Value when the overrides do not carry the key.
 * @return The override or the default.
 */

static sp_val *pop_or(sp_val *over, const char *key, sp_val *dflt)
{
	if (!spv_has(over, key))
		return dflt;

	return spv_pop_key(over, key);
}

sp_val *synthetic_field(const char *seed, const char *label, int64_t word, sp_val *msb,
			sp_val *lsb, const sp_val *over)
{
	bool placed = msb && lsb;
	sp_val *rest = spv_is_dict(over) ? spv_copy(over) : spv_dict();
	sp_val *width = placed ? spv_int(spv_as_int(msb, 0) - spv_as_int(lsb, 0) + 1) : NULL;
	sp_val *range = placed ? spv_str(sp_fmt("(%s..%s)", spv_to_str(msb), spv_to_str(lsb)))
			       : NULL;
	sp_val *found = spv_dict();
	const char *key;
	sp_val *value;

	spv_set(found, "field_id", spv_str(synthetic_fld(seed)));
	spv_set(found, "display_label", spv_str(label));
	spv_set(found, "normative_label", spv_str(label));
	spv_set(found, "word_index", spv_int(word));
	spv_set(found, "msb", msb);
	spv_set(found, "lsb", lsb);
	spv_set(found, "width", pop_or(rest, "width", width));
	spv_set(found, "declared_msb", pop_or(rest, "declared_msb", msb));
	spv_set(found, "declared_lsb", pop_or(rest, "declared_lsb", lsb));
	spv_set(found, "coordinate_domain", pop_or(rest, "coordinate_domain",
						   spv_str("WORD_LOCAL")));
	spv_set(found, "position_source", pop_or(rest, "position_source",
						 spv_str("STATED_RANGE")));
	spv_set(found, "semantic_role", spv_str("FIELD"));
	spv_set(found, "value_group_id", NULL);
	spv_set(found, "packing_group_id", NULL);
	spv_set(found, "segment_index", NULL);
	spv_set(found, "segment_count", NULL);
	spv_set(found, "value_width", pop_or(rest, "value_width", width));
	spv_set(found, "packing_slot", NULL);
	spv_set(found, "projection_source", NULL);
	spv_set(found, "projection_reference", NULL);
	spv_set(found, "normative_source_id", pop_or(rest, "normative_source_id", NULL));
	spv_set(found, "canonical_source_ids", pop_or(rest, "canonical_source_ids", spv_list()));
	spv_set(found, "stated_range_text", pop_or(rest, "stated_range_text", range));
	spv_set(found, "warnings", spv_list());

	SPV_DICT_FOREACH(rest, key, value)
		spv_set(found, key, value);

	return found;
}

sp_val *synthetic_structure(const char *seed, sp_val *fields,
			    const struct synthetic_structure_opts *opts)
{
	struct synthetic_structure_opts dflt = SYNTHETIC_STRUCTURE_OPTS_INIT;
	struct sp_set *cited = sp_set_new();
	sp_val *field;
	sp_val *source;

	if (!opts)
		opts = &dflt;

	SPV_LIST_FOREACH(fields, field) {
		sp_val *ids;

		if (!spv_has(field, "canonical_source_ids"))
			return sp_raise(&KeyError, "'canonical_source_ids'");

		ids = spv_get(field, "canonical_source_ids");

		SPV_LIST_FOREACH(ids, source)
			sp_set_add(cited, spv_to_str(source));
	}

	return spv_dict_of(
		"standard_id", spv_str(SYNTHETIC_SID),
		"revision", spv_str(SYNTHETIC_REV),
		"definition_id", spv_str(synthetic_dfn(seed)),
		"source_candidate_id", spv_str(ident("bit-", sp_cat("cand:", seed, NULL), 16)),
		"human_verdict", spv_str("PASS"),
		"bit_order", spv_str("MSB_TO_LSB"),
		"completeness", spv_str(opts->complete ? "COMPLETE" : "PARTIAL"),
		"structural_completeness", spv_str(!opts->unresolved ? "STRUCTURALLY_COMPLETE"
								     : "STRUCTURALLY_INCOMPLETE"),
		"unresolved_word_count", spv_int(opts->unresolved),
		"word_count", spv_int(opts->words),
		"field_count", spv_int((int64_t)spv_len(fields)),
		"fields", spv_copy(fields),
		"value_groups", opts->value_groups ? spv_copy(opts->value_groups) : spv_list(),
		"packing_groups", opts->packing_groups ? spv_copy(opts->packing_groups)
						       : spv_list(),
		"warnings", spv_list(),
		"citation_source_ids", spv_from_strv(sp_set_sorted(cited)),
		NULL);
}

/**
 * @brief The field identifiers of a group's members.
 *
 * @param members  List of field dicts.
 * @return List of their "field_id" values; NULL with a pending error.
 * @exception KeyError when a member lacks "field_id".
 */

static sp_val *member_ids(const sp_val *members)
{
	sp_val *out = spv_list();
	sp_val *member;

	SPV_LIST_FOREACH(members, member) {
		if (!spv_has(member, "field_id"))
			return sp_raise(&KeyError, "'field_id'");

		spv_append(out, spv_get(member, "field_id"));
	}

	return out;
}

sp_val *synthetic_value_group(const char *seed, sp_val *members, int64_t width)
{
	sp_val *ids = member_ids(members);

	if (!ids)
		return NULL;

	return spv_dict_of("value_group_id", spv_str(ident("vgr-", sp_cat("vgr:", seed, NULL),
								 16)),
			   "semantic_kind", spv_str("COMPOSITE_VALUE"),
			   "value_width", spv_int(width),
			   "member_field_ids", ids,
			   "members", members,
			   "interpretation", spv_str("these members are segments of ONE semantic "
						     "value split across containers; do not "
						     "describe them as independent values"),
			   NULL);
}

sp_val *synthetic_packing_group(const char *seed, sp_val *members, int64_t width)
{
	sp_val *ids = member_ids(members);

	if (!ids)
		return NULL;

	return spv_dict_of("packing_group_id", spv_str(ident("pkg-", sp_cat("pkg:", seed, NULL),
								   16)),
			   "semantic_kind", spv_str("INDEPENDENT_VALUES_SHARED_CONTAINER"),
			   "physical_width", spv_int(width),
			   "member_field_ids", ids,
			   "members", members,
			   "interpretation", spv_str("these members are INDEPENDENT semantic "
						     "values that share one physical container; "
						     "physical_width is the container, not a "
						     "combined value; do not concatenate them"),
			   NULL);
}

sp_val *synthetic_hit(const char *seed, const char *section, int64_t page, const char *snippet)
{
	return spv_dict_of("source_id", spv_str(synthetic_src(seed)),
			   "standard_id", spv_str(SYNTHETIC_SID),
			   "revision", spv_str(SYNTHETIC_REV),
			   "section", spv_str(section),
			   "page", spv_int(page),
			   "snippet", spv_str(snippet),
			   "content_type", spv_str("requirement"),
			   "score", spv_float(11.5),
			   NULL);
}

sp_val *synthetic_search(sp_val *results)
{
	return spv_dict_of("binding", spv_dict_of("standard_id", spv_str(SYNTHETIC_SID),
						  "revision", spv_str(SYNTHETIC_REV), NULL),
			   "result_count", spv_int((int64_t)spv_len(results)),
			   "retrieval_mode_used", spv_str("lexical_fallback"),
			   "results", results,
			   NULL);
}
