/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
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

class TerminalProgress;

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

/** Updates per phase, at most. Enough to move by half a percent at a time. */

#define STANDARD_PROGRESS_STEPS 200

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

class TerminalProgress {
public:
	FILE *stream;
	const char *label;	/**< phase being shown, NULL before the first step */
	double started;		/**< monotonic time the phase began, in seconds */
	int64_t phase;		/**< number of the phase being shown, from 1 */

	/**
	 * @brief Creates a progress line writer.
	 *
	 * @param stream  Where to write; NULL means the standard error stream.
	 * @return The writer.
	 */

	static TerminalProgress *create(FILE *stream);

	/**
	 * @brief Shows one step, opening a new line when the phase changes.
	 *
	 * A stream that cannot be written is ignored.
	 *
	 * @param label  Name of the phase.
	 * @param done   Items done so far, an int; NULL when not counted.
	 * @param total  Items of the phase, an int; NULL when not counted.
	 */

	void call(const char *label, sp_val *done, sp_val *total);

	/**
	 * @brief The standard_progress_fn form of TerminalProgress::call().
	 *
	 * @param ctx    The TerminalProgress to write through.
	 * @param label  Name of the phase.
	 * @param done   Items done so far, an int; NULL when not counted.
	 * @param total  Items of the phase, an int; NULL when not counted.
	 */

	static void callback(void *ctx, const char *label, sp_val *done, sp_val *total);

	/**
	 * @brief Ends the line of the last phase and resets the phase count.
	 *
	 */

	void finish();
};

#endif
