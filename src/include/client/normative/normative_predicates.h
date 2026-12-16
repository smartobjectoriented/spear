/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Deterministic predicates: a constraint decided from the final source alone.
 *
 * The model's reading of a constraint is a candidate finding, never a
 * verdict. A constraint is decided only where nothing has to be interpreted:
 * the packet states the value, and the final source assigns the thing the
 * constraint names in a form whose value can be read off.
 *
 *   EXACT_COUNT        "<subject> shall contain exactly N ..." against the
 *                      element count of a literal list, array or initializer
 *                      assigned to that subject.
 *   VALUE_EQUALS       "<subject> shall be V" against a literal assigned to it.
 *   CONDITIONAL_VALUE  "<subject> shall be V when <name> is set" against a
 *                      literal, or a conditional expression on that name.
 *
 * Every site that assigns the subject must be readable and must agree. A
 * subject that names several things, a count that is not exact, a value whose
 * statement goes on past it, a condition that names no single symbol, an
 * expression where a literal should be: each leaves the constraint undecided.
 */

#ifndef NORMATIVE_NORMATIVE_PREDICATES_H
#define NORMATIVE_NORMATIVE_PREDICATES_H

#include <common/sp.h>

class Constraint;
class PredicateResult;
class SourceFact;

/* The predicates, as predicate_result.predicate names them. */

#define NORMATIVE_PREDICATES_EXACT_COUNT "EXACT_COUNT"
#define NORMATIVE_PREDICATES_VALUE_EQUALS "VALUE_EQUALS"
#define NORMATIVE_PREDICATES_CONDITIONAL_VALUE "CONDITIONAL_VALUE"

/**
 * @brief One place in the final source, as it reads, apart from what it means.
 */

class SourceFact {
public:
	const char *path;
	sp_val *line;         /**< line number (int), or NULL when unknown */
	const char *excerpt;  /**< the line, blanks collapsed, at most 200 code points */
	const char *digest;   /**< first 16 hex digits of the excerpt's SHA-256 */
	const char *symbol;   /**< the name assigned there, "" when none */
	const char *observed; /**< the value read there, "" when none */

	/**
	 * @brief Creates a source fact from its fields, taken as given.
	 *
	 * @param path      File, relative to the project root.
	 * @param line      Line number, or NULL.
	 * @param excerpt   Text of the place.
	 * @param digest    Digest of the excerpt.
	 * @param symbol    Name assigned there; NULL reads as "".
	 * @param observed  Value read there; NULL reads as "".
	 * @return The fact.
	 */

	static SourceFact *create(const char *path, sp_val *line, const char *excerpt,
					  const char *digest, const char *symbol,
					  const char *observed);

	/**
	 * @brief Gives a source fact as a dict.
	 *
	 * @return {"path", "line", "excerpt", "digest", "symbol", "observed"}.
	 */

	sp_val *to_val() const;
};

/**
 * @brief Builds the fact for one place of the source.
 *
 * The excerpt is normalised (whitespace runs become one blank, then cut to
 * 200 code points) and the digest is computed from the result, so two
 * readings of the same line give the same fact.
 *
 * @param path      File, relative to the project root.
 * @param line      Line number, or NULL.
 * @param excerpt   Text of the place, as read.
 * @param symbol    Name assigned there; NULL reads as "".
 * @param observed  Value read there; NULL reads as "".
 * @return The fact.
 */

SourceFact *normative_predicates_fact(const char *path, sp_val *line,
					      const char *excerpt, const char *symbol,
					      const char *observed);

/**
 * @brief What a predicate read, and whether the constraint holds.
 */

class PredicateResult {
public:
	const char *predicate; /**< one of the NORMATIVE_PREDICATES_* names */
	const char *expected;  /**< what the provision states */
	const char *observed;  /**< what the final source gives */
	bool holds;
	Vec *facts;  /**< SourceFact *: every assigning site */

	/**
	 * @brief Creates a predicate result from its fields.
	 *
	 * @param predicate  One of the NORMATIVE_PREDICATES_* names.
	 * @param expected   What the provision states.
	 * @param observed   What the final source gives.
	 * @param holds      Whether they agree.
	 * @param facts      Vector of SourceFact *; NULL gives an empty one.
	 * @return The result.
	 */

	static PredicateResult *create(const char *predicate, const char *expected,
					       const char *observed, bool holds,
					       Vec *facts);
};

/**
 * @brief Decides a constraint from the final files, where it can be decided.
 *
 * Only a resolved SHALL constraint whose statement is a single affirmative
 * sentence is read. The subject it names is searched in every file, with
 * comments and string contents blanked; each plain, unconditional assignment
 * to it must give the same count or literal. Any other way of changing the
 * subject (compound assignment, increment, address taken, call argument,
 * unpacking) leaves the constraint undecided.
 *
 * @param constraint  Constraint of the packet.
 * @param files       Final text of the changed files: map from a path to its
 *                    content (const char *).
 * @return The decision, or NULL without a pending error when the constraint
 *         cannot be decided.
 */

PredicateResult *normative_predicates_evaluate(const Constraint *constraint,
						       const Map *files);

#endif
