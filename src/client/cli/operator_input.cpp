/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Operator input outside the agent loop: !commands, hints, completion.
 *
 * What the operator types that is not a question to the model: explicit
 * commands, the tools a message plainly asks for, Tab completion and the
 * input history.
 */

#include <client/cli/operator_input.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <common/sp_fs.h>
#include <common/sp_proc.h>
#include <common/sp_re.h>
#include <common/sp_term.h>

#include <client/cli/chat_settings.h>
#include <client/cli/corpus_search.h>
#include <client/cli/session_workspace.h>
#include <client/cli/terminal_ui.h>
#include <client/cli/tool_handlers.h>
#include <client/harness/tool_router.h>
#include <client/standard/standard_commands.h>

#define C_DIM TERMINAL_UI_C_DIM
#define C_ERR TERMINAL_UI_C_ERR
#define C_RST TERMINAL_UI_C_RST
#define C_TOOL TERMINAL_UI_C_TOOL
#define C_WARN TERMINAL_UI_C_WARN

/* Corpora already named once this session. */

static Set *hinted_corpora;

/**
 * @brief Tells a corpus name that is also an ordinary directory word.
 *
 * Mentioning such a word says nothing about where the user wants to work.
 *
 * @param name  The name, lower case.
 * @return True for a stop word.
 */

static bool hint_stopword(const char *name)
{
	static Set *words;

	if (!words)
		words = Set::of("src", "lib", "bin", "doc", "docs", "test", "tests", "build",
				  "include", "data", "tmp", NULL);

	return Set::has(words, name);
}

/**
 * @brief Orders corpus names longest first, so `so3-linux` wins over `so3`.
 *
 * @param a    A name.
 * @param b    Another.
 * @param ctx  Unused.
 * @return Negative when a comes first.
 */

static int longer_first(const void *a, const void *b, void *ctx)
{
	size_t la = sp_cplen(static_cast<const char*>(a)), lb = sp_cplen(static_cast<const char*>(b));

	return la > lb ? -1 : la < lb ? 1 : 0;
}

/**
 * @brief Names a registered corpus the question mentions but the tools are not in.
 *
 * Strictly informational: no phrase in a question may move where writes land.
 * Longest name first, and once per name per session.
 *
 * @param user_input  The operator's message.
 * @param projects    The corpus registry: a dict of name to specification dict.
 * @param current     Name of the session's corpus.
 * @return The hint, or NULL when there is nothing to say.
 */

char *operator_input_corpus_mention_hint(const char *user_input, const sp_val *projects,
					 const char *current)
{
	sp_val *own = spv_get(projects, current);
	Strv *names = spv_keys(projects);
	Vec *order = Vec::create();
	Strv *attached_names;
	Set *attached;

	if (!hinted_corpora)
		hinted_corpora = Set::create();

	/* A corpus this session already retrieves from is not somewhere to go. */

	if (!spv_truthy(own))
		own = spv_truthy(session_workspace_project_spec()) ? session_workspace_project_spec()
								   : spv_dict();

	attached_names = corpus_search_attached_corpus_names(own, projects);
	attached = attached_names ? Set::from_strv(attached_names) : Set::create();

	for (size_t i = 0; i < names->len; i++)
		order->push((void *)names->items[i]);

	order->sort(longer_first, NULL);

	for (size_t i = 0; i < order->len; i++) {
		const char *name = static_cast<const char*>(order->items[i]);
		sp_val *spec = spv_get(projects, name);
		const char *path;
		char *pattern;

		if (sp_streq(name, current) || Set::has(hinted_corpora, name) ||
		    Set::has(attached, name))
			continue;

		if (hint_stopword(sp_lower(name)))
			continue;

		/* A trailing slash makes the word a path fragment, not a corpus named. */

		pattern = sp_fmt("\\b%s\\b(?!/)", Re::escape(name));

		if (!Re::search_p(pattern, SP_RE_I, user_input))
			continue;

		path = spv_str_or(spv_get(spec, "path"), "");

		if (!sp_fs_is_dir(path))
			continue;

		Set::add(hinted_corpora, name);

		return sp_fmt("'%s' is a registered corpus (%s), but your tools run "
			      "in %s. To work there: cd %s && spearka-chat", name, path,
			      session_workspace_project_root(), path);
	}

	return NULL;
}

/**
 * @brief Runs a web search under a spinner and lists its sources.
 *
 * @param query  What to search for.
 * @return The results; NULL with a pending error.
 */

static char *spun_web_search(const char *query)
{
	Spinner *spinner;
	struct sp_err_state *failure;
	char *result;

	terminal_ui_tool_use("Web", query, C_TOOL);
	spinner = (Spinner::create("Searching the web…"))->enter();
	result = tool_handlers_web_search(query, 6);
	failure = sp_err_fetch();
	spinner->exit();
	sp_err_restore(failure);

	if (!result)
		return NULL;

	terminal_ui_show_web_sources(result, TERMINAL_UI_WEB_SOURCES_MAX);

	return result;
}

/**
 * @brief Runs the tool a message plainly asks for, before the model sees it.
 *
 * Recognises a web search, a reference to a past conversation, a question
 * about a latest release, and a request to read, list, search or fix a file.
 *
 * @param user_msg     The operator's message.
 * @param collection   The session's retrieval set (CorpusSearchCorpus *);
 *                     not consulted.
 * @param description  Receives a one-line description of what was run; NULL
 *                     when nothing was.
 * @return The text to add to the model's context; NULL when nothing was
 *         recognised, or with a pending error.
 */

char *operator_input_auto_detect_and_run(const char *user_msg, const Vec *collection,
					 char **description)
{
	char *msg = sp_lower(user_msg);
	Match *m;
	char *result;

	*description = NULL;

	/* A web search comes before the local grep detection, which also matches "cherche". */

	m = Re::search_p("(?:cherche|recherche|trouve|regarde)[a-z]*\\s+(?:moi\\s+)?(?:sur\\s+)?"
			   "(?:internet|le web|le net|en ligne|web|google)\\s*[:,]?\\s*(.+)",
			   0, msg);

	if (m) {
		char *query = sp_strip(sp_rstrip_chars(sp_strip(Match::group(m, 1)), "?"));

		if (*query) {
			result = spun_web_search(query);

			if (!result)
				return NULL;

			*description = sp_fmt("Web results for '%s'", query);

			return sp_fmt("[web results]\n%s", result);
		}
	}

	/* A reference to a past conversation: the archive, not the polluted rolling history. */

	if (Re::search_p("souviens|rappelle[sz]?[- ]|derni[eè]re fois|qu'?on avait|"
			   "on avait (vu|fait|corrig|r[ée]solu)|remember when|"
			   "last time we", 0, msg)) {
		terminal_ui_tool_use("History", sp_cpslice(user_msg, 0, 70), C_TOOL);
		result = sp_strdup(corpus_search_archive_search(user_msg, 4));
		terminal_ui_tool_result(result, 6);
		*description = sp_strdup("Archive search");

		return sp_fmt("[past conversation excerpts found by semantic search — "
			      "ground your answer on these, do not invent details]\n%s", result);
	}

	/* A release question: the model answers those from stale training data. */

	if (Re::search_p("(derni[eè]re|latest|last|newest|nouvelle|plus r[ée]cente)"
			   "\\s+(version|release|stable)|vient de sortir|just released", 0, msg) &&
	    !Re::search_p("projet|notre|utilis|du repo|dans le code|"
			    "du build|in the (project|repo|code)", 0, msg)) {
		char *query = Re::sub_p("^(quelle?\\s+est\\s+la\\s+|what\\s+is\\s+the\\s+)", 0, "",
					  sp_rstrip_chars(sp_strip(user_msg), " ?"), 0);

		result = spun_web_search(query);

		if (!result)
			return NULL;

		*description = sp_fmt("Web results for '%s'", query);

		return sp_fmt("[web results — ground your answer on these; your training "
			      "data is outdated for release questions]\n%s", result);
	}

	m = Re::search_p("(?:lis|lire|montre|affiche|ouvre|cat|regarde|voir)\\s+"
			   "(?:le fichier\\s+|moi\\s+)?([^\\s,]+\\.\\w+)", 0, msg);

	/* "Ouvre fr.wikipedia.org" names a site, not a file: read only a file that exists. */

	if (m && !session_workspace_find_file(Match::group(m, 1))) {
		if (sp_err())
			return NULL;

		m = NULL;
	}

	if (m) {
		const char *path = Match::group(m, 1);

		terminal_ui_tool_use("Read", path, NULL);
		result = session_workspace_read_file(path);

		if (!result)
			return NULL;

		*description = sp_fmt("Contenu de %s", path);

		return result;
	}

	m = Re::search_p("(?:liste|parcour[st]?|ls|quels? fichiers?|répertoire|dossier|contenu de|"
			   "contenu du)\\s+(?:le |du |de |dans |)\\s*([^\\s,]+/?)", 0, msg);

	if (m) {
		char *path = sp_rstrip_chars(Match::group(m, 1), "?");
		static const char *const skipped[] = { ".bb", ".bbclass", ".inc", ".conf", ".py",
						       ".sh", ".md" };
		bool listed = *path != '\0';

		for (size_t i = 0; listed && i < SP_ARRAY_LEN(skipped); i++)
			if (sp_endswith(path, skipped[i]))
				listed = false;

		if (listed) {
			terminal_ui_tool_use("List", path, NULL);
			result = session_workspace_run_cmd(sp_fmt("ls -la %s", path), false);

			if (!result)
				return NULL;

			*description = sp_fmt("Contenu de %s", path);

			return result;
		}
	}

	m = Re::search_p("(?:cherche|grep|trouve|recherche|où est)\\s+['\"]?(\\S+)['\"]?\\s*"
			   "(?:dans\\s+(\\S+))?", 0, msg);

	/* The grep looks through recipes: only where such a tree exists. */

	if (m && !sp_fs_is_dir(sp_or(Match::group(m, 2), "build/")))
		m = NULL;

	if (m) {
		const char *pattern = Match::group(m, 1);
		const char *where = sp_or(Match::group(m, 2), "build/");
		char *cmd = sp_fmt("grep -rn --max-count=30 '%s' %s --include='*.bb' "
				   "--include='*.bbclass' --include='*.bbappend' --include='*.inc' "
				   "--include='*.conf'", pattern, where);

		terminal_ui_tool_use("Grep", sp_fmt("%s dans %s", pattern, where), NULL);
		result = session_workspace_run_cmd(cmd, false);

		if (!result)
			return NULL;

		*description = sp_fmt("Résultats grep pour '%s'", pattern);

		return result;
	}

	m = Re::search_p("(?:corrige|fixe|répare|remplace|change|modifie|renomme|fix|correct|"
			   "replace).*?(?:dans|in|le fichier|fichier)\\s+([^\\s,]+\\.\\w+)", 0, msg);

	if (m) {
		const char *path = Match::group(m, 1);

		terminal_ui_tool_use("Read", sp_fmt("%s (pour modification)", path), NULL);
		result = session_workspace_read_file(path);

		if (!result)
			return NULL;

		*description = sp_fmt("Lecture de %s pour modification", path);

		return result;
	}

	return NULL;
}

/**
 * @brief Tells a real interactive terminal from a bridge or piped input.
 *
 * Only such a terminal may select the local shell route.
 *
 * @return True on a terminal at both ends, outside a bridge session.
 */

bool operator_input_local_operator_terminal(void)
{
	return !getenv("SPEARKA_BRIDGE_SESSION") && isatty(0) && isatty(1);
}

/**
 * @brief Runs a human's explicit shell command directly, outside agent policy.
 *
 * The command inherits the terminal and its output is not returned: it may
 * hold private data and is not an agent action. It starts in the launch
 * workspace, as an agent command does.
 *
 * @param command  The command.
 * @return NULL, always.
 */

static char *local_shell(const char *command)
{
	struct sp_proc_opts opts = { 0 };
	struct sp_proc_result *result;

	opts.cwd = session_workspace_project_root();
	result = sp_proc_run(Strv::of("/bin/bash", "-c", command, NULL), &opts);

	if (result) {
		if (result->returncode)
			printf(C_WARN "Shell exit status: %d" C_RST "\n", result->returncode);
	} else if (sp_err_is(&KeyboardInterrupt)) {
		sp_err_clear();
		printf("\n");
	} else if (sp_err_is(&OSError)) {
		printf(C_ERR "Local shell: %s" C_RST "\n", sp_err_msg());
		sp_err_clear();
	}

	return NULL;
}

/**
 * @brief Reads a merge request number: digits, no leading zero.
 *
 * @param text  The word; may be NULL.
 * @param iid   Receives the number.
 * @return False when the word is not one.
 */

static bool gitlab_iid(const char *text, int64_t *iid)
{
	if (!Re::fullmatch_p("[1-9][0-9]*", 0, sp_or(text, "")))
		return false;

	return sp_parse_int(text, iid);
}

/**
 * @brief Prints a handler's text and hands it back.
 *
 * @param result  The handler's result; NULL with a pending error.
 * @return Its text; NULL with a pending error.
 */

static char *print_handler(ToolHandlerResult *result)
{
	if (!result)
		return NULL;

	printf("%s\n", result->text);

	return sp_strdup(result->text);
}

/**
 * @brief The operator's general GitLab commands: an API call, GraphQL, the reports.
 *
 * `!gitlab <METHOD> <path> [json]` and `!gitlab graphql <document>` keep the
 * text after the path or the word whole, so a JSON body or a document may
 * hold spaces.
 *
 * @param arg    What follows `!gitlab`.
 * @param words  @p arg split on blanks.
 * @param done   Receives whether the command was one of these.
 * @return What the handler answered; NULL when nothing ran, or with a pending error.
 */

static char *handle_gitlab_api_command(const char *arg, const Strv *words, bool *done)
{
	const char *action = words->items[0];
	char *head, *rest, *path, *body;

	*done = true;
	sp_partition(sp_strip(arg), " ", &head, &rest);
	rest = sp_strip(rest);

	if (sp_streq(action, "pages") && words->len == 1)
		return print_handler(tool_handlers_registered_gitlab_pages_status(NULL, spv_dict()));

	if (sp_streq(action, "pipeline") && words->len <= 2)
		return print_handler(tool_handlers_registered_gitlab_pipeline_status(
			NULL, spv_dict_of("ref", spv_str(words->len == 2 ? words->items[1] : ""),
					  NULL)));

	if (sp_streq(action, "log") && (words->len == 2 || words->len == 3)) {
		int64_t job, tail = 0;

		if (gitlab_iid(words->items[1], &job) &&
		    (words->len == 2 || gitlab_iid(words->items[2], &tail)))
			return print_handler(tool_handlers_registered_gitlab_job_log(
				NULL, spv_dict_of("job_id", spv_int(job), "tail_bytes",
						  spv_int(tail), NULL)));
	}

	if (sp_streq(action, "graphql") && !sp_empty(rest))
		return print_handler(tool_handlers_registered_gitlab_graphql(
			NULL, spv_dict_of("query", spv_str(rest), NULL)));

	if (Re::fullmatch_p("GET|POST|PUT|PATCH|DELETE", SP_RE_I, action) && words->len >= 2) {
		sp_partition(rest, " ", &path, &body);

		return print_handler(tool_handlers_registered_gitlab_api(
			NULL, spv_dict_of("method", spv_str(sp_upper(action)), "path", spv_str(path),
					  "body", spv_str(sp_strip(body)), "max_pages", spv_int(1),
					  NULL)));
	}

	*done = false;

	return NULL;
}

/**
 * @brief The operator's `!gitlab` commands: merge requests, API calls and reports.
 *
 * The same handlers and gates as the model's tools: typing the command is a
 * request like any other, and ask mode still asks. `--skip-ci` is parsed here,
 * at operator input, into the operator-only exception handler; the model's
 * registry carries no such argument.
 *
 * @param arg  What follows `!gitlab`.
 * @return What the handler answered; NULL when nothing ran, or with a pending error.
 */

static char *handle_gitlab_command(const char *arg)
{
	Strv *words = sp_split(arg, NULL);
	Strv *rest;
	const char *usage = C_ERR "Usage: !gitlab status <iid>\n"
			    "       !gitlab checks <iid>\n"
			    "       !gitlab merge <iid> <full-40-hex-sha> [--skip-ci "
			    "[--cancel-pending-ci=ID]]\n"
			    "       !gitlab pages\n"
			    "       !gitlab pipeline [ref]\n"
			    "       !gitlab log <job-id> [tail-bytes]\n"
			    "       !gitlab GET|POST|PUT|PATCH|DELETE <path> [json body]\n"
			    "       !gitlab graphql <document>" C_RST;
	const char *action;
	char *answer;
	bool done;
	int64_t iid;

	if (!words->len) {
		printf("%s\n", usage);

		return NULL;
	}

	answer = handle_gitlab_api_command(arg, words, &done);

	if (done && (answer || sp_err()))
		return answer;

	action = words->items[0];
	rest = Strv::slice(words, 1, SP_END);

	if (sp_streq(action, "checks") && rest->len == 1) {
		if (!gitlab_iid(rest->items[0], &iid)) {
			printf("%s\n", usage);

			return NULL;
		}

		return print_handler(tool_handlers_operator_gitlab_checks(iid));
	}

	if (sp_streq(action, "status") && rest->len == 1) {
		if (!gitlab_iid(rest->items[0], &iid)) {
			printf("%s\n", usage);

			return NULL;
		}

		return print_handler(tool_handlers_registered_gitlab_mr_status(
			NULL, spv_dict_of("iid", spv_int(iid), NULL)));
	}

	if (sp_streq(action, "merge") && rest->len >= 2 && rest->len <= 4) {
		bool skip_ci = false, has_cancel = false;
		int64_t cancel_id = 0;
		char *sha;
		sp_val *args;

		if (sp_startswith(rest->items[rest->len - 1], "--cancel-pending-ci=")) {
			char *value;

			sp_partition(rest->items[rest->len - 1], "=", NULL, &value);

			if (!gitlab_iid(value, &cancel_id)) {
				printf("%s\n", usage);

				return NULL;
			}

			has_cancel = true;
			rest = Strv::slice(rest, 0, -1);
		}

		if (sp_streq(rest->items[rest->len - 1], "--skip-ci")) {
			skip_ci = true;
			rest = Strv::slice(rest, 0, -1);
		}

		if (has_cancel && !skip_ci) {
			printf("%s\n", usage);

			return NULL;
		}

		if (rest->len != 2) {
			printf("%s\n", usage);

			return NULL;
		}

		sha = sp_lower(rest->items[1]);

		if (!gitlab_iid(rest->items[0], &iid) || !Re::fullmatch_p("[0-9a-f]{40}", 0, sha)) {
			printf("%s\n", usage);

			return NULL;
		}

		args = spv_dict_of("iid", spv_int(iid), "expected_sha", spv_str(sha), NULL);

		/* The same handler, policy and authorisation: the command bypasses no gate. */

		if (skip_ci)
			return print_handler(tool_handlers_registered_gitlab_mr_merge_skip_ci(
				NULL, args, has_cancel ? spv_int(cancel_id) : NULL));

		return print_handler(tool_handlers_registered_gitlab_mr_merge(NULL, args));
	}

	printf("%s\n", usage);

	return NULL;
}

/**
 * @brief The operator's `!github status|checks|merge` commands.
 *
 * The same handlers and gates as the model's tools: typing the command is a
 * request like any other, and ask mode still asks. There is no CI-exception
 * argument here; CI is never bypassed.
 *
 * @param arg  What follows `!github`.
 * @return What the handler answered; NULL when nothing ran, or with a pending error.
 */

static char *handle_github_command(const char *arg)
{
	Strv *words = sp_split(arg, NULL);
	Strv *rest;
	const char *usage = C_ERR "Usage: !github status <number>\n"
			    "       !github checks <number>\n"
			    "       !github merge <number> <full-40-hex-sha>" C_RST;
	const char *action;
	int64_t number;

	if (!words->len) {
		printf("%s\n", usage);

		return NULL;
	}

	action = words->items[0];
	rest = Strv::slice(words, 1, SP_END);

	if ((sp_streq(action, "checks") || sp_streq(action, "status")) && rest->len == 1) {
		if (!gitlab_iid(rest->items[0], &number)) {
			printf("%s\n", usage);

			return NULL;
		}

		if (sp_streq(action, "checks"))
			return print_handler(tool_handlers_operator_github_checks(number));

		terminal_ui_tool_use("GitHub", sp_fmt("status #%lld", (long long)number), C_TOOL);

		return print_handler(tool_handlers_registered_github_mr_status(
			NULL, spv_dict_of("number", spv_int(number), NULL)));
	}

	if (sp_streq(action, "merge") && rest->len == 2) {
		char *sha, *label;
		sp_val *args;

		if (!gitlab_iid(rest->items[0], &number)) {
			printf("%s\n", usage);

			return NULL;
		}

		sha = sp_lower(rest->items[1]);

		if (!Re::fullmatch_p("[0-9a-f]{40}", 0, sha)) {
			printf("%s\n", usage);

			return NULL;
		}

		label = sp_fmt("merge #%lld %s…", (long long)number, sp_slice(sha, 0, 12));
		terminal_ui_tool_use("GitHub", label, C_TOOL);
		args = spv_dict_of("number", spv_int(number), "expected_sha", spv_str(sha), NULL);

		/* The same handler, policy and authorisation: the command bypasses no gate. */

		return print_handler(tool_handlers_registered_github_mr_merge(NULL, args));
	}

	printf("%s\n", usage);

	return NULL;
}

/**
 * @brief Runs a command through agent policy and audit, and prints its output.
 *
 * @param cmd  The command.
 * @return The output; NULL with a pending error.
 */

static char *authorized(const char *cmd)
{
	char *result = session_workspace_run_cmd(cmd, false);

	if (result)
		printf("%s\n", result);

	return result;
}

/**
 * @brief Dispatches an explicit operator command; the default route is agent policy.
 *
 * @param cmd_line     The line, its leading `!` included.
 * @param local_shell  The caller allows the local shell; honoured on a local
 *                     operator terminal only.
 * @return What the command produced, for the model's context; NULL when it
 *         produced nothing to carry, or with a pending error.
 */

char *operator_input_handle_bang_command(const char *cmd_line, bool local_shell_allowed)
{
	Strv *parts = sp_split_n(cmd_line, NULL, 1);
	bool local = local_shell_allowed && operator_input_local_operator_terminal();
	const char *cmd = parts->len ? sp_lower(parts->items[0]) : "";
	const char *arg = parts->len > 1 ? parts->items[1] : "";
	char *result;

	if (sp_streq(cmd, "!read") || sp_streq(cmd, "!cat")) {
		size_t len;

		if (!*arg) {
			printf(C_ERR "Usage: !read <path>" C_RST "\n");

			return NULL;
		}

		terminal_ui_tool_use("Read", arg, NULL);
		result = session_workspace_read_file(arg);

		if (!result)
			return NULL;

		printf("%s\n", sp_cpslice(result, 0, 5000));
		len = sp_cplen(result);

		if (len > 5000)
			printf(C_DIM "... (%zu chars total)" C_RST "\n", len);

		return result;
	}

	if (sp_streq(cmd, "!ls") || sp_streq(cmd, "!dir")) {
		const char *path = *arg ? arg : ".";

		terminal_ui_tool_use("List", path, NULL);

		return authorized(sp_fmt("ls -la %s", path));
	}

	if (sp_streq(cmd, "!web")) {
		if (!*arg) {
			printf(C_ERR "Usage: !web <query>" C_RST "\n");

			return NULL;
		}

		terminal_ui_tool_use("Web", arg, C_TOOL);
		result = tool_handlers_web_search(arg, 6);

		if (!result)
			return NULL;

		printf("%s\n", sp_cpslice(result, 0, 4000));

		return sp_fmt("[résultats web pour: %s]\n%s", arg, result);
	}

	if (sp_streq(cmd, "!grep")) {
		Strv *parts2;
		char *grep_cmd;

		if (!*arg) {
			printf(C_ERR "Usage: !grep <pattern> [path]" C_RST "\n");

			return NULL;
		}

		parts2 = sp_split_n(arg, NULL, 1);
		grep_cmd = sp_fmt("grep -rn --max-count=40 '%s' %s --include='*.bb' "
				  "--include='*.bbclass' --include='*.bbappend' --include='*.inc' "
				  "--include='*.conf'", parts2->items[0],
				  parts2->len > 1 ? parts2->items[1] : "build/");
		terminal_ui_tool_use("Grep", grep_cmd, NULL);

		return authorized(grep_cmd);
	}

	if (sp_streq(cmd, "!find")) {
		char *find_cmd;

		if (!*arg) {
			printf(C_ERR "Usage: !find <pattern>" C_RST "\n");

			return NULL;
		}

		find_cmd = sp_fmt("find build/ -name '%s' -not -path '*/tmp/*'", arg);
		terminal_ui_tool_use("Find", find_cmd, NULL);

		return authorized(find_cmd);
	}

	if (sp_streq(cmd, "!edit")) {
		char *path, *old, *new_;

		printf(C_WARN "Interactive usage:" C_RST "\n");
		path = sp_term_input("  File: ");
		old = path ? sp_term_input("  Text to replace: ") : NULL;
		new_ = old ? sp_term_input("  New text: ") : NULL;

		if (!new_) {
			if (sp_err_is(&EOFError) || sp_err_is(&KeyboardInterrupt))
				sp_err_clear();

			return NULL;
		}

		result = session_workspace_edit_file(sp_strip(path), sp_strip(old), sp_strip(new_),
						     NULL);

		if (result)
			printf("%s\n", result);

		return result;
	}

	if (sp_streq(cmd, "!gitlab"))
		return handle_gitlab_command(arg);

	if (sp_streq(cmd, "!github"))
		return handle_github_command(arg);

	if (sp_streq(cmd, "!cp")) {
		if (!*arg) {
			printf(C_ERR "Usage: !cp [options] <source> <destination>" C_RST "\n");

			return NULL;
		}

		if (local)
			return local_shell(sp_fmt("cp %s", arg));

		/* Remote or piped input keeps the authorisation and audit path. */

		return authorized(sp_fmt("cp %s", arg));
	}

	if (sp_streq(cmd, "!run") || sp_streq(cmd, "!sh") || sp_streq(cmd, "!exec")) {
		if (!*arg) {
			printf(C_ERR "Usage: %s <command>" C_RST "\n", cmd);

			return NULL;
		}

		if (local)
			return local_shell(arg);

		return authorized(arg);
	}

	/* Other !commands are shell syntax on a local terminal only, kept exactly as typed. */

	if (local && *cmd_line && *sp_strip(cmd_line + 1))
		return local_shell(cmd_line + 1);

	printf(C_ERR "Unknown command: %s" C_RST "\n", cmd);
	printf("Available: !read !ls !grep !find !edit !cp !run !web !gitlab !github\n");

	return NULL;
}

/**
 * @brief The session's slash commands, as the banner lists them and Tab completes them.
 *
 * @return The commands, in display order.
 */

const Strv *operator_input_session_commands(void)
{
	static Strv *commands;

	if (!commands)
		commands = Strv::of("/search", "/cd", "/reindex", "/corpus", "/history", "/skills",
				      "/rules", "/remember", "/recall", "/knowledge", "/forget", "/good",
				      "/bad", "/fix", "/undo", "/clear", "/session", "/model",
				      "/tools", NULL);

	return commands;
}

/**
 * @brief The operator-only slash commands.
 *
 * @return The commands, in display order.
 */

const Strv *operator_input_operator_commands(void)
{
	static Strv *commands;

	if (!commands)
		commands = Strv::of("/standard", "/finetune", NULL);

	return commands;
}

/**
 * @brief Paths completing a word.
 *
 * A lone directory is opened rather than offered: the line editor would put
 * a space after it and stop the walk.
 *
 * @param text  The word.
 * @return The candidates; NULL with a pending error.
 */

static Strv *path_candidates(const char *text)
{
	char *expanded = sp_path_expanduser(text);
	char *home = sp_path_expanduser("~");
	Strv *found = sp_glob(sp_cat(sp_glob_escape(expanded), "*", NULL), false);
	Strv *out = Strv::create();

	if (!found)
		return NULL;

	found->sort();

	if (found->len == 1 && sp_fs_is_dir(found->items[0])) {
		Strv *inside = sp_glob(
			sp_path_join(sp_glob_escape(found->items[0]), "*", NULL), false);

		if (!inside)
			return NULL;

		inside->sort();
		found = inside->len ? inside : Strv::of(sp_cat(found->items[0], "/", NULL), NULL);
	}

	for (size_t i = 0; i < found->len; i++) {
		const char *item = found->items[i];

		if (sp_startswith(text, "~") && sp_startswith(item, home))
			item = sp_cat("~", item + strlen(home), NULL);

		if (sp_fs_is_dir(sp_path_expanduser(item)) && !sp_endswith(item, "/"))
			item = sp_cat(item, "/", NULL);

		out->push(item);
	}

	return out;
}

/**
 * @brief What Tab offers for the word being typed.
 *
 * Only commands are completed: anything else is a question to the model, and
 * a completion there would be a guess at what the user means.
 *
 * @param line  The input line up to the cursor.
 * @param text  The word being typed at its end.
 * @return The candidates; NULL with a pending error.
 */

Strv *operator_input_completion_candidates(const char *line, const char *text)
{
	Strv *words = sp_split(line, NULL);
	Strv *before, *out;
	bool trailing = sp_endswith(line, " ");

	if (!sp_startswith(line, "/"))
		return Strv::create();

	if (!words->len || (words->len == 1 && !trailing)) {
		const Strv *lists[2] = { operator_input_session_commands(),
						   operator_input_operator_commands() };

		out = Strv::create();

		for (size_t l = 0; l < 2; l++)
			for (size_t i = 0; i < lists[l]->len; i++)
				if (sp_startswith(lists[l]->items[i], text))
					out->push(lists[l]->items[i]);

		out->sort();

		return out;
	}

	if (!sp_streq(words->items[0], "/standard"))
		return Strv::create();

	before = Strv::slice(words, 1, trailing ? SP_END : -1);

	if (before->len == 1 && sp_streq(before->items[0], "ingest"))
		return path_candidates(text);

	return standard_commands_complete_standard(before, text, chat_settings_standard_store());
}

/* The candidates of the completion in progress. */

static Strv *completions;

/**
 * @brief Completer of the line editor.
 *
 * @param ctx    Unused.
 * @param text   The word being completed.
 * @param state  0 for the first candidate, then 1, 2...
 * @return The candidate, or NULL when there are no more.
 */

static const char *complete(void *ctx, const char *text, int state)
{
	if (state == 0) {
		char *line = sp_cpslice(sp_or(sp_term_get_line_buffer(), ""), 0,
					sp_term_get_endidx());

		completions = operator_input_completion_candidates(line, text);

		/* A completer that fails offers nothing rather than an error. */

		if (!completions) {
			sp_err_clear();
			completions = Strv::create();
		}
	}

	if (!completions || state < 0 || (size_t)state >= completions->len)
		return NULL;

	return completions->items[state];
}

/**
 * @brief File the input history is kept in, under the state directory.
 *
 * @return Its path.
 */

const char *operator_input_input_history(void)
{
	return sp_fmt("%s/.input_history", chat_settings_state_dir());
}

/**
 * @brief Sets up line editing: history kept across sessions, Tab completion.
 */

void operator_input_init_readline(void)
{
	const char *history = operator_input_input_history();

	sp_term_history_set_length(1000);

	/* A missing or unreadable history starts empty. */

	if (sp_term_history_read(history) < 0)
		sp_err_clear();

	sp_term_history_write_at_exit(history);

	/* Words split on whitespace only: standard identifiers hold '-' and '.'. */

	sp_term_set_completer_delims(" \t\n");
	sp_term_set_completer(complete, NULL);
}
