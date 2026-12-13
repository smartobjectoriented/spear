/* SPDX-License-Identifier: Apache-2.0 */
/* Deterministic action fingerprinting and conservative stall detection. */

#include <client/exploration/progress_monitor.h>

#include <client/harness/tool_registry.h>
#include <common/sp_fs.h>
#include <common/sp_hash.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

/** Lines per block of evidence: 59..61 and 58..63 are the same look, 1..200 and 200..400 not. */

#define BLOCK 100

/**
 * @brief Gives a command a canonical spelling.
 *
 * @param command  Shell command.
 * @return The words requoted, or the whitespace runs collapsed when the
 *         command does not lex.
 */

static char *normalise_command(const char *command)
{
	struct sp_strv *words = sp_shlex_split(command);

	if (!words) {
		sp_err_clear();

		return sp_join(" ", sp_split(command, NULL));
	}

	return sp_shlex_join(words);
}

/*
 * Programs whose whole purpose is to show a file. Reading the same file again
 * with a different one of these is the same action, not a new one.
 */

static const char *const INSPECTION_BINARIES[] = {
	"cat", "head", "tail", "od", "hexdump", "xxd", "strings", "nl", "less",
	"more", "bat", "wc", "stat", "file", "sed", "cut", "tr", "fold", "rev",
	"column",
};

/**
 * @brief Gives the program name of a command word, without its directory.
 *
 * @param word  First word of a command.
 * @return The part after the last slash.
 */

static const char *binary_name(const char *word)
{
	const char *slash = strrchr(word, '/');

	return slash ? slash + 1 : word;
}

/**
 * @brief Finds the file a read command is looking at, if that is all it does.
 *
 * What repeats across cat -A, od -c, hexdump -C of one file is the file, not
 * the spelling. grep and find are absent on purpose: searching the same file
 * for a different pattern is a different question.
 *
 * @param command  Shell command.
 * @return The first non-option argument that looks like a path; NULL when
 *         there is none or the command is not a pure read.
 */

static const char *inspected_path(const char *command)
{
	struct sp_strv *argv = sp_shlex_split(command);
	const char *binary;
	bool known = false;

	if (!argv) {
		sp_err_clear();

		return NULL;
	}

	if (!argv->len)
		return NULL;

	binary = binary_name(argv->items[0]);
	for (size_t i = 0; i < SP_ARRAY_LEN(INSPECTION_BINARIES); i++)
		known = known || sp_streq(binary, INSPECTION_BINARIES[i]);

	if (!known)
		return NULL;

	for (size_t i = 1; i < argv->len; i++) {
		const char *argument = argv->items[i];

		if (sp_startswith(argument, "-"))
			continue;

		if (strchr(argument, '/') || strchr(argument, '.'))
			return argument;
	}

	return NULL;
}

/**
 * @brief Divides rounding toward negative infinity.
 *
 * @param a  Dividend.
 * @param b  Positive divisor.
 * @return The floor of a / b.
 */

static int64_t floordiv(int64_t a, int64_t b)
{
	int64_t q = a / b;

	return (a % b != 0 && a < 0) ? q - 1 : q;
}

/**
 * @brief Lists the blocks of a file a windowed read puts in front of the model.
 *
 * Every look at a file is one action, but each window of a long file is
 * content the task had not seen, and unseen content is progress. So a
 * windowed read yields its blocks as evidence.
 *
 * @param command  Shell command.
 * @return "<path>#L<line>" per block of 100 lines, or "<path>#tail<n>" for
 *         the last lines; empty when the command is not a windowed read.
 */

struct sp_strv *progress_monitor_read_evidence(const char *command)
{
	struct sp_strv *blocks = sp_strv_new();
	const char *path = inspected_path(command);
	struct sp_strv *argv;
	const char *binary;
	bool have_start = false, have_end = false;
	int64_t start = 0, end = 0, last;

	if (!path)
		return blocks;

	argv = sp_shlex_split(command);
	if (!argv) {
		sp_err_clear();

		return blocks;
	}

	binary = binary_name(argv->items[0]);
	if (sp_streq(binary, "sed")) {
		for (size_t i = 1; i < argv->len; i++) {
			struct sp_match *found = sp_re_search_p("^(\\d+)(?:,(\\d+|\\$))?p$",
								SP_RE_A, argv->items[i]);
			const char *second;

			if (!found)
				continue;

			start = sp_to_int(sp_match_group(found, 1));
			have_start = true;
			second = sp_match_group(found, 2);
			if (!second) {
				end = start;
				have_end = true;
			} else if (!sp_streq(second, "$")) {
				end = sp_to_int(second);
				have_end = true;
			}

			break;
		}
	} else if (sp_streq(binary, "head") || sp_streq(binary, "tail")) {
		const char *count = NULL;
		int64_t n;

		for (size_t index = 1; index < argv->len; index++) {
			const char *item = argv->items[index];

			if (sp_streq(item, "-n") && index < argv->len - 1)
				count = argv->items[index + 1];
			else if (sp_re_fullmatch_p("-n?[+-]?\\d+", SP_RE_A, item))
				count = sp_lstrip_chars(item, "-n");
		}

		if (count && sp_re_fullmatch_p("[+-]?\\d+", SP_RE_A, count)) {
			n = sp_to_int(count);
			if (sp_streq(binary, "head")) {
				start = 1;
				end = n < 0 ? -n : n;
				have_start = have_end = true;
			} else if (sp_startswith(count, "+")) {
				start = sp_to_int(count + 1);
				have_start = true;
			} else {

				/*
				 * The last N lines: a window with no line numbers to block
				 * on, distinct from the head and from any numbered range.
				 */

				sp_strv_push(blocks, sp_fmt("%s#tail%lld", path,
							    (long long)(n < 0 ? -n : n)));

				return blocks;
			}
		}
	}

	if (!have_start)
		return blocks;

	last = have_end ? end : start + BLOCK;
	for (int64_t block = floordiv(start - 1, BLOCK);
	     block < floordiv((last > start ? last : start) - 1, BLOCK) + 1; block++)
		sp_strv_push(blocks, sp_fmt("%s#L%lld", path, (long long)(block * BLOCK)));

	return blocks;
}

/**
 * @brief Gives an action an identity, so the same action twice is recognisable.
 *
 * Reading one file with different programs is the same action; any other
 * command is identified by its normalised text.
 *
 * @param tool_name  Tool name.
 * @param arguments  Arguments of the call, a dict.
 * @return The fingerprint.
 */

char *progress_monitor_action_fingerprint(const char *tool_name, const sp_val *arguments)
{
	sp_val *data = spv_copy(arguments);
	const sp_val *command;

	if (!spv_is_dict(data))
		data = spv_dict();

	command = spv_get(data, "command");
	if (sp_set_has(tool_registry_command_tools(), tool_name) && spv_is_str(command)) {
		const char *looked_at = inspected_path(command->u.s);

		if (looked_at)
			return sp_fmt("bash:read:%s", looked_at);

		spv_set_str(data, "command", normalise_command(command->u.s));
	}

	return sp_cat(tool_name, ":",
		      sp_json_dumps_ex(data, SP_JSON_SORT_KEYS | SP_JSON_UNICODE | SP_JSON_COMPACT |
					     SP_JSON_DEFAULT_STR, -1),
		      NULL);
}

/**
 * @brief Allocates an empty observation.
 *
 * @return A zeroed observation.
 */

struct progress_observation *progress_observation_new(void)
{
	return SP_NEW(struct progress_observation);
}

/**
 * @brief Creates a monitor with a given stall threshold.
 *
 * @param stall_threshold  Consecutive actions without progress that make a stall.
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the threshold is below 2.
 */

static struct progress_monitor *monitor_with_threshold(int64_t stall_threshold)
{
	struct progress_monitor *self;

	if (stall_threshold < 2)
		return static_cast<struct progress_monitor*>(sp_raise(&ValueError, "stall_threshold must be at least 2"));

	self = SP_NEW(struct progress_monitor);
	self->stall_threshold = stall_threshold;
	self->last_fingerprint = NULL;
	self->without_progress = 0;
	self->evidence = sp_set_new();

	return self;
}

/**
 * @brief Reads an integer the way int() reads a decimal string.
 *
 * @param text  Text to read.
 * @param out   Receives the value.
 * @return 0 on success; -1 with a pending error on failure.
 * @exception ValueError when the text is not an integer.
 */

static int parse_int_literal(const char *text, int64_t *out)
{
	if (!sp_parse_int(text, out))
		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(text));

	return 0;
}

/**
 * @brief Creates a monitor.
 *
 * The threshold is read from SPEAR_STALL_THRESHOLD and is 8 without it.
 *
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the threshold is not a number or is below 2.
 */

struct progress_monitor *progress_monitor_new(void)
{
	int64_t threshold;

	if (parse_int_literal(sp_env_get("SPEAR_STALL_THRESHOLD", "8"), &threshold) < 0)
		return NULL;

	return monitor_with_threshold(threshold);
}

/**
 * @brief Records one action and says whether the task is getting anywhere.
 *
 * Progress is anything the task did not already have: a change, a
 * verification, or evidence it had not seen. A repeat or a fruitless action
 * accumulates; a different action that is not known to be fruitless resets.
 *
 * @param self       Monitor.
 * @param tool_name  Tool name.
 * @param arguments  Arguments of the call, a dict.
 * @param opts       Evidence and flags; NULL for the defaults.
 * @return The observation.
 */

struct progress_observation *
progress_monitor_observe_action(struct progress_monitor *self, const char *tool_name,
				const sp_val *arguments,
				const struct progress_monitor_observe_action_opts *opts)
{
	static const struct progress_monitor_observe_action_opts defaults =
		PROGRESS_MONITOR_OBSERVE_ACTION_DEFAULTS;
	struct progress_observation *observation;
	struct sp_strv *evidence = sp_strv_new();
	const sp_val *command = spv_get(arguments, "command");
	bool new_evidence = false, progress, repeated;
	char *fingerprint;

	if (!opts)
		opts = &defaults;

	/*
	 * Progress is anything the task did not already have: a change, a
	 * verification, or a path it had not read before. Repeating an action
	 * that produced any of those is not a repeat worth counting.
	 */

	fingerprint = progress_monitor_action_fingerprint(tool_name, arguments);
	if (opts->evidence)
		sp_strv_extend(evidence, opts->evidence);

	/* A windowed read of lines not yet shown is progress of its own. */

	if (opts->include_read_windows && sp_set_has(tool_registry_command_tools(), tool_name) &&
	    spv_is_str(command))
		sp_strv_extend(evidence, progress_monitor_read_evidence(command->u.s));

	for (size_t i = 0; i < evidence->len; i++)
		if (!sp_empty(evidence->items[i]) && !sp_set_has(self->evidence, evidence->items[i]))
			new_evidence = true;

	for (size_t i = 0; i < evidence->len; i++)
		if (!sp_empty(evidence->items[i]))
			sp_set_add(self->evidence, evidence->items[i]);

	progress = opts->mutation || opts->verification || new_evidence;
	repeated = sp_streq(fingerprint, self->last_fingerprint) && !progress;

	/*
	 * A repeat with nothing gained accumulates; a different action that
	 * gained something resets it. Between the two, a different action
	 * returning a result the turn had already been given: the caller
	 * compares results and says so through fruitless.
	 */

	if (progress)
		self->without_progress = 0;
	else if (repeated || opts->fruitless)
		self->without_progress += 1;
	else
		self->without_progress = 0;

	self->last_fingerprint = fingerprint;
	observation = progress_observation_new();
	observation->fingerprint = fingerprint;
	observation->repeated = repeated;
	observation->consecutive_without_progress = self->without_progress;
	observation->stalled = self->without_progress >= self->stall_threshold - 1;

	return observation;
}

/**
 * @brief Records an action by the novelty of its output, not its spelling.
 *
 * A successful new nonempty result is evidence of exploration; repeated
 * output, empty output and failures are not progress.
 *
 * @param self          Monitor.
 * @param tool_name     Tool name.
 * @param arguments     Arguments of the call, a dict.
 * @param result        Text the model read; NULL reads as "".
 * @param ok            Whether the call succeeded.
 * @param mutation      Whether a change was observed.
 * @param verification  Whether the call is a relevant verification.
 * @return The observation.
 */

struct progress_observation *
progress_monitor_observe_core_result(struct progress_monitor *self, const char *tool_name,
				     const sp_val *arguments, const char *result, bool ok,
				     bool mutation, bool verification)
{
	struct progress_monitor_observe_action_opts opts = { 0 };
	char *body = sp_strip(result ? result : "");
	struct sp_strv *evidence = sp_strv_new();

	if (ok && !sp_empty(body))
		sp_strv_push(evidence, sp_cat("core-result:", sp_sha256_hex(body), NULL));

	opts.evidence = evidence;
	opts.mutation = mutation;
	opts.verification = verification;
	opts.fruitless = !evidence->len || sp_set_has(self->evidence, evidence->items[0]);
	opts.include_read_windows = false;

	return progress_monitor_observe_action(self, tool_name, arguments, &opts);
}

/**
 * @brief Records progress made outside an action.
 *
 * @param self      Monitor.
 * @param evidence  What was gained; NULL or "" only resets the count.
 */

void progress_monitor_record_progress(struct progress_monitor *self, const char *evidence)
{
	if (!sp_empty(evidence))
		sp_set_add(self->evidence, evidence);

	self->without_progress = 0;
}

/**
 * @brief Gives the number of consecutive actions without progress.
 *
 * @param self  Monitor.
 * @return The count.
 */

int64_t progress_monitor_consecutive_without_progress(const struct progress_monitor *self)
{
	return self->without_progress;
}

/**
 * @brief Renders the monitor state for a session snapshot.
 *
 * @param self  Monitor.
 * @return A dict with the keys schema_version, stall_threshold,
 *         last_fingerprint, without_progress and evidence (sorted).
 */

sp_val *progress_monitor_to_dict(const struct progress_monitor *self)
{
	return spv_dict_of("schema_version", spv_int(1),
			   "stall_threshold", spv_int(self->stall_threshold),
			   "last_fingerprint",
			   self->last_fingerprint ? spv_str(self->last_fingerprint) : NULL,
			   "without_progress", spv_int(self->without_progress),
			   "evidence", spv_from_strv(sp_set_sorted(self->evidence)), NULL);
}

/**
 * @brief Converts a stored threshold the way int() converts a value.
 *
 * @param value  Stored value.
 * @param out    Receives the integer.
 * @return 0 on success; -1 with a pending error on failure.
 * @exception ValueError when a string is not an integer.
 * @exception TypeError when the value is neither a number nor a string.
 */

static int threshold_value(const sp_val *value, int64_t *out)
{
	switch (spv_kind(value)) {
	case SPV_BOOL:
		*out = value->u.b;

		return 0;
	case SPV_INT:
		*out = value->u.i;

		return 0;
	case SPV_FLOAT:
		*out = (int64_t)value->u.f;

		return 0;
	case SPV_STR:
		return parse_int_literal(value->u.s, out);
	default:
		return SP_RAISE_INT(&TypeError, "int() argument must be a string, a bytes-like "
				    "object or a real number, not '%s'",
				    spv_is_none(value) ? "NoneType" :
				    spv_is_list(value) ? "list" : "dict");
	}
}

/**
 * @brief Restores a monitor from a session snapshot.
 *
 * @param raw  State written by progress_monitor_to_dict().
 * @return The monitor; NULL with a pending error on failure.
 * @exception ValueError when the state is not a version-1 dict or a field is
 *            of the wrong kind.
 */

struct progress_monitor *progress_monitor_from_dict(const sp_val *raw)
{
	struct progress_monitor *monitor;
	const sp_val *last, *count, *evidence, *item;
	int64_t threshold;

	if (!spv_is_dict(raw) || !spv_is_number(spv_get(raw, "schema_version")) ||
	    spv_as_float(spv_get(raw, "schema_version"), 0) != 1)
		return static_cast<struct progress_monitor*>(sp_raise(&ValueError, "unsupported progress monitor state"));
	if (threshold_value(spv_has(raw, "stall_threshold") ? spv_get(raw, "stall_threshold") :
			    spv_int(4), &threshold) < 0)
		return NULL;

	monitor = monitor_with_threshold(threshold);
	if (!monitor)
		return NULL;

	last = spv_get(raw, "last_fingerprint");
	if (last && !spv_is_str(last))
		return static_cast<struct progress_monitor*>(sp_raise(&ValueError, "invalid last action fingerprint"));

	count = spv_has(raw, "without_progress") ? spv_get(raw, "without_progress") : spv_int(0);
	evidence = spv_has(raw, "evidence") ? spv_get(raw, "evidence") : spv_list();
	if (!(spv_is_int(count) || spv_is_bool(count)) || spv_as_int(count, 0) < 0)
		return static_cast<struct progress_monitor*>(sp_raise(&ValueError, "invalid progress count"));

	if (!spv_is_list(evidence))
		return static_cast<struct progress_monitor*>(sp_raise(&ValueError, "invalid progress evidence"));

	SPV_LIST_FOREACH(evidence, item)
		if (!spv_is_str(item))
			return static_cast<struct progress_monitor*>(sp_raise(&ValueError, "invalid progress evidence"));

	monitor->last_fingerprint = last ? last->u.s : NULL;
	monitor->without_progress = spv_is_bool(count) ? count->u.b : count->u.i;
	monitor->evidence = sp_set_from_strv(spv_to_strv(evidence));

	return monitor;
}
