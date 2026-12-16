/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/* Advisory exploration monitor; it never changes authorization or verdicts. */

#include <client/exploration/exploration_monitor.h>

#include <common/sp_hash.h>
#include <common/sp_shlex.h>

/** Programs whose run only reads the workspace. */

static const char *const INSPECTION[] = {
	"cat", "head", "tail", "sed", "nl", "less", "more", "bat", "wc", "stat", "file", "od",
	"hexdump", "xxd", "strings", "cut", "awk", "grep", "rg", "ls", "tree", "find", "diff",
};

/**
 * @brief Fingerprints a tool result.
 *
 * @param value  Result text.
 * @return The SHA-256 of the text, in hexadecimal.
 */

static char *digest(const char *value)
{
	return sp_sha256_hex(value ? value : "");
}

/**
 * @brief Tells whether a call only inspects.
 *
 * A diagnostic heuristic: the classification never affects progress.
 *
 * @param name       Tool name.
 * @param arguments  Arguments of the call, a dict.
 * @return true for a read or search tool, and for a command whose program
 *         only shows or searches files.
 */

bool ExplorationMonitor::is_inspection(const char *name, const sp_val *arguments)
{
	const sp_val *command;
	Strv *words;
	const char *program, *slash;
	ssize_t amp;

	if (sp_streq(name, "read_file") || sp_streq(name, "search_files"))
		return true;

	command = spv_get(arguments, "command");
	if (!spv_is_str(command))
		return false;

	words = sp_shlex_split(command->u.s);
	if (!words) {
		sp_err_clear();

		return false;
	}

	amp = Strv::index(words, "&&");
	if (words->len && sp_streq(words->items[0], "cd") && amp >= 0)
		words = Strv::slice(words, amp + 1, SP_END);

	if (!words->len)
		return false;

	program = words->items[0];
	slash = strrchr(program, '/');
	if (slash)
		program = slash + 1;

	for (size_t i = 0; i < SP_ARRAY_LEN(INSPECTION); i++)
		if (sp_streq(program, INSPECTION[i]))
			return true;

	return false;
}

/**
 * @brief Allocates an empty advisory.
 *
 * @return A zeroed advisory.
 */

ExplorationAdvisory *ExplorationAdvisory::create()
{
	return SP_NEW(ExplorationAdvisory);
}

/**
 * @brief Words the advisory for the model.
 *
 * @return The diagnostic text.
 */

char *ExplorationAdvisory::diagnostic() const
{
	return sp_fmt("%lld actions since an observed change or relevant "
		      "successful verification (%lld inspections, "
		      "%lld failed attempts, %lld "
		      "repeated results in the recent evidence window). "
		      "Reassess the remaining uncertainty. If sufficient evidence "
		      "exists, implement the smallest justified change and validate it. "
		      "Otherwise identify the specific missing fact or blocker and "
		      "choose a different way to obtain it. Do not edit merely to "
		      "satisfy this advisory.",
		      (long long)this->actions, (long long)this->inspections,
		      (long long)this->failures, (long long)this->repeated_results);
}

/**
 * @brief Forgets the activity since the last change or verification.
 *
 * @param self  Monitor.
 */

static void reset(ExplorationMonitor *self)
{
	self->actions = self->inspections = self->failures = self->repeated = 0;
	self->results->clear();
	self->gap = self->threshold;
	self->next = self->threshold;
}

/**
 * @brief Creates a monitor.
 *
 * @param implementation_task  Whether the task asks for a change; the monitor
 *                             stays silent otherwise.
 * @param threshold            Actions before the first advisory, at least 2;
 *                             EXPLORATION_MONITOR_DEFAULT_THRESHOLD by default.
 * @param max_gap              Largest spacing, at least threshold;
 *                             EXPLORATION_MONITOR_DEFAULT_MAX_GAP by default.
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the spacing is invalid.
 */

ExplorationMonitor *ExplorationMonitor::create(bool implementation_task, int64_t threshold,
						       int64_t max_gap)
{
	ExplorationMonitor *self;

	if (threshold < 2 || max_gap < threshold)
		return static_cast<ExplorationMonitor*>(sp_raise(&ValueError, "invalid exploration nudge spacing"));

	self = SP_NEW(ExplorationMonitor);
	self->implementation_task = implementation_task;
	self->threshold = threshold;
	self->max_gap = max_gap;
	self->results = Strv::create();
	reset(self);

	return self;
}

/**
 * @brief Records one action and says when the exploration deserves a remark.
 *
 * A mutation or a successful relevant verification starts the count again.
 *
 * @param name          Tool name.
 * @param arguments     Arguments of the call, a dict.
 * @param result        Text the model read.
 * @param ok            Whether the call succeeded.
 * @param mutation      Whether a change was observed.
 * @param verification  Whether the call is a relevant verification.
 * @return An advisory when one is due, else NULL.
 */

ExplorationAdvisory *ExplorationMonitor::observe(const char *name, const sp_val *arguments,
							 const char *result, bool ok, bool mutation,
							 bool verification)
{
	ExplorationAdvisory *advisory;

	if (!this->implementation_task)
		return NULL;

	if (mutation || (ok && verification)) {
		reset(this);

		return NULL;
	}

	this->actions += 1;
	this->inspections += ExplorationMonitor::is_inspection(name, arguments);
	this->failures += !ok;
	if (ok) {
		char *d = digest(result);

		if (this->results->remove(d))
			this->repeated += 1;

		this->results->push(d);
		if (this->results->len > EXPLORATION_MONITOR_MAX_IDENTITIES)
			this->results->pop(0);
	}

	if (this->actions < this->next)
		return NULL;

	this->next = this->actions + this->gap;
	this->gap = this->gap * 2 < this->max_gap ? this->gap * 2 : this->max_gap;
	advisory = ExplorationAdvisory::create();
	advisory->actions = this->actions;
	advisory->inspections = this->inspections;
	advisory->failures = this->failures;
	advisory->repeated_results = this->repeated;
	advisory->recent_distinct_results = (int64_t)this->results->len;

	return advisory;
}

/**
 * @brief Reports aggregate metrics only: never commands, paths or digests.
 *
 * @return A dict with the keys actions, inspections, failures,
 *         repeated_results and recent_distinct_results.
 */

sp_val *ExplorationMonitor::to_dict() const
{
	return spv_dict_of("actions", spv_int(this->actions),
			   "inspections", spv_int(this->inspections),
			   "failures", spv_int(this->failures),
			   "repeated_results", spv_int(this->repeated),
			   "recent_distinct_results", spv_int((int64_t)this->results->len), NULL);
}
