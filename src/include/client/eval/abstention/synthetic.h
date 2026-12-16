/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The synthetic half of the abstention preference set.
 *
 * Nothing here comes from an evaluated document. The standard named below
 * does not exist; the identifiers are made up in the shapes the real tools
 * hand out, so a training example looks exactly like a serving context
 * without carrying a line of licensed prose.
 */

#ifndef EVAL_ABSTENTION_SYNTHETIC_H
#define EVAL_ABSTENTION_SYNTHETIC_H

#include <common/sp.h>

#define SYNTHETIC_SID "ACME-XBUS-3"
#define SYNTHETIC_REV "2019-R2023"

/**
 * @brief The optional inputs of synthetic_structure().
 *
 * Initialise with SYNTHETIC_STRUCTURE_OPTS_INIT: the defaults are not all zero.
 */

struct synthetic_structure_opts {
	bool complete;          /**< Default true. */
	int64_t unresolved;     /**< Unresolved words; default 0. */
	int64_t words;          /**< Default 1. */
	sp_val *value_groups;   /**< List of value group dicts; NULL = none. */
	sp_val *packing_groups; /**< List of packing group dicts; NULL = none. */
};

#define SYNTHETIC_STRUCTURE_OPTS_INIT { .complete = true, .unresolved = 0, .words = 1 }

/**
 * @brief Derives the source identifier of a seed.
 *
 * @param seed  Name of the source unit inside the synthetic set.
 * @return "std-" followed by 32 hexadecimal digits.
 */

char *synthetic_src(const char *seed);

/**
 * @brief Derives the definition identifier of a seed.
 *
 * @param seed  Name of the structure inside the synthetic set.
 * @return "bfd-" followed by 16 hexadecimal digits.
 */

char *synthetic_dfn(const char *seed);

/**
 * @brief Derives the field identifier of a seed.
 *
 * @param seed  Name of the field inside the synthetic set.
 * @return "fld-" followed by 16 hexadecimal digits.
 */

char *synthetic_fld(const char *seed);

/**
 * @brief Builds one field the way standard.get_structure serves it.
 *
 * A NULL msb or lsb is how an unresolved position is served: the field is
 * known to exist and to have a declared width, and nothing places it.
 *
 * @param seed   Name the field identifier is derived from.
 * @param label  Display and normative label.
 * @param word   Word index.
 * @param msb    Int most significant bit, or NULL.
 * @param lsb    Int least significant bit, or NULL.
 * @param over   Dict of keys that replace the computed ones or are added; NULL = none.
 *               It is not modified.
 * @return The field dict.
 */

sp_val *synthetic_field(const char *seed, const char *label, int64_t word, sp_val *msb,
			sp_val *lsb, const sp_val *over);

/**
 * @brief Builds an approved structure the way standard.get_structure serves it.
 *
 * @param seed    Name the definition and candidate identifiers are derived from.
 * @param fields  List of field dicts, from synthetic_field().
 * @param opts    Optional inputs; NULL = defaults.
 * @return The structure dict; NULL with a pending error on failure.
 * @exception KeyError when a field lacks "canonical_source_ids".
 */

sp_val *synthetic_structure(const char *seed, sp_val *fields,
			    const struct synthetic_structure_opts *opts);

/**
 * @brief Groups fields that are segments of one semantic value.
 *
 * @param seed     Name the group identifier is derived from.
 * @param members  List of field dicts.
 * @param width    Width of the whole value in bits; 64 unless the caller knows otherwise.
 * @return The value group dict; NULL with a pending error on failure.
 * @exception KeyError when a member lacks "field_id".
 */

sp_val *synthetic_value_group(const char *seed, sp_val *members, int64_t width);

/**
 * @brief Groups independent values that share one physical container.
 *
 * @param seed     Name the group identifier is derived from.
 * @param members  List of field dicts.
 * @param width    Width of the container in bits; 32 unless the caller knows otherwise.
 * @return The packing group dict; NULL with a pending error on failure.
 * @exception KeyError when a member lacks "field_id".
 */

sp_val *synthetic_packing_group(const char *seed, sp_val *members, int64_t width);

/**
 * @brief Builds one search result.
 *
 * @param seed     Name the source identifier is derived from.
 * @param section  Section number, as text.
 * @param page     Page number.
 * @param snippet  The unit's prose.
 * @return The result dict.
 */

sp_val *synthetic_hit(const char *seed, const char *section, int64_t page, const char *snippet);

/**
 * @brief Wraps search results in the answer standard.search gives.
 *
 * @param results  List of result dicts, from synthetic_hit().
 * @return The search answer dict.
 */

sp_val *synthetic_search(sp_val *results);

#endif
