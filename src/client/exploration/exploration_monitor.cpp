/* SPDX-License-Identifier: Apache-2.0 */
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

bool exploration_monitor_is_inspection(const char *name, const sp_val *arguments)
{
	const sp_val *command;
	struct sp_strv *words;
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

	amp = sp_strv_index(words, "&&");
	if (words->len && sp_streq(words->items[0], "cd") && amp >= 0)
		words = sp_strv_slice(words, amp + 1, SP_END);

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

struct exploration_advisory *exploration_advisory_new(void)
{
	return SP_NEW(struct exploration_advisory);
}

/**
 * @brief Words the advisory for the model.
 *
 * @param self  Advisory.
 * @return The diagnostic text.
 */

char *exploration_advisory_diagnostic(const struct exploration_advisory *self)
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
		      (long long)self->actions, (long long)self->inspections,
		      (long long)self->failures, (long long)self->repeated_results);
}

/**
 * @brief Forgets the activity since the last change or verification.
 *
 * @param self  Monitor.
 */

static void reset(struct exploration_monitor *self)
{
	self->actions = self->inspections = self->failures = self->repeated = 0;
	sp_strv_clear(self->results);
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

struct exploration_monitor *exploration_monitor_new(bool implementation_task, int64_t threshold,
						    int64_t max_gap)
{
	struct exploration_monitor *self;

	if (threshold < 2 || max_gap < threshold)
		return static_cast<struct exploration_monitor*>(sp_raise(&ValueError, "invalid exploration nudge spacing"));

	self = SP_NEW(struct exploration_monitor);
	self->implementation_task = implementation_task;
	self->threshold = threshold;
	self->max_gap = max_gap;
	self->results = sp_strv_new();
	reset(self);

	return self;
}

/**
 * @brief Records one action and says when the exploration deserves a remark.
 *
 * A mutation or a successful relevant verification starts the count again.
 *
 * @param self          Monitor.
 * @param name          Tool name.
 * @param arguments     Arguments of the call, a dict.
 * @param result        Text the model read.
 * @param ok            Whether the call succeeded.
 * @param mutation      Whether a change was observed.
 * @param verification  Whether the call is a relevant verification.
 * @return An advisory when one is due, else NULL.
 */

struct exploration_advisory *exploration_monitor_observe(struct exploration_monitor *self,
							 const char *name, const sp_val *arguments,
							 const char *result, bool ok,
							 bool mutation, bool verification)
{
	struct exploration_advisory *advisory;

	if (!self->implementation_task)
		return NULL;

	if (mutation || (ok && verification)) {
		reset(self);

		return NULL;
	}

	self->actions += 1;
	self->inspections += exploration_monitor_is_inspection(name, arguments);
	self->failures += !ok;
	if (ok) {
		char *d = digest(result);

		if (sp_strv_remove(self->results, d))
			self->repeated += 1;

		sp_strv_push(self->results, d);
		if (self->results->len > EXPLORATION_MONITOR_MAX_IDENTITIES)
			sp_strv_pop(self->results, 0);
	}

	if (self->actions < self->next)
		return NULL;

	self->next = self->actions + self->gap;
	self->gap = self->gap * 2 < self->max_gap ? self->gap * 2 : self->max_gap;
	advisory = exploration_advisory_new();
	advisory->actions = self->actions;
	advisory->inspections = self->inspections;
	advisory->failures = self->failures;
	advisory->repeated_results = self->repeated;
	advisory->recent_distinct_results = (int64_t)self->results->len;

	return advisory;
}

/**
 * @brief Reports aggregate metrics only: never commands, paths or digests.
 *
 * @param self  Monitor.
 * @return A dict with the keys actions, inspections, failures,
 *         repeated_results and recent_distinct_results.
 */

sp_val *exploration_monitor_to_dict(const struct exploration_monitor *self)
{
	return spv_dict_of("actions", spv_int(self->actions),
			   "inspections", spv_int(self->inspections),
			   "failures", spv_int(self->failures),
			   "repeated_results", spv_int(self->repeated),
			   "recent_distinct_results", spv_int((int64_t)self->results->len), NULL);
}
