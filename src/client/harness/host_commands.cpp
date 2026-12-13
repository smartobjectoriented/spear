/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Commands SPEAR answers itself, from the coding core's terminal.
 *
 * A name is recognised lexically, where a shell would run it, without
 * parsing the shell. Once recognised, the command is answered whatever is
 * wrong with it: it must stand alone on one line under a size bound, and its
 * words are split with punctuation kept apart, never expanded.
 */

#include <client/harness/host_commands.h>

#include <common/sp.h>
#include <common/sp_re.h>
#include <common/sp_shlex.h>

#include <client/agent/host.h>
#include <client/agent/tools.h>

#define PUNCTUATION ";&|()<>"

/**
 * @brief Gives the names of the host commands.
 *
 * "spear-capability", "spear-knowledge" and "spear-status".
 *
 * @return The shared list: do not modify it.
 */

const struct sp_strv *host_commands_names(void)
{
	static const struct sp_strv *names;

	if (!names)
		names = sp_strv_of("spear-capability", "spear-knowledge", "spear-status", NULL);

	return names;
}

/**
 * @brief Gives the pattern that finds a host command where a shell would run it.
 *
 * @param name  Host command name.
 * @return The compiled pattern.
 */

static struct sp_re *named(const char *name)
{
	return sp_re_compile(sp_cat("(?:^|[;&|\\n\\r(`]|\\$\\()[ \\t]*", sp_re_escape(name),
				    "(?![\\w./-])", NULL),
			     0);
}

/**
 * @brief Finds the host command a terminal command addresses.
 *
 * When several names appear where a shell would run them, the one that comes
 * first in the text wins.
 *
 * @param command  The terminal command; NULL reads as "".
 * @return One of host_commands_names(), or NULL for an ordinary command.
 */

const char *host_commands_recognised(const char *command)
{
	const struct sp_strv *names = host_commands_names();
	const char *text = sp_or(command, "");
	const char *best = NULL;
	ssize_t best_start = -1;
	size_t i;

	for (i = 0; i < names->len; i++) {
		const char *name = names->items[i];
		const struct sp_match *match = sp_re_search(named(name), text);
		ssize_t start;

		if (!match)
			continue;

		start = sp_match_start(match, 0);

		if (!best || start < best_start || (start == best_start && strcmp(name, best) < 0)) {
			best = name;
			best_start = start;
		}
	}

	return best;
}

/**
 * @brief Tells whether a word is made of punctuation characters alone.
 *
 * @param word  Word to test.
 * @return true for a non-empty word of punctuation only.
 */

static bool punctuation_only(const char *word)
{
	if (sp_empty(word))
		return false;

	return strspn(word, PUNCTUATION) == strlen(word);
}

/**
 * @brief Splits one plain host command into its words.
 *
 * The words are split as a shell would quote them, with the characters
 * `;&|()<>` kept apart, and nothing is expanded. The command must be no
 * longer than HOST_COMMANDS_MAX_COMMAND_CHARS, hold no line break, start with
 * @p name and contain no word made of punctuation alone.
 *
 * @param command  The terminal command.
 * @param name     The host command it was recognised as.
 * @param problem  Receives "" with the words, or why this is not one plain
 *                 @p name command.
 * @return The words, @p name first; an empty list when @p problem is set.
 */

struct sp_strv *host_commands_words(const char *command, const char *name,
				    const char **problem)
{
	struct sp_strv *found;
	bool plain;
	size_t i;

	*problem = "";

	if (sp_cplen(command) > HOST_COMMANDS_MAX_COMMAND_CHARS) {
		*problem = sp_fmt("%s: the command is longer than %d characters.", name,
				  HOST_COMMANDS_MAX_COMMAND_CHARS);

		return sp_strv_new();
	}

	if (command && strpbrk(command, "\n\r")) {
		*problem = sp_fmt("%s takes one line; run it on its own.", name);

		return sp_strv_new();
	}

	found = sp_shlex_tokens(command, PUNCTUATION);

	if (!found) {
		if (!sp_err_is(&ValueError))
			return NULL;

		*problem = sp_fmt("%s: %s.", name, sp_err_msg());
		sp_err_clear();

		return sp_strv_new();
	}

	plain = found->len > 0 && sp_streq(found->items[0], name);

	for (i = 0; plain && i < found->len; i++) {
		if (punctuation_only(found->items[i]))
			plain = false;
	}

	if (!plain) {
		*problem = sp_fmt("%s must be run on its own -- not in a pipeline, a list, a "
				  "redirection or a substitution.",
				  name);

		return sp_strv_new();
	}

	return found;
}

/**
 * @brief Wraps an answer in the session format the core's terminal reads.
 *
 * An exit code, the output's size and the output, and no change of directory.
 *
 * @param code  Exit code of the answer.
 * @param text  What the model reads.
 * @return An "ok" outcome carrying the framed answer and @p code.
 */

struct command_outcome *host_commands_session_outcome(int64_t code, const char *text)
{
	const char *body = sp_or(text, "");

	return command_outcome_new("ok",
				   sp_fmt("%s\nexit %lld\nsize %zu\ncwd \n%s\n%s", TOOLS_MARK,
					  (long long)code, sp_cplen(body), TOOLS_MARK, body),
				   spv_int(code), "");
}
