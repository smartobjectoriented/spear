/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Progress of the long standard operations, for an operator to watch.
 *
 * A large reference manual yields hundreds of thousands of units, and every
 * phase after extraction runs over all of them. Producers report through
 * standard_progress_report(), which throttles a per-unit loop, so passing a
 * callback costs nothing measurable and passing none costs nothing at all.
 */

#ifndef STANDARD_STANDARD_PROGRESS_H
#define STANDARD_STANDARD_PROGRESS_H

#include <common/sp.h>

/** Updates per phase, at most. Enough to move by half a percent at a time. */

#define STANDARD_PROGRESS_STEPS 200

/**
 * @brief Receives one progress step.
 *
 * @param ctx    Context given along with the callback.
 * @param label  Name of the phase.
 * @param done   Items done so far, an int; NULL when the phase is not counted.
 * @param total  Items of the phase, an int; NULL when the phase is not counted.
 */

typedef void (*standard_progress_fn)(void *ctx, const char *label, sp_val *done,
				     sp_val *total);

/**
 * @brief Forwards one step to a progress callback, throttled.
 *
 * A step with no count, or with no total, is forwarded with the label alone.
 * A counted one is forwarded when it is the last of its phase or falls on one
 * of the STANDARD_PROGRESS_STEPS updates of the phase.
 *
 * @param progress  Callback; NULL makes this a no-op.
 * @param ctx       Context of the callback.
 * @param label     Name of the phase.
 * @param done      Items done so far, an int; NULL when not counted.
 * @param total     Items of the phase, an int; NULL when not counted.
 */

void standard_progress_report(standard_progress_fn progress, void *ctx, const char *label,
			      sp_val *done, sp_val *total);

/**
 * One line per phase, rewritten in place: percentage, elapsed, remaining.
 *
 * The estimate is per phase, extrapolated from the phase's own rate: the
 * phases differ in cost by orders of magnitude, so one percentage for a whole
 * ingestion would be a guess.
 */

struct terminal_progress {
	FILE *stream;
	const char *label;	/**< phase being shown, NULL before the first step */
	double started;		/**< monotonic time the phase began, in seconds */
	int64_t phase;		/**< number of the phase being shown, from 1 */
};

/**
 * @brief Creates a progress line writer.
 *
 * @param stream  Where to write; NULL means the standard error stream.
 * @return The writer.
 */

struct terminal_progress *terminal_progress_new(FILE *stream);

/**
 * @brief Shows one step, opening a new line when the phase changes.
 *
 * A stream that cannot be written is ignored.
 *
 * @param self   Writer.
 * @param label  Name of the phase.
 * @param done   Items done so far, an int; NULL when not counted.
 * @param total  Items of the phase, an int; NULL when not counted.
 */

void terminal_progress_call(struct terminal_progress *self, const char *label, sp_val *done,
			    sp_val *total);

/**
 * @brief The standard_progress_fn form of terminal_progress_call().
 *
 * @param ctx    The struct terminal_progress to write through.
 * @param label  Name of the phase.
 * @param done   Items done so far, an int; NULL when not counted.
 * @param total  Items of the phase, an int; NULL when not counted.
 */

void terminal_progress_callback(void *ctx, const char *label, sp_val *done, sp_val *total);

/**
 * @brief Ends the line of the last phase and resets the phase count.
 *
 * @param self  Writer.
 */

void terminal_progress_finish(struct terminal_progress *self);

#endif
