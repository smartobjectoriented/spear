/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Startup backend picker for spear-chat.
 *
 * The chosen backend goes to stdout as a single token and everything the
 * user reads goes to stderr, so the launcher can capture one without the
 * other.
 */

#include <client/spear-setup/backend_select.h>

#include <common/sp_fs.h>
#include <common/sp_term.h>

/**
 * @brief Gives the directory the application's configuration files live in.
 *
 * @return The application directory, where active-model.conf, pod.conf and
 *         reds.conf are read.
 */

const char *backend_select_app_dir(void)
{
	return sp_app_dir();
}

/**
 * @brief Gives the file that remembers which backend was picked last.
 *
 * Accumulated state and not shipped configuration, so it follows
 * SPEAR_STATE_DIR: in a container the application directory is not the
 * user's to write.
 *
 * @return Path of active-backend.conf.
 */

const char *backend_select_state_file(void)
{
	static const char *state_file;

	if (!state_file)
		state_file = sp_path_join(sp_env_get("SPEAR_STATE_DIR", backend_select_app_dir()),
					  "active-backend.conf", NULL);

	return state_file;
}

/**
 * @brief Gives the backends that can be chosen.
 *
 * @return "local", "remote", "reds" and "anthropic", shared and never
 *         modified.
 */

const Strv *backend_select_backends(void)
{
	static const Strv *backends;

	if (!backends)
		backends = Strv::of("local", "remote", "reds", "anthropic", NULL);

	return backends;
}

/**
 * @brief Reads the first meaningful line of a conf file, or a KEY=value from it.
 *
 * Blank lines and lines starting with "#" do not count.
 *
 * @param path  The conf file.
 * @param key   Name of the value wanted; NULL for the first line.
 * @return The line or the value, without surrounding blanks and, for a
 *         value, without surrounding quotes; "" when the file cannot be
 *         opened or holds nothing of the kind; NULL with a pending error.
 * @exception UnicodeDecodeError when the file is not UTF-8.
 */

static const char *read_conf(const char *path, const char *key)
{
	Strv *raw = sp_fs_read_lines(path, true);
	Strv *lines = Strv::create();
	size_t i;

	if (!raw) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();

		return "";
	}

	for (i = 0; i < raw->len; i++) {
		const char *stripped = sp_strip(raw->items[i]);

		if (stripped[0] && !sp_startswith(sp_lstrip(raw->items[i]), "#"))
			lines->push(stripped);
	}

	if (!key)
		return lines->len ? lines->items[0] : "";

	for (i = 0; i < lines->len; i++) {
		char *name, *value;

		sp_partition(lines->items[i], "=", &name, &value);

		if (sp_streq(sp_strip(name), key))
			return sp_strip_chars(sp_strip(value), "'\"");
	}

	return "";
}

/**
 * @brief Gives the previous selection, or the local backend on a first run.
 *
 * @param backend  Receives the backend.
 * @param model    Receives its model, "" when the selection named none.
 */

void backend_select_load_last_choice(const char **backend, const char **model)
{
	const char *raw = read_conf(backend_select_state_file(), NULL);
	char *head = NULL, *tail = NULL;

	*backend = NULL;
	*model = NULL;

	if (!raw)
		return;

	sp_partition(raw, ":", &head, &tail);

	if (!backend_select_backends()->contains(head)) {
		*backend = "local";
		*model = "";

		return;
	}

	*backend = head;
	*model = tail;
}

/**
 * @brief Remembers a selection for the next launch.
 *
 * A state file that cannot be written is not an error: a read-only tree
 * must not break the launch.
 *
 * @param backend  The backend.
 * @param model    Its model; NULL or "" when it names none.
 * @return The token written: "<backend>:<model>", or the backend alone.
 */

char *backend_select_save_choice(const char *backend, const char *model)
{
	char *token = sp_empty(model) ? sp_strdup(backend) : sp_fmt("%s:%s", backend, model);

	/* A read-only tree must not break the launch. */

	if (sp_fs_write_text(backend_select_state_file(), sp_cat(token, "\n", NULL)) < 0) {
		if (!sp_err_is(&OSError))
			return NULL;

		sp_err_clear();
	}

	return token;
}

/**
 * @brief Says what a backend is pointing at, read from configuration only.
 *
 * No probing: listing the choices must not open an SSH connection or wake a
 * pod, and a server that happens to be down stays selectable.
 *
 * @param backend  The backend.
 * @param model    Model of an Anthropic choice; NULL or "" for the default.
 * @return One line of description.
 */

char *backend_select_describe(const char *backend, const char *model)
{
	const char *app_dir = backend_select_app_dir();

	if (sp_streq(backend, "local")) {
		const char *conf = read_conf(sp_path_join(app_dir, "active-model.conf", NULL), NULL);
		const char *served;

		if (!conf)
			return NULL;

		served = sp_path_basename(conf);

		return sp_fmt("local llama-server :8080 — %s", sp_or(served, "no active model"));
	}

	if (sp_streq(backend, "remote")) {
		const char *host = read_conf(sp_path_join(app_dir, "pod.conf", NULL), "POD_HOST");

		if (!host)
			return NULL;

		return sp_fmt("remote vLLM on the pod via SSH — %s", sp_or(host, "pod.conf unset"));
	}

	if (sp_streq(backend, "reds")) {
		const char *conf = sp_path_join(app_dir, "reds.conf", NULL);
		const char *host, *port;

		host = read_conf(conf, "REDS_HOST");

		if (!host)
			return NULL;

		port = read_conf(conf, "REDS_PORT");

		if (!port)
			return NULL;

		return sp_fmt("REDS server (RTX PRO 6000) via SSH — %s:%s",
			      sp_or(host, "reds.conf unset"), sp_or(port, "?"));
	}

	return sp_fmt("Anthropic API — %s", sp_or(model, BACKEND_SELECT_DEFAULT_ANTHROPIC_MODEL));
}

/**
 * @brief Prints the radio list, the previous choice first and preselected.
 *
 * @param last        The backend used last.
 * @param last_model  Its model, "" when it named none.
 * @param out         Where to print; NULL is stderr.
 * @return The backends in the order shown.
 */

Strv *backend_select_render_menu(const char *last, const char *last_model, FILE *out)
{
	const Strv *backends = backend_select_backends();
	Strv *ordered = Strv::of(last, NULL);
	size_t i;

	if (!out)
		out = stderr;

	for (i = 0; i < backends->len; i++) {
		if (!sp_streq(backends->items[i], last))
			ordered->push(backends->items[i]);
	}

	fprintf(out, "%sBackend:%s\n", BACKEND_SELECT_C_DIM, BACKEND_SELECT_C_RST);

	for (i = 0; i < ordered->len; i++) {
		const char *backend = ordered->items[i];
		const char *model = sp_streq(backend, last) ? last_model : "";
		const char *marker = i == 0 ? BACKEND_SELECT_C_ACCENT "❯" BACKEND_SELECT_C_RST : " ";
		const char *tail = i == 0 ? " " BACKEND_SELECT_C_DIM "(last used — Enter)"
						    BACKEND_SELECT_C_RST : "";
		char *described = backend_select_describe(backend, model);

		if (!described)
			return NULL;

		fprintf(out, "  %s %zu. %s %s%s%s%s\n", marker, i + 1, sp_ljust(backend, 9, ' '),
			BACKEND_SELECT_C_DIM, described, BACKEND_SELECT_C_RST, tail);
	}

	return ordered;
}

/**
 * @brief Gives the model an explicit --model flag names.
 *
 * @param argv  The program's arguments, without the program name.
 * @return The value of the first "--model NAME" or "--model=NAME"; "" when
 *         there is none.
 */

static const char *model_from_argv(const Strv *argv)
{
	size_t i;

	for (i = 0; i < argv->len; i++) {
		const char *arg = argv->items[i];

		if (sp_streq(arg, "--model") && i + 1 < argv->len)
			return argv->items[i + 1];

		if (sp_startswith(arg, "--model="))
			return arg + strlen("--model=");
	}

	return "";
}

/**
 * @brief Builds the answer of backend_select_choose().
 *
 * @param backend   The backend.
 * @param model     Its model.
 * @param remember  Whether the choice was made at the menu.
 * @return The result.
 */

static struct backend_select_choose_result *choice(const char *backend, const char *model,
						   bool remember)
{
	struct backend_select_choose_result *result = SP_NEW(struct backend_select_choose_result);

	result->backend = backend;
	result->model = model;
	result->remember = remember;

	return result;
}

/**
 * @brief Reads the menu answer from the standard input.
 *
 * @param ctx     Unused.
 * @param prompt  Text to show before reading.
 * @return The line without its newline; NULL with EOFError or
 *         KeyboardInterrupt pending.
 */

static char *read_answer(void *ctx, const char *prompt)
{
	return sp_term_input(prompt);
}

/**
 * @brief Resolves the backend: an explicit flag wins, else ask, else the last one.
 *
 * An explicit flag is never second-guessed by a prompt. Off a terminal the
 * last choice is reused silently. Only a choice made at the menu is to be
 * remembered: a flag says what this run wants, not what the next one should
 * default to.
 *
 * @param argv  The program's arguments, without the program name.
 * @param opts  How to reach the terminal; NULL for the defaults.
 * @return The backend, its model and whether to remember them.
 */

struct backend_select_choose_result *
backend_select_choose(const Strv *argv, const struct backend_select_choose_opts *opts)
{
	static const Strv no_arguments = {};
	backend_select_reader_fn reader = opts && opts->reader ? opts->reader : read_answer;
	void *reader_ctx = opts ? opts->reader_ctx : NULL;
	FILE *out = opts && opts->out ? opts->out : stderr;
	const char *last, *last_model, *backend;
	bool has_provider = false, isatty;
	Strv *ordered;
	int64_t number = 0;
	char *answer;
	size_t i;

	if (!argv)
		argv = &no_arguments;

	for (i = 0; i < argv->len; i++) {
		if (sp_streq(argv->items[i], "--provider") ||
		    sp_startswith(argv->items[i], "--provider="))
			has_provider = true;
	}

	if (has_provider) {
		const char *provider = "";

		for (i = 0; i < argv->len; i++) {
			const char *arg = argv->items[i];

			if (sp_streq(arg, "--provider") && i + 1 < argv->len)
				provider = argv->items[i + 1];
			else if (sp_startswith(arg, "--provider="))
				provider = arg + strlen("--provider=");
		}

		if (sp_streq(provider, "anthropic"))
			return choice("anthropic", model_from_argv(argv), false);
	}

	if (argv->contains("--reds"))
		return choice("reds", "", false);

	if (argv->contains("--remote") || argv->contains("--pod"))
		return choice("remote", "", false);

	if (argv->contains("--local"))
		return choice("local", "", false);

	backend_select_load_last_choice(&last, &last_model);
	SP_PROPAGATE(NULL);

	isatty = opts && opts->isatty ? spv_truthy(opts->isatty) : sp_term_isatty(STDIN_FILENO);

	if (!isatty)
		return choice(last, last_model, false);

	ordered = backend_select_render_menu(last, last_model, out);

	if (!ordered)
		return NULL;

	/*
	 * The prompt goes to `out` and never to stdout, which is the one
	 * channel this module promises to keep clean for the launcher.
	 */

	fputs("  ", out);
	fflush(out);

	answer = reader(reader_ctx, "");

	if (!answer) {
		if (!sp_err_is(&EOFError) && !sp_err_is(&KeyboardInterrupt))
			return NULL;

		sp_err_clear();
		answer = (char*)"";
	}

	answer = sp_strip(answer);

	if (sp_isdigit(answer)) {
		/* A number too long to convert is out of range anyway. */

		if (sp_isascii(answer) && strlen(answer) > 18) {
			number = INT64_MAX;
		} else {
			number = sp_to_int(answer);
			SP_PROPAGATE(NULL);
		}
	}

	if (number >= 1 && number <= (int64_t)ordered->len)
		backend = ordered->items[number - 1];
	else if (backend_select_backends()->contains(answer))
		backend = answer;
	else
		backend = ordered->items[0];

	return choice(backend, sp_streq(backend, last) ? last_model : "", true);
}

/**
 * @brief Entry point of the picker.
 *
 * Resolves the backend, remembers it when it was chosen at the menu and
 * prints its token on stdout.
 *
 * @param argc  Number of arguments, program name included.
 * @param argv  The arguments.
 * @return The exit status, 0.
 */

int backend_select_main(int argc, char **argv)
{
	Strv *arguments = Strv::slice(Strv::from_argv(argc, argv), 1, SP_END);
	struct backend_select_choose_result *chosen;

	if (sp_app_help(argc, argv,
			"[--local | --remote | --reds | --provider NAME [--model NAME]] [ARG...]\n"
			"\n"
			"Picks the chat backend, at a menu on a terminal or as last time, and\n"
			"prints its token. The other arguments are spear-chat's."))
		return 0;

	/* An interrupt at the menu selects the preselected backend. */

	sp_sigint_install();
	chosen = backend_select_choose(arguments, NULL);

	if (!chosen) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	if (chosen->remember && !backend_select_save_choice(chosen->backend, chosen->model)) {
		sp_eprint("%s", sp_err_format());

		return 1;
	}

	if (sp_empty(chosen->model))
		sp_print("%s", chosen->backend);
	else
		sp_print("%s:%s", chosen->backend, chosen->model);

	return 0;
}
