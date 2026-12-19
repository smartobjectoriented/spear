/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * tools/terminal_hints.py at commit 0cbc6e37 (v0.21.0). Copyright (c) 2025 Nous Research.
 * MIT License: see THIRD_PARTY_NOTICES.md at the repository root.
 *
 * Recovery hints read from the output of a terminal command.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * its tools/terminal_hints module at commit 0cbc6e37 (v0.21.0), behaviour
 * unchanged. Copyright (c) 2025 Nous Research. MIT License -- see
 * THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/terminal_hints.h>

#include <common/sp_re.h>

/* Bounded scan window: error headers come early, deep output is noise. */

#define SCAN_CHARS 4000

/**
 * @brief Maps the output of a failed command to a hint.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL when the output has not this failure shape.
 */

typedef const char *(*output_hint_fn)(const char *command, const char *output);

/**
 * @brief Hint for a JSON field the installed gh does not know.
 *
 * A version drift of the gh CLI; gh already prints the valid field list.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_gh_unknown_json_field(const char *command, const char *output)
{
	Match *m = Re::search_p("Unknown JSON field: \"?(\\w+)", 0, output);

	if (!m)
		return NULL;

	return sp_fmt("The installed gh does not support the JSON field '%s'. "
		      "The valid field list is printed in the output above — retry using "
		      "only fields from that list.",
		      Match::group(m, 1));
}

/**
 * @brief Hint for a command the shell did not find.
 *
 * Most often a bare interpreter name on a system that only installs its
 * versioned name.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_command_not_found(const char *command, const char *output)
{
	Match *m = Re::search_p(
		"(?:bash: line \\d+: |bash: |sh: \\d*:? ?)?([\\w.+-]+): command not found", 0,
		output);
	const char *missing;

	if (!m)
		return NULL;

	missing = Match::group(m, 1);
	if (sp_streq(missing, "python"))
		return "This system has no bare `python` — use `python3`, or the "
		       "project venv's interpreter (e.g. .venv/bin/python).";

	if (sp_streq(missing, "pip"))
		return "This system has no bare `pip` — use `pip3`, `python3 -m pip`, "
		       "or the project venv's pip (e.g. .venv/bin/pip).";

	return sp_fmt("`%s` is not installed or not on PATH. Verify with "
		      "`which %s`; install it or use an absolute path instead of "
		      "retrying the same command.",
		      missing, missing);
}

/**
 * @brief Hint for a module the interpreter could not import.
 *
 * Almost always the wrong interpreter running, not a missing dependency.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_module_not_found(const char *command, const char *output)
{
	Match *m = Re::search_p(
		"(?:ModuleNotFoundError|ImportError): No module named '?([\\w.]+)", 0, output);

	if (!m)
		return NULL;

	return sp_fmt("Python cannot import '%s'. Most often the wrong "
		      "interpreter is running: activate the project venv (e.g. `source "
		      ".venv/bin/activate`) or invoke its python directly. Only pip "
		      "install if the package is genuinely absent from that venv.",
		      Match::group(m, 1));
}

/**
 * @brief Hint for a git merge conflict, which a model tends to run again verbatim.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_merge_conflict(const char *command, const char *output)
{
	if (!Re::search_p("^CONFLICT |Automatic merge failed|needs merge", SP_RE_M, output))
		return NULL;

	return "Git merge conflict. Do not retry this command. Resolve the "
	       "conflicted files listed above (edit, then `git add`), then continue "
	       "(`git rebase --continue` / commit the merge) — or abort with "
	       "`--abort`.";
}

/**
 * @brief Hint for a branch, directory or file that already exists.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_already_exists(const char *command, const char *output)
{
	Match *m = Re::search_p("(?:fatal|error):.*?'([^']+)' already exists", 0,
					    output);

	if (!m)
		return NULL;

	return sp_fmt("'%s' already exists — retrying unchanged will keep "
		      "failing. Reuse it, choose another name, or delete it first if it is "
		      "genuinely stale.",
		      Match::group(m, 1));
}

/**
 * @brief Hint for the GitHub API rate limit: the limit is a matter of time.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_gh_rate_limit(const char *command, const char *output)
{
	if (!sp_contains(output, "API rate limit") &&
	    !sp_contains(output, "was submitted too quickly"))
		return NULL;

	return "GitHub API rate limit hit — immediate retries will keep failing. "
	       "Continue with other work and retry this operation later.";
}

/**
 * @brief Hint for a refused permission.
 *
 * @param command  Command line that ran.
 * @param output   Scan window of its output.
 * @return The hint, or NULL.
 */

static const char *hint_permission_denied(const char *command, const char *output)
{
	if (!sp_contains(output, "Permission denied") && !sp_contains(output, "EACCES"))
		return NULL;

	return "Permission denied. Check ownership/mode of the target path "
	       "(`ls -la`); prefer a user-writable location. Only escalate to sudo "
	       "if the task genuinely requires it.";
}

/* By decreasing frequency in production: the first match wins. */

static const output_hint_fn output_hints[] = {
	hint_gh_unknown_json_field,
	hint_merge_conflict,
	hint_command_not_found,
	hint_module_not_found,
	hint_already_exists,
	hint_gh_rate_limit,
	hint_permission_denied,
};

/** A hint for an exit code alone, tried after the output patterns. */

struct exit_code_hint {
	int64_t exit_code;
	const char *hint;
};

static const struct exit_code_hint exit_code_hints[] = {
	{ 126, "Exit 126: the file was found but is not executable — `chmod +x` it or invoke "
	       "it via its interpreter (e.g. `bash script.sh`)." },
	{ 137, "Exit 137: the process was SIGKILLed — usually out-of-memory or an external "
	       "kill. Reduce memory use or check `dmesg | tail` before retrying." },
	{ 124, "Exit 124: the command hit its timeout. Raise timeout= (foreground max 600s) "
	       "or start it detached: setsid -f <command> > <log> 2>&1, then read the log." },
};

/*
 * Masked success: an exit code 0 that probably is not one.
 *
 * `build 2>&1 | tail -20` exits with tail's 0 even when the build failed, the
 * shell reporting the status of the last command of a pipeline; likewise
 * `build || echo failed` exits with echo's 0. A model takes 0 as a strong
 * sign of success. Both conditions are required, to stay conservative: a
 * command shape that can mask an upstream status, and an output with a
 * strong failure shape tied to a tool rather than a bare "error" substring.
 * Pipelines that only read or search are excluded: their output may hold
 * error text without anything having failed.
 */

/* Consumers whose exit status says nothing about the upstream command. */

#define PASSTHROUGH_CONSUMERS "(?:tail|head|cat|tee|less|more|wc|sort|uniq)"

/* A top-level pipe (not `||`) into a consumer that is the last segment. */

#define MASKING_PIPE_RE "(?<!\\|)\\|(?!\\|)\\s*" PASSTHROUGH_CONSUMERS "\\b[^|]*$"

/* `cmd || echo ...`, `cmd || true`: the fallback swallows the failure status. */

#define MASKING_OR_RE "\\|\\|\\s*(?:echo\\b|printf\\b|true\\b|:\\s|:$)"

/* rustc, cargo, tracebacks, test summaries, gcc/clang, npm, gradle/msbuild, ninja, make. */

#define FAILURE_SHAPES                                  \
	"(?:"                                           \
	"error\\[E\\d+\\]"                              \
	"|error: could not compile"                     \
	"|error: aborting due to"                       \
	"|Traceback \\(most recent call last\\)"        \
	"|(?m:^(?:=+ )?\\d+ failed)"                    \
	"|(?m:^FAILED (?:\\S+::|\\S+\\.py))"            \
	"|compilation terminated\\."                    \
	"|npm ERR!"                                     \
	"|BUILD FAILED|Build FAILED"                    \
	"|FAILED: "                                     \
	"|(?m:^make(?:\\[\\d+\\])?: \\*\\*\\*)"         \
	")"

/**
 * @brief The commands whose piped output legitimately holds failure text.
 *
 * @return The set of read, search and content-producing command names.
 */

static const Set *readonly_heads(void)
{
	static Set *heads;

	if (!heads)
		heads = Set::of("grep", "rg", "ag", "find", "ls", "cat", "head", "tail", "jq",
				  "awk", "sed", "strings", "zcat", "journalctl", "dmesg", "echo",
				  "printf", NULL);

	return heads;
}

/**
 * @brief The name of the first command of a command line.
 *
 * Environment assignments in front of it are skipped and its directory part
 * is dropped.
 *
 * @param command  Command line; may be NULL.
 * @return The command name, "" when there is none.
 */

static const char *first_token(const char *command)
{
	Strv *tokens = sp_split(sp_strip(sp_or(command, "")), NULL);
	size_t i;

	for (i = 0; i < tokens->len; i++) {
		const char *tok = tokens->items[i];

		if (sp_contains(tok, "=") && !sp_startswith(tok, "=") &&
		    !sp_startswith(tok, "./") && !sp_startswith(tok, "/"))
			continue;

		return Strv::at(sp_rsplit_n(tok, "/", 1), -1);
	}

	return "";
}

/**
 * @brief Warns when an exit code 0 probably hides a failure.
 *
 * Both must hold: the command can swallow an upstream status (a pipe into
 * tail, head, cat and such as last segment, or a `|| echo` style fallback),
 * and the output shows a failure shape tied to a tool (rustc, cargo, gcc,
 * npm, make, a test runner's summary, a traceback). Commands that only read
 * or search are left alone. The note is advice: the exit code is never
 * changed.
 *
 * @param command  Command line that ran and exited with 0; may be NULL.
 * @param output   Combined output as returned to the model; may be NULL.
 * @return The warning, or NULL.
 */

const char *terminal_hints_annotate_masked_success(const char *command, const char *output)
{
	const char *cmd = sp_or(command, "");
	const char *window = sp_cpslice(sp_or(output, ""), 0, SCAN_CHARS);

	if (sp_empty(cmd) || sp_empty(window))
		return NULL;

	if (Set::has(readonly_heads(), first_token(cmd)))
		return NULL;

	if (!Re::search_p(FAILURE_SHAPES, 0, window))
		return NULL;

	if (Re::search_p(MASKING_PIPE_RE, 0, cmd))
		return "exit_code 0 here is the status of the last pipeline command "
		       "(tail/head/cat/...), NOT of the command before the pipe — and "
		       "the output contains failure indicators. Treat this run as "
		       "FAILED until proven otherwise: re-run the command WITHOUT the "
		       "pipe (output is auto-truncated and the full text is saved to a "
		       "file, so piping through tail/head is never needed) to get the "
		       "real exit code.";

	if (Re::search_p(MASKING_OR_RE, 0, cmd))
		return "exit_code 0 here is the status of the `||` fallback (echo/true), "
		       "NOT of the command before it — and the output contains failure "
		       "indicators. Treat this run as FAILED until proven otherwise: "
		       "re-run the command bare to get its real exit code.";

	return NULL;
}

/**
 * @brief One short recovery hint for a failed command.
 *
 * Output patterns come first, in order of observed frequency; a few exit
 * codes (124, 126, 137) have a hint of their own after them.
 *
 * @param command    Command line that ran; may be NULL.
 * @param exit_code  Its exit status.
 * @param output     Combined output as returned to the model; may be NULL.
 * @return The hint; NULL when exit_code is 0 or nothing matches.
 */

const char *terminal_hints_annotate_failure(const char *command, int64_t exit_code,
					     const char *output)
{
	const char *window;
	const char *hint;
	size_t i;

	if (exit_code == 0)
		return NULL;

	window = sp_cpslice(sp_or(output, ""), 0, SCAN_CHARS);
	if (!sp_empty(window)) {
		for (i = 0; i < SP_ARRAY_LEN(output_hints); i++) {
			hint = output_hints[i](sp_or(command, ""), window);
			if (sp_err_is(&Exception)) {
				sp_err_clear();
				continue;
			}

			if (!sp_empty(hint))
				return hint;
		}
	}

	for (i = 0; i < SP_ARRAY_LEN(exit_code_hints); i++) {
		if (exit_code_hints[i].exit_code == exit_code)
			return exit_code_hints[i].hint;
	}

	return NULL;
}
