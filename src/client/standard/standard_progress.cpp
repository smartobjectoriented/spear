/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Progress of the long standard operations, for an operator to watch: a
 * throttled forwarder for producers and a one-line-per-phase terminal writer.
 */

#include <stdio.h>
#include <time.h>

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

/**
 * @brief Renders a duration compactly: seconds, then minutes, then hours.
 *
 * @param seconds  Duration, truncated to whole seconds.
 * @return "42s", "3m07s" or "2h05m".
 */

static char *duration(double seconds)
{
	int64_t s = (int64_t)seconds;

	if (s < 60)
		return sp_fmt("%llds", (long long)s);

	if (s < 3600)
		return sp_fmt("%lldm%02llds", (long long)floordiv(s, 60),
			      (long long)floormod(s, 60));

	return sp_fmt("%lldh%02lldm", (long long)floordiv(s, 3600),
		      (long long)floordiv(floormod(s, 3600), 60));
}

/**
 * @brief Reads the monotonic clock.
 *
 * @return Seconds since an arbitrary fixed point.
 */

static double monotonic(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);

	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/**
 * @brief Writes text to the progress stream, ignoring a stream that fails.
 *
 * @param self  Writer.
 * @param text  Text to write.
 */

static void terminal_progress_write(TerminalProgress *self, const char *text)
{
	if (!self->stream)
		return;

	fputs(text, self->stream);
	fflush(self->stream);
	clearerr(self->stream);
}

/**
 * @brief Creates a progress line writer.
 *
 * @param stream  Where to write; NULL means the standard error stream.
 * @return The writer.
 */

TerminalProgress *TerminalProgress::create(FILE *stream)
{
	TerminalProgress *self = SP_NEW(TerminalProgress);

	self->stream = stream ? stream : stderr;
	self->label = NULL;
	self->started = 0.0;
	self->phase = 0;

	return self;
}

/**
 * @brief Shows one step, opening a new line when the phase changes.
 *
 * A stream that cannot be written is ignored.
 *
 * @param label  Name of the phase.
 * @param done   Items done so far, an int; NULL when not counted.
 * @param total  Items of the phase, an int; NULL when not counted.
 */

void TerminalProgress::call(const char *label, sp_val *done, sp_val *total)
{
	double now = monotonic();
	double elapsed;
	Buf *line;

	if (!sp_streq(label, this->label)) {
		if (this->label)
			terminal_progress_write(this, "\n");

		this->label = sp_strdup(label);
		this->started = now;
		this->phase++;
	}

	line = Buf::create();
	line->addf("  ⎿ [%lld] %s", (long long)this->phase, label);
	elapsed = now - this->started;

	if (done && spv_truthy(total)) {
		int64_t d = spv_as_int(done, 0);
		int64_t t = spv_as_int(total, 0);

		line->addf("  %3lld%%  (%lld/%lld)", (long long)floordiv(d * 100, t),
			    (long long)d, (long long)t);

		if (0 < d && d < t && elapsed >= 1)
			line->addf("  ~%s left",
				    duration(elapsed * (double)(t - d) / (double)d));
	} else if (elapsed >= 1) {
		line->addf("  %s", duration(elapsed));
	}

	terminal_progress_write(this, sp_cat("\r\x1b[K", line->str(), NULL));
}

/**
 * @brief The standard_progress_fn form of TerminalProgress::call().
 *
 * @param ctx    The TerminalProgress to write through.
 * @param label  Name of the phase.
 * @param done   Items done so far, an int; NULL when not counted.
 * @param total  Items of the phase, an int; NULL when not counted.
 */

void TerminalProgress::callback(void *ctx, const char *label, sp_val *done, sp_val *total)
{
	(static_cast<TerminalProgress*>(ctx))->call(label, done, total);
}

/**
 * @brief Ends the line of the last phase and resets the phase count.
 *
 */

void TerminalProgress::finish()
{
	if (this->label)
		terminal_progress_write(this, "\n");

	this->label = NULL;
	this->phase = 0;
}
