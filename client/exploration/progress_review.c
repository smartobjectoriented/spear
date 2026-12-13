/* SPDX-License-Identifier: Apache-2.0 */
/* Advisory semantic review cadence; activity counters are not progress scores. */

#include "exploration/progress_review.h"

struct review *review_new(void)
{
	return SP_NEW(struct review);
}

char *review_diagnostic(const struct review *self, const char *objective)
{
	char *quoted = !sp_empty(objective) ?
		sp_fmt("Current operator objective (verbatim):\n%s\n", objective) : "";

	return sp_fmt("Objective review after %lld actions in this interval "
		      "(%lld observed mutations, %lld "
		      "successful current-generation checks, %lld failed "
		      "actions, %lld observed changes outside initial focus). "
		      "These are activity indicators, not evidence of progress toward the goal. "
		      "%s"
		      "Reassess the current objective and any acceptance contract: "
		      "which uncertainty has actually been resolved, by which observed result? "
		      "Is the evidence sufficient to answer or finish now? If not, what remains, "
		      "and how does the next action advance that objective? "
		      "Which hypothesis remains, and what is the smallest discriminating "
		      "experiment or necessary change? Separate unrelated failures from "
		      "blockers that causally prevent this task. Reuse project rules, skills, "
		      "retrieved evidence and prior verified knowledge before rediscovering "
		      "the build system. Continue normally; no tool or permission has changed. "
		      "Do not claim a check passed unless its result supports that claim.",
		      (long long)self->actions, (long long)self->changes,
		      (long long)self->successful_checks, (long long)self->failed_actions,
		      (long long)self->outside_focus, quoted);
}

/**
 * @brief Starts a new interval with every counter at zero.
 *
 * @param self  Cadence.
 */

static void reset(struct progress_review *self)
{
	self->actions = self->changes = self->checks = self->failures = self->outside = 0;
}

struct progress_review *progress_review_new(int64_t interval)
{
	struct progress_review *self;

	if (interval < 2)
		return sp_raise(&ValueError, "invalid review interval");

	self = SP_NEW(struct progress_review);
	self->interval = interval;
	self->total = 0;
	reset(self);

	return self;
}

struct review *progress_review_observe(struct progress_review *self, bool changed, bool verified,
				       bool ok, bool outside)
{
	struct review *review;

	self->total += 1;
	self->actions += 1;
	self->changes += changed;
	self->checks += verified && ok;
	self->failures += !ok;
	self->outside += outside;
	if (self->actions < self->interval)
		return NULL;

	review = review_new();
	review->actions = self->actions;
	review->changes = self->changes;
	review->successful_checks = self->checks;
	review->failed_actions = self->failures;
	review->outside_focus = self->outside;
	reset(self);

	return review;
}
