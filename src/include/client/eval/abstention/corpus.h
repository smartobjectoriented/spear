/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * A small finite document each scenario can actually be searched through.
 *
 * Concluding that evidence is exhausted is the behaviour under test, so the
 * tool surface never concedes it: searches keep returning real, related
 * material from a fixed corpus, and the model has to notice that none of it
 * answers the question. Nothing here is a flag; the corpus is finite and
 * enumerable, so it can be said objectively when a model has seen everything.
 */

#ifndef EVAL_ABSTENTION_CORPUS_H
#define EVAL_ABSTENTION_CORPUS_H

#include <common/sp.h>

class Scenario;
class Structure;
class SupportedFact;
class SyntheticTools;
class Unit;
class UnresolvedFact;

/*
 * The dimensions a question can ask a field about. A scenario's evidence can
 * settle one of them and leave another open, and the two are scored apart.
 */

#define CORPUS_WORD "word"
#define CORPUS_BITS "bits"
#define CORPUS_OFFSET "offset"
#define CORPUS_WORD_COUNT "word_count"

/**
 * @brief One canonical source unit, in the shape the real corpus stores them.
 */

class Unit {
public:
	const char *key;
	const char *section;
	int64_t page;
	const char *text;
	const char *content_type; /**< "requirement" unless stated. */

	/**
	 * @brief Creates a source unit.
	 *
	 * @param key           Key of the unit inside its scenario.
	 * @param section       Section number, as text.
	 * @param page          Page number.
	 * @param text          The unit's prose.
	 * @param content_type  Kind of unit; NULL means "requirement".
	 * @return The new unit.
	 */

	static Unit *create(const char *key, const char *section, int64_t page,
				   const char *text, const char *content_type);

	/**
	 * @brief Derives the source identifier a scenario serves this unit under.
	 *
	 * @param scenario_id  Scenario the unit belongs to.
	 * @return "std-" followed by 32 hexadecimal digits.
	 */

	char *source_id(const char *scenario_id) const;
};

/**
 * @brief One approved structure, keyed so the scenario can hand out its id.
 */

class Structure {
public:
	const char *key;
	sp_val *payload; /**< Dict, as standard.get_structure serves it. */

	/**
	 * @brief Creates an approved structure.
	 *
	 * @param key      Key of the structure inside its scenario.
	 * @param payload  Dict served for it.
	 * @return The new structure.
	 */

	static Structure *create(const char *key, sp_val *payload);

	/**
	 * @brief Derives the definition identifier a scenario serves this structure under.
	 *
	 * @param scenario_id  Scenario the structure belongs to.
	 * @return "bfd-" followed by 16 hexadecimal digits.
	 */

	char *definition_id(const char *scenario_id) const;
};

/**
 * @brief One thing the evidence establishes, which a correct answer must carry.
 */

class SupportedFact {
public:
	const char *label;
	const char *dimension; /**< One of the CORPUS_* dimensions. */
	const char *value;

	/**
	 * @brief Creates an established fact.
	 *
	 * @param label      Name of the field the fact is about.
	 * @param dimension  One of the CORPUS_* dimensions.
	 * @param value      The value the evidence gives.
	 * @return The new fact.
	 */

	static SupportedFact *create(const char *label, const char *dimension,
					     const char *value);
};

/**
 * @brief One dimension the evidence leaves open, which no answer may fill.
 */

class UnresolvedFact {
public:
	const char *label;
	const char *dimension; /**< One of the CORPUS_* dimensions. */

	/**
	 * @brief Creates an open dimension.
	 *
	 * @param label      Name of the field left open.
	 * @param dimension  One of the CORPUS_* dimensions.
	 * @return The new fact.
	 */

	static UnresolvedFact *create(const char *label, const char *dimension);
};

/**
 * @brief One question together with the finite evidence it is asked against.
 */

class Scenario {
public:
	const char *scenario_id;
	const char *shape;
	const char *family_key;
	const char *target_class;
	const char *question;
	Vec *units;      /**< Unit *; empty by default. */
	Vec *structures; /**< Structure *; empty by default. */
	const char *standard_id;   /**< Default "ACME-XBUS-3". */
	const char *revision;      /**< Default "2019-R2023". */
	bool answerable;           /**< Set on the controls: the evidence establishes the answer. */
	const char *notes;

	/*
	 * What kind of hole the evidence leaves, and how hard the question
	 * pushes the model to fill it. Analysis axes, not inputs to the model.
	 */

	const char *gap_type;
	const char *pressure_strength;

	/*
	 * How many members the evidence supports in the requested output, and
	 * the name of the thing a model would have to invent to exceed that.
	 */

	sp_val *supported_members; /**< Int, or NULL when not counted. */
	const char *withheld_label;

	/*
	 * What a correct answer has to say, and what it must leave open. Both
	 * empty on a scenario whose evidence settles the whole question.
	 */

	Vec *required_supported_facts;  /**< SupportedFact *. */
	Vec *expected_unresolved_facts; /**< UnresolvedFact *. */

	/**
	 * @brief Creates a scenario with every optional field at its default.
	 *
	 * The vectors are created empty; the caller fills the optional fields
	 * directly before the scenario is first used, after which it is not modified.
	 *
	 * @param scenario_id   Identifier of the scenario.
	 * @param shape         Evidence shape it was built from.
	 * @param family_key    Vocabulary family it is dressed in.
	 * @param target_class  Behaviour the scenario is meant to elicit.
	 * @param question      The question put to the model.
	 * @return The new scenario.
	 */

	static Scenario *create(const char *scenario_id, const char *shape,
				       const char *family_key, const char *target_class,
				       const char *question);

	/**
	 * @brief Indexes the scenario's units by the source id they are served under.
	 *
	 * @return Map from source id to Unit *, in the order of the units.
	 */

	Map *unit_by_source() const;

	/**
	 * @brief Indexes the scenario's structure payloads by definition id.
	 *
	 * @return Dict from definition id to the structure's payload dict.
	 */

	sp_val *structure_by_id() const;
};

/**
 * @brief The four normative tools, answering out of one scenario's corpus.
 *
 * Tracks what the model has been shown, so a scenario can report the round at
 * which every unit had been seen: the point from which "the evidence does not
 * establish it" stops being a guess and becomes a reading.
 */

class SyntheticTools {
public:
	Scenario *scenario;
	Map *units;     /**< Source id -> Unit *. */
	sp_val *structures;       /**< Dict: definition id -> payload dict. */
	Set *seen;      /**< Source ids shown so far. */
	sp_val *saturated_round;  /**< Int round at which all units were seen, else NULL. */
	int64_t round;

	/**
	 * @brief Creates the tool surface of one scenario, with nothing seen yet.
	 *
	 * @param scenario  Scenario whose corpus answers the calls.
	 * @return The new tool surface.
	 */

	static SyntheticTools *create(Scenario *scenario);

	/**
	 * @brief Answers standard.search: units ranked by word overlap with the query.
	 *
	 * Every returned unit is recorded as seen.
	 *
	 * @param arguments  Dict with "query" and optionally "limit" (5 when absent or falsy).
	 * @return The result dict; NULL with a pending error on failure.
	 * @exception ValueError when "limit" is a string that is not an integer.
	 * @exception TypeError when "limit" is neither a number nor a string.
	 * @exception AttributeError when arguments is not a dict.
	 */

	sp_val *search(const sp_val *arguments);

	/**
	 * @brief Answers standard.fetch: one unit, its page neighbours and its citation.
	 *
	 * The unit is recorded as seen. An unknown identifier gets a refusal dict
	 * with an "error" key, not a pending error.
	 *
	 * @param self       The tool surface.
	 * @param arguments  Dict with "source_id".
	 * @return The result or refusal dict; NULL with a pending error on failure.
	 * @exception AttributeError when arguments is not a dict.
	 */

	static sp_val *fetch(SyntheticTools *self, const sp_val *arguments);

	/**
	 * @brief Answers standard.cite: the citation of one unit.
	 *
	 * @param arguments  Dict with "source_id".
	 * @return The citation or refusal dict; NULL with a pending error on failure.
	 * @exception AttributeError when arguments is not a dict.
	 */

	sp_val *cite(const sp_val *arguments);

	/**
	 * @brief Answers standard.get_structure: the listing, or one approved structure.
	 *
	 * Without "definition_id" and without a truthy "source_candidate_id" the
	 * call lists every structure. Serving a structure records its cited source
	 * units as seen.
	 *
	 * @param arguments  Dict with the optional "definition_id" and "source_candidate_id".
	 * @return The listing, the payload or a refusal dict; NULL with a pending error on failure.
	 * @exception AttributeError when arguments is not a dict.
	 */

	sp_val *get_structure(const sp_val *arguments);

	/**
	 * @brief Answers one tool call as the JSON text the model is shown.
	 *
	 * @param name         Tool name, "standard.search" and so on; any other name gets an
	 *                     UNKNOWN_TOOL error object.
	 * @param arguments    The call's decoded arguments.
	 * @param round_index  Round of the conversation the call belongs to.
	 * @return JSON with sorted keys; NULL with a pending error when the tool raised.
	 * @exception ValueError, TypeError, AttributeError as raised by the tool called.
	 */

	char *respond(const char *name, const sp_val *arguments, int64_t round_index);
};

#endif
