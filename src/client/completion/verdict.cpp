/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * The evidence plane of a coding turn: canonical log, verdict, final answer.
 *
 * The agent core decides when it has answered; it does not decide whether the
 * answer is true. That is decided here, from what the turn's tools actually
 * did: the structured evidence of each call, its compact text for the
 * transcript, the verdict over the whole turn, and the answer qualified by
 * that verdict so that it cannot say one thing while the verdict says another.
 */

#include <client/completion/verdict.h>

#include <client/agent/host.h>
#include <client/evidence/agent_verification.h>
#include <client/evidence/project_build.h>
#include <client/evidence/verification.h>
#include <client/harness/safeguards/command_policy.h>
#include <common/sp_fs.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>
#include <client/task/classification/request_scope.h>

/*
 * A path whose change is a build's side effect: the control plane's generated
 * trees and the usual tool caches.
 */

#define GENERATED "(?:^|/)(?:build/tmp|generated|__pycache__|node_modules|\\.git)(?:/|$)"

/*
 * A lone & ends a list and runs it in the background; the & of 2>&1, &> and
 * |& is a redirection.
 */

#define SEPARATOR "(&&|\\|\\||(?<![&>|])&(?![&>])|[;|\\n])"

#define FAILURE                                                                    \
	"\\bERROR\\b|\\berror:|\\bFAILED\\b|\\bfailed\\b|returned non-zero|"        \
	"No rule to make target|command not found|Traceback"

#define UNNAMEABLE "[$`*?\\[{~]"

#define CWD_MOVER "\\b(?:cd|pushd|popd)\\b"

/*
 * The words that make a stage's running conditional or repeated. A cd inside
 * one of them is entered, or not, at run time, and the parse cannot say
 * which. A word that appears in an argument counts too, which is the safe
 * direction: the observation goes inconclusive, never wrong.
 */

#define SHELL_STRUCTURE "\\b(?:if|then|elif|else|fi|for|while|until|do|done|case|esac)\\b"

/*
 * A sentence that states the change works, is done or was checked, without
 * hedging. Matched per sentence; negations and conditionals are left alone.
 */

#define CLAIM                                                                          \
	"\\b(verified|verifies|confirm(?:ed|s)?|correct(?:ly)?|complete[ds]?|"          \
	"works?|working|successful(?:ly)?|succeed(?:ed|s)?|ensures?|guarantees?|"       \
	"always (?:be )?(?:present|there|available|recreated|created)|"                 \
	"will (?:always|now) |surviv(?:es?|ed|ing)|persist(?:s|ed|ing|ent)?|"           \
	"(?:automatically|always) (?:re)?created|"                                      \
	"recreated (?:automatically|on every|every|each|after))\\b|\xE2\x9C\x93|\xE2\x9C\x94"

#define HEDGE                                                                          \
	"\\b(not|n't|unverified|untested|should|may|might|could|would|expected|"        \
	"if |once |assuming|likely|unless|cannot|could not|unable)\\b"

#define SENTENCE "(?<=[.!?])\\s+(?=[A-Z0-9`*(\\[])|\\n"

#define CHECK_MARK "\xE2\x9C\x93"
#define HEAVY_CHECK_MARK "\xE2\x9C\x94"

/**
 * @brief One stage of a shell command: its words and the separator after it.
 */

struct stage {
	Strv *argv; /**< Never empty. */
	const char *after;    /**< The separator that follows, "" for the last stage. */
};

/**
 * @brief What a final answer may claim, and the checks that would show it.
 *
 * Each entry of needs is a NULL-terminated list of the kinds that answer for
 * one step; the steps must have passed in the final source epoch, in order.
 */

struct claim {
	const char *name;
	const char *pattern;
	size_t n_needs;
	const char *needs[3][3];
};

static const struct claim CLAIMS[] = {
	{ "survives a clean and rebuild",
	  "surviv|persist|after (?:a |the |each |every )?clean|"
	  "clean(?:/| and | \\+ |-and-)(?:re)?build|"
	  "always (?:be )?(?:present|there|available|recreated|created)|"
	  "recreated (?:automatically|on every|every|each|after)",
	  3, { { "clean", "clean+build", NULL }, { "build", "clean+build", NULL }, { "check", NULL } } },
	{ "builds",
	  "\\bbuild(?:s|ing)? (?:succeed|pass|work|complete|clean)|"
	  "\\bbuilt successfully|\\bcompiles\\b",
	  1, { { "build", "clean+build", NULL } } },
	{ "tests pass", "\\btests? (?:now )?pass", 1, { { "test", NULL } } },
};

#define N_CLAIMS (sizeof(CLAIMS) / sizeof(CLAIMS[0]))

/**
 * @brief The tools whose call writes a file: "patch" and "write_file".
 *
 * @return The names, in declaration order; never NULL.
 */

const Strv *Verdict::write_tools()
{
	static Strv *tools;

	if (!tools)
		tools = Strv::of("patch", "write_file", NULL);

	return tools;
}

/**
 * @brief Allocates a verdict with an empty state, no changed file and no reason.
 *
 * @return The verdict, for the caller to fill.
 */

Verdict *Verdict::create()
{
	Verdict *self = SP_NEW(Verdict);

	self->state = "";
	self->changed = Strv::create();
	self->reason = "";

	return self;
}

/**
 * @brief Allocates an evidence record with the defaults.
 *
 * The name is empty, nothing changed, there is no command, no exit status and
 * no observation of what was written.
 *
 * @return The record, for the caller to fill.
 */

VerdictEvidence *VerdictEvidence::create()
{
	VerdictEvidence *self = SP_NEW(VerdictEvidence);

	self->name = "";
	self->changed = Strv::create();
	self->output = "";
	self->failed_effect = "";

	return self;
}

/**
 * @brief Applies the caller's label to a path, or keeps it as it is.
 *
 * @param label  The label function; NULL keeps the path.
 * @param ctx    Context of label.
 * @param path   The path.
 * @return The label.
 */

static const char *apply_label(verdict_label_fn label, void *ctx, const char *path)
{
	return label ? label(ctx, path) : path;
}

/**
 * @brief Reads a value as an int the way int() does for the values JSON holds.
 *
 * @param value  An int, a bool, a float or a string of digits.
 * @param out    Receives the int.
 * @return 0, or -1 with a pending error.
 * @exception ValueError for a string that is not an integer.
 * @exception TypeError for any other kind of value.
 */

static int to_int(const sp_val *value, int64_t *out)
{
	const char *text;

	if (spv_is_bool(value) || spv_is_int(value)) {
		*out = spv_as_int(value, 0);

		return 0;
	}

	if (spv_is_float(value)) {
		*out = (int64_t)spv_as_float(value, 0);

		return 0;
	}

	if (spv_is_str(value)) {
		text = sp_strip(spv_as_str(value));

		if (sp_parse_int(text, out))
			return 0;

		return SP_RAISE_INT(&ValueError, "invalid literal for int() with base 10: %s",
				    sp_repr(spv_as_str(value)));
	}

	return SP_RAISE_INT(&TypeError,
			    "int() argument must be a string, a bytes-like object or a real number");
}

/**
 * @brief Reads a JSON document as a dict.
 *
 * @param text  The document.
 * @return The dict; NULL, with no pending error, when the text is not JSON or
 *         not an object.
 */

static sp_val *json_dict(const char *text)
{
	sp_val *data = sp_json_loads(text);

	if (sp_err()) {
		sp_err_clear();

		return NULL;
	}

	return spv_is_dict(data) ? data : NULL;
}

/**
 * @brief Reads one tool record as evidence.
 *
 * Taken from the record's own fields and metadata, never from a rendering of
 * it.
 *
 * @param record  The record the host was given after the call.
 * @param label   Names each path; NULL keeps the paths as they are.
 * @param ctx     Context of label.
 * @return The evidence; NULL with a pending error on failure.
 * @exception ValueError when the metadata's "written" entry is not a list of
 *            (stage, path) pairs.
 */

VerdictEvidence *Verdict::evidence(const ToolRecord *record, verdict_label_fn label,
					   void *ctx)
{
	VerdictEvidence *ev = VerdictEvidence::create();
	const sp_val *meta = record->metadata;
	const sp_val *effect_val = spv_get(meta, "mutation_effect");
	const char *effect = spv_truthy(effect_val) ? spv_to_str(effect_val) : "";
	const sp_val *seen, *pair;
	struct verdict_write_target *target;
	const char *path;
	sp_val *data;
	size_t i;

	ev->name = record->name;

	if (((Verdict::write_tools())->contains(record->name) ||
	     sp_streq(record->name, "delete_file")) && !record->refused) {
		for (i = 0; record->changed_paths && i < record->changed_paths->len; i++)
			ev->changed->push(
				     apply_label(label, ctx, record->changed_paths->items[i]));

		if (sp_streq(effect, "noop")) {
			/*
			 * Nothing was observed to change: the call may have run,
			 * but the evidence plane counts no file.
			 */

			ev->changed = Strv::create();
		} else if (!sp_empty(effect) && !sp_streq(effect, "changed")) {
			ev->failed_effect = effect;

			/*
			 * The observed change is kept even where the mutation is
			 * a failure: the tree moved, and every check after it
			 * speaks to the moved tree.
			 */

			if (spv_truthy(spv_get(meta, "mutation_observed"))) {
				seen = spv_get(meta, "mutation_path");
				path = spv_truthy(seen) ? spv_to_str(seen) : "";

				if (!sp_empty(path) &&
				    !ev->changed->contains(apply_label(label, ctx, path)))
					ev->changed->push(apply_label(label, ctx, path));
			}
		}
	}

	if (spv_truthy(spv_get(meta, "mutation_recovery_failed")) && sp_empty(ev->failed_effect))
		ev->failed_effect = "recovery_failed";

	if (sp_streq(record->name, "terminal")) {
		data = json_dict(record->result);

		if (data && spv_truthy(spv_get(data, "output")))
			ev->output = sp_cpslice(spv_to_str(spv_get(data, "output")), -2000, SP_END);

		seen = spv_get(meta, "written");

		if (seen) {
			ev->written = Vec::create();

			if (!spv_is_list(seen))
				return static_cast<VerdictEvidence*>(sp_raise(&TypeError, "'written' is not iterable"));

			SPV_LIST_FOREACH(seen, pair) {
				if (!spv_is_list(pair) || spv_len(pair) != 2)
					return static_cast<VerdictEvidence*>(sp_raise(&ValueError,
							"not enough values to unpack (expected 2)"));

				target = SP_NEW(struct verdict_write_target);

				if (to_int(spv_at(pair, 0), &target->stage) < 0)
					return NULL;

				target->path = apply_label(label, ctx, spv_to_str(spv_at(pair, 1)));
				ev->written->push(target);
			}
		}
	}

	ev->command = record->command;
	ev->exit_code = record->exit_code;
	ev->refused = record->refused;
	ev->timed_out = record->timed_out;

	return ev;
}

/**
 * @brief Every file the turn changed, in the order it first changed.
 *
 * @param log  The turn's VerdictEvidence, in call order.
 * @return The files, each once.
 */

Strv *Verdict::changed_files(const Vec *log)
{
	Strv *files = Strv::create();
	const VerdictEvidence *item;
	size_t i, j;

	for (i = 0; log && i < log->len; i++) {
		item = static_cast<const VerdictEvidence*>(log->items[i]);

		for (j = 0; item->changed && j < item->changed->len; j++) {
			if (!files->contains(item->changed->items[j]))
				files->push(item->changed->items[j]);
		}
	}

	return files;
}

/**
 * @brief Tells whether a path's change is a build's side effect, not a source change.
 *
 * Covers the control plane's generated trees and the usual tool caches.
 *
 * @param path  A path, relative or absolute.
 * @return true for a generated path.
 */

bool Verdict::generated_path(const char *path)
{
	return Re::search_p(GENERATED, 0, path) != NULL;
}

/**
 * @brief Allocates a check with empty strings, not passed, epoch and index 0.
 *
 * @return The check, for the caller to fill.
 */

Check *Check::create()
{
	Check *self = SP_NEW(Check);

	self->command = "";
	self->kind = "";
	self->stage = "";

	return self;
}

/**
 * @brief Builds a check with all its fields.
 *
 * @param command  The whole command.
 * @param kind     What it validates.
 * @param passed   Whether it is shown to have succeeded.
 * @param epoch    The source epoch it ran in.
 * @param index    The call it belongs to.
 * @param stage    The stage's own words, or "".
 * @return The check.
 */

static Check *check_of(const char *command, const char *kind, bool passed, int64_t epoch,
			      int64_t index, const char *stage)
{
	Check *self = Check::create();

	self->command = command;
	self->kind = kind;
	self->passed = passed;
	self->epoch = epoch;
	self->index = index;
	self->stage = stage;

	return self;
}

/**
 * @brief Compares two checks field by field.
 *
 * @param a  A check.
 * @param b  Another one.
 * @return true when every field is equal.
 */

static bool check_eq(const Check *a, const Check *b)
{
	return sp_streq(a->command, b->command) && sp_streq(a->kind, b->kind) &&
	       a->passed == b->passed && a->epoch == b->epoch && a->index == b->index &&
	       sp_streq(a->stage, b->stage);
}

/**
 * @brief Splits a command into its stages, each with the separator after it.
 *
 * A here-document body is the data a stage reads, not stages of its own:
 * read as commands, its lines would name files and checks that never ran.
 * Leading shell keywords and variable assignments are not the stage's
 * program and are dropped.
 *
 * @param command  The shell command.
 * @return struct stage *, in order; stages left with no word are skipped.
 */

static Vec *stages_of(const char *command)
{
	Vec *stages = Vec::create();
	const Set *keywords = RequestScope::shell_keywords();
	Strv *parts, *argv;
	struct stage *stage;
	size_t index, skip;

	command = CommandPolicy::strip_heredoc_bodies(command);
	parts = Re::split_p(SEPARATOR, 0, sp_replace(command, "\\;", "+"), 0);

	for (index = 0; index < parts->len; index += 2) {
		argv = sp_shlex_split(parts->items[index]);

		if (!argv) {
			sp_err_clear();
			argv = sp_split(parts->items[index], NULL);
		}

		for (skip = 0; skip < argv->len; skip++) {
			if (!Set::has(keywords, argv->items[skip]) &&
			    !Re::match_p("^[A-Za-z_][A-Za-z0-9_]*=", 0, argv->items[skip]))
				break;
		}

		argv = Strv::slice(argv, skip, SP_END);

		if (!argv->len)
			continue;

		stage = SP_NEW(struct stage);
		stage->argv = argv;
		stage->after = index + 1 < parts->len ? sp_or(parts->items[index + 1], "") : "";
		stages->push(stage);
	}

	return stages;
}

/**
 * @brief Tells, per stage, whether it runs in the background.
 *
 * `a && b &` sends the whole list there: its exit status is the shell's 0,
 * not the commands'.
 *
 * @param stages  struct stage *, in order.
 * @param flags   Receives one flag per stage; sized by the caller.
 * @return true when any stage runs in the background.
 */

static bool backgrounded(const Vec *stages, bool *flags)
{
	const struct stage *stage;
	size_t i, j, group = 0;
	bool any = false;

	for (i = 0; i < stages->len; i++) {
		stage = static_cast<const struct stage*>(stages->items[i]);
		flags[i] = false;

		if (sp_streq(stage->after, ";") || sp_streq(stage->after, "\n") ||
		    sp_streq(stage->after, "&") || sp_streq(stage->after, "")) {
			for (j = group; j <= i; j++)
				flags[j] = sp_streq(stage->after, "&");

			group = i + 1;
		}
	}

	for (i = 0; i < stages->len; i++)
		any = any || flags[i];

	return any;
}

/**
 * @brief Names a written path the way the tree names it.
 *
 * @param path  A written path.
 * @param root  The tree's root; "" when unknown.
 * @return The path relative to the root, the path itself when relative, or
 *         NULL when it is outside the tree.
 */

static const char *in_tree(const char *path, const char *root)
{
	char *base;

	if (!sp_startswith(path, "/"))
		return path;

	if (!sp_empty(root)) {
		base = sp_rstrip_chars(root, "/");

		if (sp_streq(path, root) || sp_startswith(path, sp_cat(base, "/", NULL)))
			return sp_slice(path, (int64_t)strlen(base) + 1, SP_END);
	}

	return NULL;
}

/**
 * @brief Names the files a command's stages write, each at the last stage that names it.
 *
 * Each path is absolute, resolved from where its stage runs. The last stage
 * is the cautious one: a write seen after the command is placed after every
 * check that ran before that stage. A directory change the parse cannot
 * resolve to where the shell goes leaves the whole observation inconclusive:
 * one inside a conditional or a loop, one that may fail and still let the
 * next stage run, and one whose operand walks ".." through a symlink.
 *
 * @param command  The shell command.
 * @param cwd      Directory the command starts in; NULL or "" when unknown.
 * @return A vector of struct verdict_write_target, possibly empty; NULL, with
 *         no pending error, when a destination cannot be named or more than
 *         VERDICT_WATCHED_TARGETS are. NULL with a pending error when a
 *         symbolic link on the way could not be read.
 * @exception OSError when a symbolic link cannot be read.
 */

Vec *Verdict::write_targets(const char *command, const char *cwd)
{
	char *stripped = CommandPolicy::strip_heredoc_bodies(command);
	Map *found = Map::create();
	Vec *stages, *result;
	Strv *operands, *named;
	struct verdict_write_target *entry;
	const struct stage *stage;
	const char *where = sp_empty(cwd) ? NULL : cwd;
	const char *head, *target, *path;
	char *entered, *real;
	int64_t *at;
	size_t position, i;

	/*
	 * A cd whose entry is not decided here is not followed. Matched in the
	 * text, not only as a stage head: `case x in x) cd sub;;` parses as a
	 * stage headed `case`, and its cd is one the shell decides at run time.
	 */

	if (Re::search_p(CWD_MOVER, 0, stripped) && Re::search_p(SHELL_STRUCTURE, 0, stripped))
		return NULL;

	stages = stages_of(command);

	for (position = 0; position < stages->len; position++) {
		stage = static_cast<const struct stage*>(stages->items[position]);
		head = stage->argv->items[0];

		if (sp_startswith(head, "(") || sp_startswith(head, "{"))
			return NULL;

		if (sp_streq(head, "cd") || sp_streq(head, "pushd") || sp_streq(head, "popd")) {
			operands = Strv::create();

			for (i = 1; i < stage->argv->len; i++) {
				if (!sp_startswith(stage->argv->items[i], "-"))
					operands->push(stage->argv->items[i]);
			}

			target = operands->len && !sp_streq(head, "popd")
					 ? operands->items[operands->len - 1] : NULL;

			if (!(!sp_empty(where) && !sp_empty(target) &&
			      (sp_streq(stage->after, "&&") || sp_streq(stage->after, "")) &&
			      !Re::search_p(UNNAMEABLE, 0, target))) {
				where = NULL;
				continue;
			}

			entered = sp_path_normpath(sp_path_join(where, target, NULL));

			/*
			 * `..` lands where the shell's path resolution puts it:
			 * through a symlink, at the parent of the link's target,
			 * not the parent the text names.
			 */

			if (sp_split(target, "/")->contains("..")) {
				real = sp_path_realpath(sp_path_join(where, target, NULL));

				if (!real)
					return NULL;

				if (!sp_streq(real, entered))
					return NULL;
			}

			where = entered;
			continue;
		}

		named = RequestScope::shell_destinations(stage->argv);

		for (i = 0; named && i < named->len; i++) {
			path = named->items[i];

			if (Re::search_p(UNNAMEABLE, 0, path) ||
			    (!sp_startswith(path, "/") && sp_empty(where)))
				return NULL;

			at = SP_NEW(int64_t);
			*at = (int64_t)position;
			found->set(sp_path_normpath(sp_path_join(sp_empty(where) ? "/" : where,
									path, NULL)), at);
		}
	}

	if (Map::get_len(found) > VERDICT_WATCHED_TARGETS)
		return NULL;

	result = Vec::create();

	for (i = 0; i < found->len; i++) {
		entry = SP_NEW(struct verdict_write_target);
		entry->path = found->entries[i].key;
		entry->stage = *(int64_t *)found->entries[i].value;
		result->push(entry);
	}

	return result;
}

static bool has_any(const Strv *args, ...) __attribute__((sentinel));

/**
 * @brief Tells whether any of the flags given is set.
 *
 * @param args  The words.
 * @param ...   Flags to look for, ended by NULL.
 * @return true when one of the flags is among the words.
 */

static bool has_any(const Strv *args, ...)
{
	const char *flag;
	bool found = false;
	va_list ap;

	va_start(ap, args);

	while ((flag = va_arg(ap, const char *)))
		found = found || args->contains(flag);

	va_end(ap);

	return found;
}

/**
 * @brief The last component of a program path, as a path object names it.
 *
 * @param path  The program as written.
 * @return Its name: trailing slashes ignored, "" for "." or "/".
 */

static const char *program_name(const char *path)
{
	char *trimmed = sp_rstrip_chars(path, "/");
	ssize_t slash = sp_rfind(trimmed, "/");
	char *name = slash < 0 ? trimmed : sp_slice(trimmed, slash + 1, SP_END);

	return sp_streq(name, ".") ? "" : name;
}

/**
 * @brief Says what one stage validates, if anything.
 *
 * @param argv  The stage's words, program first.
 * @return "build", "clean", "clean+build", "task", "test", "syntax" or
 *         "check"; NULL for a stage that validates nothing.
 */

static const char *kind_of(const Strv *argv)
{
	static const char *const checkers[] = { "ls", "readlink", "test", "[", "stat", "file",
						 "realpath", NULL };
	const char *binary = program_name(argv->items[0]);
	Strv *args = Strv::slice(argv, 1, SP_END);
	Strv *targets, *head2;
	const char *task = NULL;
	bool all_clean;
	ssize_t at;
	size_t i;

	if (sp_streq(binary, "bitbake")) {
		/* -g, -e, -p and friends inspect the build without running it. */

		if (has_any(args, "-g", "-e", "-p", "-n", "-s", "-h", "--help", "--version",
			    "--dry-run", "--show-versions", NULL))
			return NULL;

		at = Strv::index(Strv::slice(args, 0, -1), "-c");

		if (at >= 0)
			task = args->items[at + 1];

		task = !sp_empty(task) ? sp_removeprefix(task, "do_") : NULL;

		if (task && (sp_streq(task, "clean") || sp_streq(task, "cleanall") ||
			     sp_streq(task, "cleansstate")))
			return "clean";

		return !sp_empty(task) && !sp_streq(task, "build") && !sp_streq(task, "compile")
			       ? "task" : "build";
	}

	if (sp_streq(binary, "build.sh")) {
		targets = Strv::create();

		for (i = 0; i < args->len; i++) {
			if (!sp_startswith(args->items[i], "-"))
				targets->push(args->items[i]);
		}

		if (!targets->len || has_any(args, "-h", "-l", NULL))
			return NULL;

		return args->contains("-c") ? "clean+build" : "build";
	}

	if (sp_streq(binary, "make") || sp_streq(binary, "ninja")) {
		targets = Strv::create();

		for (i = 0; i < args->len; i++) {
			if (!sp_startswith(args->items[i], "-") && !sp_contains(args->items[i], "="))
				targets->push(args->items[i]);
		}

		all_clean = targets->len > 0;

		for (i = 0; i < targets->len; i++) {
			if (!sp_streq(targets->items[i], "clean") &&
			    !sp_streq(targets->items[i], "distclean") &&
			    !sp_streq(targets->items[i], "mrproper"))
				all_clean = false;
		}

		if (all_clean)
			return "clean";

		if (targets->contains("test") || targets->contains("check"))
			return "test";

		return "build";
	}

	head2 = Strv::slice(args, 0, 2);

	if (sp_streq(binary, "pytest") || sp_streq(binary, "ctest") ||
	    Strv::eq(head2, Strv::of("-m", "unittest", NULL)) ||
	    Strv::eq(head2, Strv::of("-m", "pytest", NULL)))
		return "test";

	if (((sp_streq(binary, "bash") || sp_streq(binary, "sh")) && args->contains("-n")) ||
	    args->contains("py_compile"))
		return "syntax";

	for (i = 0; checkers[i]; i++) {
		if (sp_streq(binary, checkers[i]))
			return "check";
	}

	return NULL;
}

/**
 * @brief Tells whether a category of the verification policy verifies a change.
 *
 * @param category  The category.
 * @return true for one of the verifying categories.
 */

static bool verifying(enum verification_category category)
{
	return Set::has(agent_verification_verifying(), verification_category_str(category));
}

/**
 * @brief Tells whether a changed path is generated, through the caller's test.
 *
 * @param generated  The caller's test; NULL uses Verdict::generated_path().
 * @param ctx        Context of generated.
 * @param path       The path.
 * @return true for a build's output.
 */

static bool is_generated(verdict_generated_fn generated, void *ctx, const char *path)
{
	return generated ? generated(ctx, path) : Verdict::generated_path(path);
}

/**
 * @brief Walks the log into its source epochs, its checks and its changed source files.
 *
 * A check proves the state the tree was in when it ran, and no later one:
 * every successful change to delivered source opens a new source epoch. A
 * refused call changes nothing. A command's own writes move the epoch at the
 * stage that makes them, so an edit followed by a build in one command is
 * validated by it, and a build followed by an edit is not.
 *
 * @param log        The turn's VerdictEvidence, in call order.
 * @param generated  Tells build outputs from source; NULL uses Verdict::generated_path().
 * @param ctx        Context of generated.
 * @param root       The tree's root, to tell writes inside it; NULL or "" when unknown.
 * @param epoch      Receives the final source epoch; may be NULL.
 * @param checks     Receives the Check found, in order; may be NULL.
 * @param changed    Receives the source files changed, each once; may be NULL.
 * @return 0.
 */

int Verdict::timeline(const Vec *log, verdict_generated_fn generated, void *ctx,
		      const char *root, int64_t *epoch_out, Vec **checks_out,
		      Strv **changed_out)
{
	VerificationPolicy *policy = VerificationPolicy::create(NULL);
	Vec *checks = Vec::create(), *stages;
	Strv *changed = Strv::create(), *sources, *named, *writes;
	const VerdictEvidence *item;
	const struct verdict_write_target *target;
	const struct stage *stage;
	const Check *check;
	const char *kind, *path, *output;
	int64_t epoch = 0;
	bool ran, masked, passed, any_bg, covered;
	bool *background;
	size_t index, position, i;

	for (index = 0; log && index < log->len; index++) {
		item = static_cast<const VerdictEvidence*>(log->items[index]);

		if (item->refused)
			continue;

		sources = Strv::create();

		for (i = 0; item->changed && i < item->changed->len; i++) {
			if (!is_generated(generated, ctx, item->changed->items[i]))
				sources->push(item->changed->items[i]);
		}

		if (sources->len) {
			epoch++;
			changed->extend(sources);
			continue;
		}

		if (!sp_streq(item->name, "terminal") || sp_empty(item->command))
			continue;

		stages = stages_of(item->command);
		background = static_cast<bool*>(sp_alloc(sizeof(bool) * (stages->len + 1)));
		any_bg = backgrounded(stages, background);
		ran = !item->timed_out && spv_is_int(item->exit_code) &&
		      spv_as_int(item->exit_code, -1) == 0;
		masked = false;
		output = sp_or(item->output, "");

		for (position = 0; position < stages->len; position++) {
			stage = static_cast<const struct stage*>(stages->items[position]);

			/*
			 * What the harness saw change stands for what the words
			 * say: a refused write, a stage skipped after a failed &&,
			 * a write the sandbox kept off the tree all name a file
			 * and change nothing.
			 */

			if (!item->written) {
				named = RequestScope::shell_destinations(stage->argv);
			} else {
				named = Strv::create();

				for (i = 0; i < item->written->len; i++) {
					target = static_cast<const struct verdict_write_target*>(item->written->items[i]);

					if (target->stage == (int64_t)position)
						named->push(target->path);
				}
			}

			writes = Strv::create();

			for (i = 0; named && i < named->len; i++) {
				path = in_tree(named->items[i], sp_or(root, ""));

				if (!sp_empty(path) && !is_generated(generated, ctx, path))
					writes->push(path);
			}

			if (writes->len) {
				epoch++;
				changed->extend(writes);
			}

			kind = kind_of(stage->argv);

			/* Sent to the background, a stage returns before it has run. */

			if (!kind || background[position])
				continue;

			/*
			 * Piped into a filter, a stage's exit status is the
			 * filter's; what the output says is then all there is.
			 */

			if (sp_streq(stage->after, "|") && !sp_contains(item->command, "pipefail"))
				masked = true;

			passed = ran && !(masked && Re::search_p(FAILURE, 0, output));

			if (sp_streq(kind, "check"))
				passed = passed && !Re::search_p("No such file|cannot access", 0,
								   output);

			checks->push(check_of(item->command, kind, passed, epoch,
						     (int64_t)index, sp_join(" ", stage->argv)));
		}

		/*
		 * What the verification policy counts as a check and no stage
		 * kind names (running the program just changed, a linter) still
		 * counts, as a run of the tree as it stands after the command.
		 */

		covered = false;

		for (i = 0; i < checks->len; i++) {
			check = static_cast<const Check*>(checks->items[i]);

			if (check->index == (int64_t)index && !sp_streq(check->kind, "check"))
				covered = true;
		}

		if (!any_bg && !covered &&
		    verifying(policy->classify_command(CommandPolicy::strip_heredoc_bodies(item->command), false,
			    changed, NULL))) {
			passed = ran && !(masked && Re::search_p(FAILURE, 0, output));
			checks->push(check_of(item->command, "run", passed, epoch,
						     (int64_t)index, ""));
		}
	}

	if (epoch_out)
		*epoch_out = epoch;

	if (checks_out)
		*checks_out = checks;

	if (changed_out)
		*changed_out = Strv::unique(changed);

	return 0;
}

/**
 * @brief Splits an answer into its non-blank sentences.
 *
 * @param answer  The answer; NULL reads as "".
 * @return The sentences.
 */

static Strv *sentences_of(const char *answer)
{
	Strv *parts = Re::split_p(SENTENCE, 0, sp_or(answer, ""), 0);
	Strv *sentences = Strv::create();
	size_t i;

	for (i = 0; i < parts->len; i++) {
		if (!sp_empty(sp_strip(parts->items[i])))
			sentences->push(parts->items[i]);
	}

	return sentences;
}

/**
 * @brief Lists what a final answer claims; a hedged sentence claims nothing.
 *
 * @param answer  The answer.
 * @return The claims made, const struct claim *, in declaration order.
 */

static Vec *claims_of(const char *answer)
{
	Strv *sentences = sentences_of(answer);
	Vec *found = Vec::create();
	size_t c, i;

	for (c = 0; c < N_CLAIMS; c++) {
		for (i = 0; i < sentences->len; i++) {
			if (Re::search_p(CLAIMS[c].pattern, SP_RE_I, sentences->items[i]) &&
			    !Re::search_p(HEDGE, SP_RE_I, sentences->items[i])) {
				found->push((void *)&CLAIMS[c]);
				break;
			}
		}
	}

	return found;
}

/**
 * @brief Tells whether a kind is among those of one step.
 *
 * @param kinds  NULL-terminated kinds.
 * @param kind   The kind.
 * @return true when listed.
 */

static bool kind_in(const char *const *kinds, const char *kind)
{
	size_t i;

	for (i = 0; i < 3 && kinds[i]; i++) {
		if (sp_streq(kinds[i], kind))
			return true;
	}

	return false;
}

/**
 * @brief Tells whether passing checks of the kinds a claim needs ran, in order.
 *
 * @param checks  Check *, in order.
 * @param claim   The claim.
 * @return true when every step was shown.
 */

static bool shown(const Vec *checks, const struct claim *claim)
{
	const Check *check;
	size_t position = 0, i;

	for (i = 0; i < checks->len; i++) {
		check = static_cast<const Check*>(checks->items[i]);

		if (position < claim->n_needs && check->passed &&
		    kind_in(claim->needs[position], check->kind)) {
			/* clean+build answers for the clean and the build at once. */

			position += sp_streq(check->kind, "clean+build") &&
						    position + 1 < claim->n_needs &&
						    kind_in(claim->needs[position + 1], "clean+build")
					    ? 2 : 1;
		}
	}

	return position >= claim->n_needs;
}

/**
 * @brief Lists every verifying command after the last change, and whether it passed.
 *
 * @param log     The turn's VerdictEvidence, in call order.
 * @param policy  Classifies the commands; NULL uses a policy without hints.
 * @return A vector of struct agent_verification_run, in order: passed means
 *         not refused, not timed out, and exited 0.
 */

Vec *Verdict::verification_runs(const Vec *log,
					  const VerificationPolicy *policy)
{
	Strv *changed = Verdict::changed_files(log);
	Vec *runs = Vec::create();
	const VerdictEvidence *item;
	struct agent_verification_run *run;
	bool after_change = false;
	size_t i;

	if (!policy)
		policy = VerificationPolicy::create(NULL);

	for (i = 0; log && i < log->len; i++) {
		item = static_cast<const VerdictEvidence*>(log->items[i]);

		if (item->changed && item->changed->len) {
			runs = Vec::create();
			after_change = true;
		} else if (sp_streq(item->name, "terminal") && after_change &&
			   !sp_empty(item->command)) {
			if (!verifying(policy->classify_command(CommandPolicy::strip_heredoc_bodies(item->command), false,
				    changed, NULL)))
				continue;

			run = SP_NEW(struct agent_verification_run);
			run->command = item->command;
			run->passed = !item->refused && !item->timed_out &&
				      spv_is_int(item->exit_code) &&
				      spv_as_int(item->exit_code, -1) == 0;
			runs->push(run);
		}
	}

	return runs;
}

/**
 * @brief Writes the compact text of one call for the transcript and the tool log.
 *
 * A display ("OK: <path> updated", "(exit N)", "ERROR: ..."): its head is
 * cut to 200 characters, so nothing is decided from it.
 *
 * @param record  The record the host was given after the call.
 * @param label   Names the changed path shown; NULL keeps it as it is.
 * @param ctx     Context of label.
 * @return The entry.
 */

char *Verdict::canonical_entry(const ToolRecord *record, verdict_label_fn label, void *ctx)
{
	char *args = sp_json_dumps_ex(record->arguments ? record->arguments : spv_dict(),
				      SP_JSON_UNICODE, -1);
	char *head = sp_fmt("%s %s", record->name, sp_cpslice(sp_or(args, "{}"), 0, 200));
	const sp_val *reason, *output;
	sp_val *data;
	char *body;

	if (!args)
		sp_err_clear();

	if (record->refused) {
		data = json_dict(record->result);
		reason = data && spv_has(data, "error") ? spv_get(data, "error") : NULL;

		return sp_fmt("%s\nERROR: %s", head,
			      sp_cpslice(data && spv_has(data, "error") ? spv_to_str(reason)
									  : sp_or(record->result, ""),
					 0, 300));
	}

	if (sp_streq(record->name, "terminal")) {
		data = json_dict(record->result);

		if (!data)
			data = spv_dict();

		output = spv_get(data, "output");

		if (record->timed_out)
			return sp_fmt("%s\nERROR: timed out\n%s", head,
				      spv_truthy(output) ? sp_cpslice(spv_to_str(output), -300, SP_END)
							 : "");

		if (spv_truthy(spv_get(data, "error")))
			return sp_fmt("%s\nERROR: %s", head, spv_to_str(spv_get(data, "error")));

		body = sp_cpslice(spv_truthy(output) ? spv_to_str(output) : "(empty)", 0, 400);

		if (record->exit_code && !(spv_is_int(record->exit_code) &&
					   spv_as_int(record->exit_code, -1) == 0))
			body = sp_fmt("%s\n(exit %s)", body, spv_to_str(record->exit_code));

		return sp_fmt("%s\n%s", head, body);
	}

	if ((Verdict::write_tools())->contains(record->name)) {
		if (record->changed_paths && record->changed_paths->len)
			return sp_fmt("%s\nOK: %s updated", head,
				      apply_label(label, ctx, record->changed_paths->items[0]));

		return sp_fmt("%s\nERROR: %s", head, sp_cpslice(sp_or(record->result, ""), 0, 300));
	}

	if (!record->ok)
		return sp_fmt("%s\nERROR: %s", head, sp_cpslice(sp_or(record->result, ""), 0, 300));

	return sp_fmt("%s\n%s", head, sp_cpslice(sp_or(record->result, ""), 0, 400));
}

/**
 * @brief Allocates a validation record: empty strings, epoch 0, no exit status.
 *
 * @return The record, for the caller to fill.
 */

ProjectValidationEvidence *ProjectValidationEvidence::create()
{
	ProjectValidationEvidence *self = SP_NEW(ProjectValidationEvidence);

	self->status = "";
	self->validation_kind = "";
	self->command = "";
	self->evidence = "";
	self->origin = "";

	return self;
}

/**
 * @brief Tells whether a command's exit status is hidden.
 *
 * Behind a pipe without pipefail, or by running in the background.
 *
 * @param command  The command.
 * @return true when its exit status says nothing.
 */

static bool masked_command(const char *command)
{
	Vec *stages = stages_of(command);
	bool *flags = static_cast<bool*>(sp_alloc(sizeof(bool) * (stages->len + 1)));
	const struct stage *stage;
	size_t i;

	if (backgrounded(stages, flags))
		return true;

	if (sp_contains(command, "pipefail"))
		return false;

	for (i = 0; i < stages->len; i++) {
		stage = static_cast<const struct stage*>(stages->items[i]);

		if (sp_streq(stage->after, "|"))
			return true;
	}

	return false;
}

/**
 * @brief Reads the harness runs of the project's commands as validation evidence.
 *
 * A (command, status, output) run carries no epoch of its own: it is taken to
 * have run on the tree as it stands, epoch. Its exit status counts only when
 * nothing filters it: piped into a filter without pipefail, or sent to the
 * background, a pass says nothing and a failure in its output is still a
 * failure.
 *
 * @param project_runs      The harness's runs, struct agent_verification_project_run *
 *                          (status "passed", "failed" or "not_run"); NULL
 *                          reads as no run.
 * @param project_commands  The project's declared commands; NULL when unknown.
 * @param epoch             The source epoch the runs are taken to have run on.
 * @return A vector of ProjectValidationEvidence, in order.
 */

Vec *Verdict::project_evidence(const Vec *project_runs,
					 const ProjectCommands *project_commands,
					 int64_t epoch)
{
	const char *test = project_commands ? project_commands->test : NULL;
	Vec *found = Vec::create();
	const struct agent_verification_project_run *run;
	ProjectValidationEvidence *ev;
	const char *status, *command, *output;
	char *lowered;
	size_t i;

	for (i = 0; project_runs && i < project_runs->len; i++) {
		run = static_cast<const struct agent_verification_project_run*>(project_runs->items[i]);
		command = sp_or(run->command, "");
		output = sp_or(run->output, "");
		lowered = sp_lower(run->status ? run->status : "None");

		if (sp_streq(lowered, "passed"))
			status = VERDICT_PASSED;
		else if (sp_streq(lowered, "failed"))
			status = VERDICT_FAILED;
		else
			status = VERDICT_NOT_RUN;

		if (sp_streq(status, VERDICT_PASSED) && masked_command(command))
			status = Re::search_p(FAILURE, 0, output) ? VERDICT_FAILED : VERDICT_NOT_RUN;

		ev = ProjectValidationEvidence::create();
		ev->status = status;
		ev->validation_kind = !sp_empty(test) && sp_streq(command, test) ? "test" : "build";
		ev->source_epoch = epoch;
		ev->command = command;
		ev->exit_code = sp_streq(status, VERDICT_PASSED) ? spv_int(0) : NULL;
		ev->evidence = sp_cpslice(output, -2000, SP_END);
		ev->origin = project_commands ? project_commands->origin(command)
					      : "";
		found->push(ev);
	}

	return found;
}

/**
 * @brief Builds an unverified verdict.
 *
 * @param changed  The source files changed.
 * @param reason   Why the turn is unverified.
 * @return The verdict.
 */

static Verdict *unverified(Strv *changed, const char *reason)
{
	Verdict *v = Verdict::create();

	v->state = "UNVERIFIED";
	v->changed = changed;
	v->reason = reason;

	return v;
}

/**
 * @brief Words the checks that would have shown the unmet claims.
 *
 * @param name  The claim's name.
 * @return What should have run.
 */

static const char *needed(const char *name)
{
	if (sp_streq(name, "survives a clean and rebuild"))
		return "clean, build and check";

	if (sp_streq(name, "builds"))
		return "build";

	return "test run";
}

/**
 * @brief Decides the verdict of a turn from its structured evidence alone.
 *
 * VERIFIED only when the checks that would show what the answer claims ran
 * and passed in the final source epoch, after the last change to the
 * delivered source. A check from before that change proves an earlier tree,
 * a failed project validation on the final tree is never outweighed, and no
 * completion stands on a mutation whose effect was not verified. NO_CHANGE
 * when no source changed.
 *
 * @param log   The turn's VerdictEvidence, in call order.
 * @param opts  Optional arguments; NULL for the defaults.
 * @return The verdict.
 */

Verdict *Verdict::decide(const Vec *log, const struct verdict_decide_opts *opts)
{
	static const struct verdict_decide_opts defaults = {};
	Vec *checks, *project, *fresh, *harness, *final, *ran, *claims;
	Vec *runs, *syntax_runs;
	Strv *changed, *effects, *unmet, *words, *declared;
	Map *named;
	const ProjectValidationEvidence *run, *failed_run = NULL;
	const VerdictEvidence *item;
	const Check *check;
	struct agent_verification_run *vrun;
	Check *last = NULL;
	Verdict *result;
	const struct claim *claim;
	bool earlier = false, in_harness;
	char *files, *key;
	int64_t epoch;
	size_t i, j;

	if (!opts)
		opts = &defaults;

	Verdict::timeline(log, opts->generated, opts->generated_ctx, opts->root, &epoch, &checks,
			 &changed);

	/*
	 * A mutation whose effect was partial, unverified or a recovery failure
	 * keeps its observed change in the timeline, but no completion stands
	 * on it: what landed was never shown to be the whole change.
	 */

	effects = Strv::create();

	for (i = 0; log && i < log->len; i++) {
		item = static_cast<const VerdictEvidence*>(log->items[i]);

		if (!sp_empty(item->failed_effect))
			effects->push(item->failed_effect);
	}

	if (!changed->len) {
		result = Verdict::create();
		result->state = "NO_CHANGE";

		return result;
	}

	files = sp_join(", ", changed);

	if (effects->len)
		return unverified(changed, sp_fmt(
			"%s changed, but a mutation this turn could not be verified "
			"(%s): what landed "
			"is not shown to be the intended change. The turn is not a "
			"verified completion.", files, sp_join(", ", effects)));

	project = Vec::create();

	if (opts->project_evidence)
		project->extend(opts->project_evidence);

	project->extend(Verdict::project_evidence(opts->project_runs, opts->project_commands,
							 epoch));
	fresh = Vec::create();

	for (i = 0; i < project->len; i++) {
		run = static_cast<const ProjectValidationEvidence*>(project->items[i]);

		if (run->source_epoch == epoch)
			fresh->push((void *)run);
	}

	for (i = 0; i < fresh->len && !failed_run; i++) {
		run = static_cast<const ProjectValidationEvidence*>(fresh->items[i]);

		if (sp_streq(run->status, VERDICT_FAILED))
			failed_run = run;
	}

	if (failed_run)
		return unverified(changed, sp_fmt(
			"%s changed, and the project's own %s "
			"failed on the final source: `%s`. The change "
			"above is not shown to work as written.", files, failed_run->validation_kind,
			sp_cpslice(failed_run->command, 0, 120)));

	harness = Vec::create();

	for (i = 0; i < fresh->len; i++) {
		run = static_cast<const ProjectValidationEvidence*>(fresh->items[i]);

		if (sp_streq(run->status, VERDICT_PASSED))
			harness->push(check_of(run->command, run->validation_kind, true, epoch,
						      (int64_t)(log ? log->len : 0), ""));
	}

	final = Vec::create();

	for (i = 0; i < checks->len; i++) {
		check = static_cast<const Check*>(checks->items[i]);

		if (check->epoch == epoch)
			final->push((void *)check);
		else if (check->epoch < epoch && check->passed)
			earlier = true;
	}

	final->extend(harness);

	for (i = 0; i < project->len; i++) {
		run = static_cast<const ProjectValidationEvidence*>(project->items[i]);

		if (run->source_epoch < epoch && sp_streq(run->status, VERDICT_PASSED))
			earlier = true;
	}

	ran = Vec::create();

	for (i = 0; i < final->len; i++) {
		check = static_cast<const Check*>(final->items[i]);

		if (sp_streq(check->kind, "clean") || sp_streq(check->kind, "check"))
			continue;

		in_harness = false;

		for (j = 0; j < harness->len; j++)
			in_harness = in_harness || check_eq(check, static_cast<const Check*>(harness->items[j]));

		if (!in_harness)
			ran->push((void *)check);
	}

	/*
	 * The distinct (command, passed) pairs in order of first appearance. A
	 * failure is named by the stage that failed, not by the head of the
	 * command it ran in, which may be the write that preceded it.
	 */

	runs = Vec::create();
	named = Map::create();

	for (i = 0; i < ran->len; i++) {
		check = static_cast<const Check*>(ran->items[i]);
		key = sp_fmt("%d%s", check->passed ? 1 : 0, check->command);

		if (!named->has(key))
			runs->push((void *)check);

		named->set(key, (void *)(sp_empty(check->stage) ? check->command
								      : check->stage));
	}

	if (!runs->len && !harness->len) {
		if (earlier)
			return unverified(changed, sp_fmt(
				"%s changed, and the final change was not revalidated "
				"after the last source modification: what passed ran on an "
				"earlier state of the tree.", files));

		return unverified(changed, sp_fmt(
			"%s changed, and nothing was run afterwards that could show "
			"the change works \xE2\x80\x94 no build, no test, no lint. Treat the change "
			"above as unverified.", files));
	}

	if (!harness->len) {
		/* Order decides: what stands is the last verification to run. */

		last = static_cast<Check*>(runs->items[runs->len - 1]);

		if (!last->passed)
			return unverified(changed, sp_fmt(
				"%s changed, and the last verification to run did not "
				"pass: `%s`. The change above is not shown "
				"to work as written.", files,
				sp_cpslice(static_cast<const char*>(named->get(sp_fmt("0%s", last->command))), 0, 120)));

		declared = opts->project_commands
				   ? opts->project_commands->verifies()
				   : Strv::create();
		syntax_runs = Vec::create();

		for (i = 0; i < runs->len; i++) {
			check = static_cast<const Check*>(runs->items[i]);
			vrun = SP_NEW(struct agent_verification_run);
			vrun->command = check->command;
			vrun->passed = check->passed;
			syntax_runs->push(vrun);
		}

		if (declared->len && agent_verification_syntax_only_verification(syntax_runs))
			return unverified(changed, sp_fmt(
				"%s changed, and the only thing run afterwards compiled "
				"the files in isolation. That is not the project's own "
				"verification: `%s` was never run, so the "
				"change above is unproven at the level the project tests "
				"itself.", files,
				sp_cpslice(declared->items[declared->len - 1], 0, 120)));
	}

	claims = claims_of(opts->answer);
	unmet = Strv::create();
	words = Strv::create();

	for (i = 0; i < claims->len; i++) {
		claim = static_cast<const struct claim*>(claims->items[i]);

		if (!shown(final, claim)) {
			unmet->push(claim->name);
			words->push(needed(claim->name));
		}
	}

	if (unmet->len)
		return unverified(changed, sp_fmt(
			"%s changed; what passed after the last change does "
			"not show that it %s -- no "
			"%s ran on the final source state.", files, sp_join(" or that it ", unmet),
			sp_join(" and ", words)));

	result = Verdict::create();
	result->state = "VERIFIED";
	result->changed = changed;

	return result;
}

/**
 * @brief Marks one sentence as not verified when it asserts success unconditionally.
 *
 * @param sentence  The sentence, with the white space around it.
 * @return The sentence, marked or as it was.
 */

static char *mark(const char *sentence)
{
	char *stripped = sp_strip(sentence);
	char *body;

	if (!sp_empty(stripped) && Re::search_p(CLAIM, SP_RE_I, stripped) &&
	    !Re::search_p(HEDGE, SP_RE_I, stripped) && !sp_startswith(stripped, "#") &&
	    !sp_startswith(stripped, "|") && !sp_startswith(stripped, "```") &&
	    !sp_startswith(stripped, "-  ") && !sp_startswith(stripped, "    ")) {
		body = sp_rstrip(sp_replace(sp_replace(stripped, CHECK_MARK, ""),
					    HEAVY_CHECK_MARK, ""));

		return sp_replace(sentence, stripped, sp_cat(body, " *(not verified)*", NULL));
	}

	return sp_strdup(sentence);
}

/**
 * @brief Makes the answer consistent with its verdict.
 *
 * An UNVERIFIED answer opens with the verdict, and every sentence that
 * asserts success unconditionally is marked as not verified where it stands.
 *
 * @param answer   The core's final answer.
 * @param verdict  The verdict decided for the turn.
 * @return The answer as handed over: answer itself unless the verdict is
 *         UNVERIFIED.
 */

const char *Verdict::qualify(const char *answer, const Verdict *verdict)
{
	const char *text = sp_or(answer, "");
	Buf *pieces;
	Vec *matches;
	const Match *m;
	char *header;
	size_t last = 0, i;
	ssize_t start, end;

	if (!sp_streq(verdict->state, "UNVERIFIED"))
		return answer;

	header = sp_cat("**UNVERIFIED** \xE2\x80\x94 ",
			!sp_empty(verdict->reason)
				? verdict->reason
				: sp_fmt("%s changed, and nothing this turn ran shows "
					 "that the change works.", sp_join(", ", verdict->changed)),
			NULL);
	pieces = Buf::create();
	matches = Re::finditer_p(SENTENCE, 0, text);

	for (i = 0; matches && i < matches->len; i++) {
		m = static_cast<const Match*>(matches->items[i]);
		start = Match::start(m, 0);
		end = Match::end(m, 0);
		pieces->add(mark(sp_strndup(text + last, (size_t)start - last)));
		pieces->add(Match::group(m, 0));
		last = (size_t)end;
	}

	pieces->add(mark(text + last));

	return sp_cat(header, "\n\n", pieces->str(), NULL);
}
