/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Progress of the long standard operations, for an operator to watch: a
 * throttled forwarder for producers.
 */

#include <client/standard/standard_progress.h>

/**
 * @brief Floor division of two integers, rounding toward negative infinity.
 *
 * @param a  Dividend.
 * @param b  Divisor, not zero.
 * @return a divided by b, rounded down.
 */

static int64_t floordiv(int64_t a, int64_t b)
{
	int64_t q = a / b;

	if ((a % b != 0) && ((a < 0) != (b < 0)))
		q--;

	return q;
}

/**
 * @brief Remainder of a floor division, with the sign of the divisor.
 *
 * @param a  Dividend.
 * @param b  Divisor, not zero.
 * @return a modulo b.
 */

static int64_t floormod(int64_t a, int64_t b)
{
	return a - floordiv(a, b) * b;
}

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
			      sp_val *done, sp_val *total)
{
	int64_t d, t, step;

	if (!progress)
		return;

	if (!done || !spv_truthy(total)) {
		progress(ctx, label, NULL, NULL);
		return;
	}

	d = spv_as_int(done, 0);
	t = spv_as_int(total, 0);
	step = floordiv(t, STANDARD_PROGRESS_STEPS);

	if (step < 1)
		step = 1;

	if (d == t || floormod(d, step) == 0)
		progress(ctx, label, done, total);
}
