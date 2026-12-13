/* SPDX-License-Identifier: Apache-2.0 */
/* Advisory exploration monitor; it never changes authorization or verdicts. */

#include "exploration/exploration_monitor.h"

#include "sp_hash.h"
#include "sp_shlex.h"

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

struct exploration_advisory *exploration_advisory_new(void)
{
	return SP_NEW(struct exploration_advisory);
}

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

struct exploration_monitor *exploration_monitor_new(bool implementation_task, int64_t threshold,
						    int64_t max_gap)
{
	struct exploration_monitor *self;

	if (threshold < 2 || max_gap < threshold)
		return sp_raise(&ValueError, "invalid exploration nudge spacing");

	self = SP_NEW(struct exploration_monitor);
	self->implementation_task = implementation_task;
	self->threshold = threshold;
	self->max_gap = max_gap;
	self->results = sp_strv_new();
	reset(self);

	return self;
}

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

sp_val *exploration_monitor_to_dict(const struct exploration_monitor *self)
{
	return spv_dict_of("actions", spv_int(self->actions),
			   "inspections", spv_int(self->inspections),
			   "failures", spv_int(self->failures),
			   "repeated_results", spv_int(self->repeated),
			   "recent_distinct_results", spv_int((int64_t)self->results->len), NULL);
}
