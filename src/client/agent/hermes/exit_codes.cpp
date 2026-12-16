/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent)
 * at commit 0cbc6e37 (v0.21.0).
 * Copyright (c) 2025 Nous Research. MIT License: see THIRD_PARTY_NOTICES.md.
 *
 * Meaning of the exit codes of common command-line tools.
 *
 * Ported from Hermes Agent (https://github.com/NousResearch/hermes-agent),
 * the exit-code interpretation block of its tools/terminal_tool module at
 * commit 0cbc6e37 (v0.21.0), behaviour unchanged. Copyright (c) 2025 Nous
 * Research. MIT License -- see THIRD_PARTY_NOTICES.md at the repository root.
 */

#include <client/agent/hermes/exit_codes.h>

#include <limits.h>

#include <common/sp_proc.h>
#include <common/sp_re.h>

/** A note attached to a number: a signal or an exit code. */

struct code_note {
	int64_t code;
	const char *note;
};

/** The exit codes one command uses for ordinary outcomes. */

struct command_semantics {
	const char *command;
	struct code_note notes[5]; /**< Ended by a NULL note. */
};

/*
 * The lethal signals seen in practice, for both the minus-signal and the
 * 128-plus-signal encodings. Curated, so that a legitimate application exit
 * code is never mislabelled; SIGINT belongs to the executor's interrupt path.
 */

static const struct code_note signal_exit_notes[] = {
	{ 3, "SIGQUIT (quit from keyboard)" },
	{ 4, "SIGILL (illegal instruction — corrupt binary or wrong architecture)" },
	{ 6, "SIGABRT (abort — assertion failure, fatal runtime error, or glibc abort)" },
	{ 7, "SIGBUS (bus error — misaligned or unmapped memory access)" },
	{ 8, "SIGFPE (fatal arithmetic error, e.g. integer division by zero)" },
	{ 9, "SIGKILL — often the kernel OOM killer on memory exhaustion, "
	     "or an explicit kill -9" },
	{ 11, "SIGSEGV (segmentation fault — the program crashed)" },
	{ 13, "SIGPIPE (wrote to a closed pipe — e.g. output piped to a reader that exited)" },
	{ 15, "SIGTERM (terminated — kill/timeout or shutdown requested it to stop)" },
	{ 24, "SIGXCPU (CPU time limit exceeded)" },
	{ 25, "SIGXFSZ (file size limit exceeded)" },
};

/**
 * @brief The note of a signal in the curated table.
 *
 * @param signum  Signal number.
 * @return The note, or NULL when the signal is not listed.
 */

static const char *signal_exit_note(int64_t signum)
{
	size_t i;

	for (i = 0; i < SP_ARRAY_LEN(signal_exit_notes); i++) {
		if (signal_exit_notes[i].code == signum)
			return signal_exit_notes[i].note;
	}

	return NULL;
}

/**
 * @brief Maps an exit code that means a death by signal to a note.
 *
 * A negative code is a definite signal death. A code above 128 is the shell
 * convention, likely but not certain: those notes say "usually".
 *
 * @param exit_code  Exit status of the command.
 * @return The note; NULL when the code does not look like a signal death.
 */

static const char *interpret_signal_exit(int64_t exit_code)
{
	int64_t signum;
	const char *note;
	const char *name;

	if (exit_code < 0) {
		signum = -exit_code;
		if (signum == 2)
			return NULL;

		note = signal_exit_note(signum);
		if (note)
			return sp_fmt("Command terminated by signal %lld: %s", (long long)signum,
				      note);

		name = signum <= INT_MAX ? sp_signal_name((int)signum) : NULL;
		if (!name)
			name = sp_fmt("signal %lld", (long long)signum);

		return sp_fmt("Command terminated by %s (signal %lld)", name, (long long)signum);
	}

	if (exit_code > 128) {
		signum = exit_code - 128;
		note = signal_exit_note(signum);
		if (note)
			return sp_fmt("Exit code %lld usually means the command was "
				      "terminated by signal %lld: %s",
				      (long long)exit_code, (long long)signum, note);
	}

	return NULL;
}

/**
 * @brief Explains a non-zero exit code that is a signal death or not an error.
 *
 * A negative code, or one above 128, is first read as a termination by
 * signal (SIGINT excepted: the executor handles it). Otherwise the last
 * command of the pipeline or chain decides, through a table of the codes
 * grep, diff, find, test, curl and git use for ordinary outcomes.
 *
 * @param command    Command line that ran.
 * @param exit_code  Its exit status; negative for a death by that signal.
 * @return The note; NULL when the code is 0 or is a plain error.
 */

const char *exit_codes_interpret_exit_code(const char *command, int64_t exit_code)
{
	static const struct command_semantics semantics[] = {
		/* grep and its kin: 1 is "no matches", 2 and above a real error. */
		{ "grep", { { 1, "No matches found (not an error)" } } },
		{ "egrep", { { 1, "No matches found (not an error)" } } },
		{ "fgrep", { { 1, "No matches found (not an error)" } } },
		{ "rg", { { 1, "No matches found (not an error)" } } },
		{ "ag", { { 1, "No matches found (not an error)" } } },
		{ "ack", { { 1, "No matches found (not an error)" } } },
		/* diff: 1 is "files differ". */
		{ "diff", { { 1, "Files differ (expected, not an error)" } } },
		{ "colordiff", { { 1, "Files differ (expected, not an error)" } } },
		/* find: 1 is "some directories inaccessible", results may still hold. */
		{ "find", { { 1, "Some directories were inaccessible (partial results may "
				 "still be valid)" } } },
		/* test and [: 1 is "condition false". */
		{ "test", { { 1, "Condition evaluated to false (expected, not an error)" } } },
		{ "[", { { 1, "Condition evaluated to false (expected, not an error)" } } },
		{ "curl", { { 6, "Could not resolve host" },
			    { 7, "Failed to connect to host" },
			    { 22, "HTTP response code indicated error (e.g. 404, 500)" },
			    { 28, "Operation timed out" } } },
		/* git: 1 depends on the subcommand but is often normal. */
		{ "git", { { 1, "Non-zero exit (often normal — e.g. 'git diff' returns 1 when "
				"files differ)" } } },
	};
	const char *signal_note;
	Strv *segments;
	const char *last_segment;
	Strv *words;
	const char *base_cmd = "";
	size_t i;
	size_t j;

	if (exit_code == 0)
		return NULL;

	signal_note = interpret_signal_exit(exit_code);
	if (signal_note)
		return signal_note;

	/*
	 * The last command of a pipeline or chain decides the exit code. Kept
	 * simple on purpose: split on the shell operators, take the last piece.
	 */

	segments = Re::split_p("\\s*(?:\\|\\||&&|[|;])\\s*", 0, command, 0);
	last_segment = sp_strip(segments && segments->len ? Strv::at(segments, -1) : command);

	/* First word, past the VAR=value assignments. */

	words = sp_split(last_segment, NULL);
	for (i = 0; i < words->len; i++) {
		const char *w = words->items[i];

		if (sp_contains(w, "=") && !sp_startswith(w, "-"))
			continue;

		base_cmd = Strv::at(sp_split(w, "/"), -1);
		break;
	}

	if (sp_empty(base_cmd))
		return NULL;

	for (i = 0; i < SP_ARRAY_LEN(semantics); i++) {
		if (!sp_streq(semantics[i].command, base_cmd))
			continue;

		for (j = 0; semantics[i].notes[j].note; j++) {
			if (semantics[i].notes[j].code == exit_code)
				return semantics[i].notes[j].note;
		}

		break;
	}

	return NULL;
}
