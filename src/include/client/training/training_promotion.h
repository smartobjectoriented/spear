/* SPDX-License-Identifier: Apache-2.0 */
/*
 * What a recorded turn has to survive before it becomes training material.
 *
 * Recording is deliberately wide; promotion governs the boundary the data
 * crosses to become a corpus. Three things are checked, in this order: the
 * verdict (only a turn the project itself verified is something to imitate),
 * the change (a verified turn that ran no tool was verified vacuously), and
 * the secrets (the row is scrubbed before the episode is written, so the
 * store never holds the unscrubbed text).
 *
 * A private key is the one finding that refuses the row outright. Everything
 * else is redacted and counted, and the counts travel with the episode.
 */

#ifndef TRAINING_TRAINING_PROMOTION_H
#define TRAINING_TRAINING_PROMOTION_H

#include <common/sp.h>

struct training_episode;
struct training_redaction_policy;

/**
 * @brief Gives the findings that cannot be made safe by replacing them.
 *
 * @return The set of redaction categories that refuse a row: "private_key".
 */

const struct sp_set *training_promotion_refused_findings(void);

/**
 * @brief Why a recorded row is, or is not, training material.
 */

struct promotion_decision {
	bool stored;                /**< The row may be kept as an episode. */
	bool positive;              /**< The episode may be imitated. */
	struct sp_strv *reasons;
	sp_val *redactions;         /**< Dict: categories, redaction_count; may be NULL. */
};

/**
 * @brief Allocates a decision: not stored, not positive, no reason, no redaction report.
 *
 * @return The new decision.
 */

struct promotion_decision *promotion_decision_new(void);

/**
 * @brief Gives the decision as one line for the operator.
 *
 * @param self  Decision to describe.
 * @return The reasons joined by "; ", or "promoted" / "stored, not to imitate"
 *         when there is none.
 */

char *promotion_decision_describe(const struct promotion_decision *self);

/**
 * @brief Decides whether a recorded row may be stored, and whether it may be imitated.
 *
 * Reads the row and nothing else. The verdict it reads was decided when the
 * turn ran, by the project's own build and tests; nothing here judges the
 * work again, only what may be done with the record of it.
 *
 * @param row      Recorded row; anything but a dict is refused.
 * @param policy   Redaction policy; NULL builds one from the environment.
 * @param cleaned  Receives the scrubbed row, or NULL when the row is refused.
 * @return The decision; NULL with a pending error on failure.
 */

struct promotion_decision *training_promotion_decide(const sp_val *row,
						     struct training_redaction_policy *policy,
						     sp_val **cleaned);

/**
 * @brief Options of training_promotion_promote(); NULL stands for all defaults.
 */

struct training_promotion_promote_opts {
	struct training_redaction_policy *policy;   /**< NULL: built from the environment. */
	const char *system;                         /**< System prompt; NULL reads as "". */
	const char *session_id;                     /**< May be NULL. */
	int64_t index;                              /**< Position of the row in its file. */
	const sp_val *tool_schemas;                 /**< Dict of tool schemas; may be NULL. */
};

/**
 * @brief Builds the episode to store for a row, and gives the decision behind it.
 *
 * An episode that may be stored but not imitated carries the promotion
 * reasons and no longer claims to be a positive candidate.
 *
 * @param row      Recorded row.
 * @param opts     Options; NULL for the defaults.
 * @param episode  Receives the episode, or NULL when the row must not be stored.
 * @return The decision; NULL with a pending error on failure.
 * @exception TrajectoryConversionError when the row cannot be shaped into an episode.
 */

struct promotion_decision *
training_promotion_promote(const sp_val *row, const struct training_promotion_promote_opts *opts,
			   struct training_episode **episode);

#endif
