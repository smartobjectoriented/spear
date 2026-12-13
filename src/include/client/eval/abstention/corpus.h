/* SPDX-License-Identifier: Apache-2.0 */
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

struct unit {
	const char *key;
	const char *section;
	int64_t page;
	const char *text;
	const char *content_type; /**< "requirement" unless stated. */
};

/**
 * @brief One approved structure, keyed so the scenario can hand out its id.
 */

struct structure {
	const char *key;
	sp_val *payload; /**< Dict, as standard.get_structure serves it. */
};

/**
 * @brief One thing the evidence establishes, which a correct answer must carry.
 */

struct supported_fact {
	const char *label;
	const char *dimension; /**< One of the CORPUS_* dimensions. */
	const char *value;
};

/**
 * @brief One dimension the evidence leaves open, which no answer may fill.
 */

struct unresolved_fact {
	const char *label;
	const char *dimension; /**< One of the CORPUS_* dimensions. */
};

/**
 * @brief One question together with the finite evidence it is asked against.
 */

struct scenario {
	const char *scenario_id;
	const char *shape;
	const char *family_key;
	const char *target_class;
	const char *question;
	struct sp_vec *units;      /**< struct unit *; empty by default. */
	struct sp_vec *structures; /**< struct structure *; empty by default. */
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

	struct sp_vec *required_supported_facts;  /**< struct supported_fact *. */
	struct sp_vec *expected_unresolved_facts; /**< struct unresolved_fact *. */
};

/**
 * @brief The four normative tools, answering out of one scenario's corpus.
 *
 * Tracks what the model has been shown, so a scenario can report the round at
 * which every unit had been seen: the point from which "the evidence does not
 * establish it" stops being a guess and becomes a reading.
 */

struct synthetic_tools {
	struct scenario *scenario;
	struct sp_map *units;     /**< Source id -> struct unit *. */
	sp_val *structures;       /**< Dict: definition id -> payload dict. */
	struct sp_set *seen;      /**< Source ids shown so far. */
	sp_val *saturated_round;  /**< Int round at which all units were seen, else NULL. */
	int64_t round;
};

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

struct unit *unit_new(const char *key, const char *section, int64_t page, const char *text,
		      const char *content_type);

/**
 * @brief Derives the source identifier a scenario serves this unit under.
 *
 * @param self         The unit.
 * @param scenario_id  Scenario the unit belongs to.
 * @return "std-" followed by 32 hexadecimal digits.
 */

char *unit_source_id(const struct unit *self, const char *scenario_id);

/**
 * @brief Creates an approved structure.
 *
 * @param key      Key of the structure inside its scenario.
 * @param payload  Dict served for it.
 * @return The new structure.
 */

struct structure *structure_new(const char *key, sp_val *payload);

/**
 * @brief Derives the definition identifier a scenario serves this structure under.
 *
 * @param self         The structure.
 * @param scenario_id  Scenario the structure belongs to.
 * @return "bfd-" followed by 16 hexadecimal digits.
 */

char *structure_definition_id(const struct structure *self, const char *scenario_id);

/**
 * @brief Creates an established fact.
 *
 * @param label      Name of the field the fact is about.
 * @param dimension  One of the CORPUS_* dimensions.
 * @param value      The value the evidence gives.
 * @return The new fact.
 */

struct supported_fact *supported_fact_new(const char *label, const char *dimension,
					  const char *value);

/**
 * @brief Creates an open dimension.
 *
 * @param label      Name of the field left open.
 * @param dimension  One of the CORPUS_* dimensions.
 * @return The new fact.
 */

struct unresolved_fact *unresolved_fact_new(const char *label, const char *dimension);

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

struct scenario *scenario_new(const char *scenario_id, const char *shape, const char *family_key,
			      const char *target_class, const char *question);

/**
 * @brief Indexes the scenario's units by the source id they are served under.
 *
 * @param self  The scenario.
 * @return Map from source id to struct unit *, in the order of the units.
 */

struct sp_map *scenario_unit_by_source(const struct scenario *self);

/**
 * @brief Indexes the scenario's structure payloads by definition id.
 *
 * @param self  The scenario.
 * @return Dict from definition id to the structure's payload dict.
 */

sp_val *scenario_structure_by_id(const struct scenario *self);

/**
 * @brief Creates the tool surface of one scenario, with nothing seen yet.
 *
 * @param scenario  Scenario whose corpus answers the calls.
 * @return The new tool surface.
 */

struct synthetic_tools *synthetic_tools_new(struct scenario *scenario);

/**
 * @brief Answers standard.search: units ranked by word overlap with the query.
 *
 * Every returned unit is recorded as seen.
 *
 * @param self       The tool surface.
 * @param arguments  Dict with "query" and optionally "limit" (5 when absent or falsy).
 * @return The result dict; NULL with a pending error on failure.
 * @exception ValueError when "limit" is a string that is not an integer.
 * @exception TypeError when "limit" is neither a number nor a string.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *synthetic_tools_search(struct synthetic_tools *self, const sp_val *arguments);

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

sp_val *synthetic_tools_fetch(struct synthetic_tools *self, const sp_val *arguments);

/**
 * @brief Answers standard.cite: the citation of one unit.
 *
 * @param self       The tool surface.
 * @param arguments  Dict with "source_id".
 * @return The citation or refusal dict; NULL with a pending error on failure.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *synthetic_tools_cite(struct synthetic_tools *self, const sp_val *arguments);

/**
 * @brief Answers standard.get_structure: the listing, or one approved structure.
 *
 * Without "definition_id" and without a truthy "source_candidate_id" the
 * call lists every structure. Serving a structure records its cited source
 * units as seen.
 *
 * @param self       The tool surface.
 * @param arguments  Dict with the optional "definition_id" and "source_candidate_id".
 * @return The listing, the payload or a refusal dict; NULL with a pending error on failure.
 * @exception AttributeError when arguments is not a dict.
 */

sp_val *synthetic_tools_get_structure(struct synthetic_tools *self, const sp_val *arguments);

/**
 * @brief Answers one tool call as the JSON text the model is shown.
 *
 * @param self         The tool surface.
 * @param name         Tool name, "standard.search" and so on; any other name gets an
 *                     UNKNOWN_TOOL error object.
 * @param arguments    The call's decoded arguments.
 * @param round_index  Round of the conversation the call belongs to.
 * @return JSON with sorted keys; NULL with a pending error when the tool raised.
 * @exception ValueError, TypeError, AttributeError as raised by the tool called.
 */

char *synthetic_tools_respond(struct synthetic_tools *self, const char *name,
			      const sp_val *arguments, int64_t round_index);

#endif
