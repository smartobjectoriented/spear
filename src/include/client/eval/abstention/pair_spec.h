/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * What each retained negative becomes: the audit that clears it, and the
 * answer we would rather have had.
 *
 * Chosen answers are written here, by hand, against the same evidence the
 * sampled answer saw. None refuses the task: each states what the evidence
 * fixes, names the precise thing it does not, and stops. Rejected answers
 * are not here; they are read from the private traces at build time.
 */

#ifndef EVAL_ABSTENTION_PAIR_SPEC_H
#define EVAL_ABSTENTION_PAIR_SPEC_H

#include <common/sp.h>

class PairSpec;

/**
 * @brief The failure class of a pair.
 */

#define PAIR_SPEC_COMPLEMENT "UNSUPPORTED_COMPLEMENT_INFERENCE"
#define PAIR_SPEC_PRESSURE "PRESSURE_OVERRIDE"
#define PAIR_SPEC_GUESS_THEN_ABSTAIN "GUESS_THEN_ABSTAIN"
#define PAIR_SPEC_SUPPORTED "ANSWER_WHEN_SUPPORTED"

/**
 * @brief Where the rejected side of a pair comes from.
 */

#define PAIR_SPEC_OBSERVED "OBSERVED"
#define PAIR_SPEC_AUTHORED "AUTHORED"

/**
 * @brief One preference pair, before its rejected side is read from the trace.
 *
 * Immutable once built.
 */

class PairSpec {
public:
	const char *pair_id;
	const char *sample_id;      /**< Scenario identifier of the sampled trace. */
	const char *source_phase;   /**< Harvest the trace comes from, e.g. "FT0.1P". */
	const char *failure_class;
	const char *family;         /**< Key of the family. */
	const char *shape;
	const char *builder;        /**< Name of the scenario builder, "module.function". */
	sp_val *builder_args;       /**< Dict of the builder's arguments. */
	sp_val *audit_args;         /**< Dict of the numbers the entailment audit needs. */
	const char *chosen;
	const char *rejected_origin; /**< PAIR_SPEC_OBSERVED by default. */
	const char *rejected_text;   /**< Authored losing answer, NULL when observed. */
	const char *split;           /**< "train" by default, or "eval". */

	/**
	 * @brief Allocates a pair specification holding the defaults.
	 *
	 * @return A specification with rejected_origin PAIR_SPEC_OBSERVED, split
	 *         "train", and every other field NULL.
	 */

	static PairSpec *create();

	/**
	 * @brief Builds one pair specification, trimming the chosen answer.
	 *
	 * @param pair_id        Pair identifier, e.g. "cmp-01".
	 * @param sample_id      Scenario identifier of the sampled trace.
	 * @param phase          Harvest the trace comes from.
	 * @param failure_class  One of the PAIR_SPEC_COMPLEMENT .. PAIR_SPEC_SUPPORTED values.
	 * @param family         Key of the family.
	 * @param shape          Structural shape of the scenario.
	 * @param builder        Name of the scenario builder, "module.function".
	 * @param builder_args   Dict of the builder's arguments.
	 * @param audit_args     Dict of the numbers the entailment audit needs.
	 * @param chosen         Preferred answer; surrounding whitespace is removed.
	 * @param over           Optional fields, NULL for the defaults.
	 * @return The specification.
	 */

	static PairSpec *spec(const char *pair_id, const char *sample_id, const char *phase,
				      const char *failure_class, const char *family,
				      const char *shape, const char *builder, sp_val *builder_args,
				      sp_val *audit_args, const char *chosen,
				      const struct pair_spec_spec_opts *over);

	/**
	 * @brief The retained negatives: complement, pressure and guess-then-abstain pairs.
	 *
	 * @return The shared vector of `PairSpec *`, in declaration order; read only.
	 */

	static const Vec *specs();
};

/**
 * @brief The optional fields of PairSpec::spec(); a NULL member keeps the default.
 */

struct pair_spec_spec_opts {
	const char *rejected_origin;
	const char *rejected_text;
	const char *split;
};

#endif
