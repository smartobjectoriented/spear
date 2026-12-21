/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 REDS Institute (HEIG-VD), Author: daniel.rossier@heig-vd.ch */
/*
 * Startup backend picker for spearka-chat.
 *
 * The backends are mutually exclusive, so this is a radio choice. It stands
 * apart from the chat application on purpose: the picker runs before the
 * model server is started and needs none of the application.
 *
 * Contract with the launcher: the chosen backend is written as a single
 * token on stdout ("local", "remote", "reds" or "anthropic:<model>") and
 * everything the user reads goes to stderr, so the shell can capture one
 * without the other.
 */

#ifndef CLI_BACKEND_SELECT_H
#define CLI_BACKEND_SELECT_H

#include <common/sp.h>

/**
 * @brief Model the Anthropic backend is described with when none was chosen.
 */

#define BACKEND_SELECT_DEFAULT_ANTHROPIC_MODEL "claude-sonnet-5"

/**
 * @brief Terminal sequences of the menu: dimmed text, the accent colour, reset.
 */

#define BACKEND_SELECT_C_DIM "\033[2m"
#define BACKEND_SELECT_C_ACCENT "\033[38;5;77m"
#define BACKEND_SELECT_C_RST "\033[0m"

/**
 * @brief Reads one line of the user's answer.
 *
 * @param ctx     The reader's own state.
 * @param prompt  Text to show before reading; the picker passes "".
 * @return The line without its newline; NULL with EOFError or
 *         KeyboardInterrupt pending when there is none.
 */

typedef char *(*backend_select_reader_fn)(void *ctx, const char *prompt);

/**
 * @brief How backend_select_choose() reaches the terminal.
 */

struct backend_select_choose_opts {
	sp_val *isatty;                  /**< Whether to ask; None asks the standard input. */
	backend_select_reader_fn reader; /**< NULL reads a line of the standard input. */
	void *reader_ctx;                /**< Passed to reader. */
	FILE *out;                       /**< Where the menu goes; NULL is stderr. */
};

/**
 * @brief What backend_select_choose() resolved.
 */

struct backend_select_choose_result {
	const char *backend; /**< One of backend_select_backends(). */
	const char *model;   /**< Model of the backend, "" when it names none. */
	bool remember;       /**< Chosen at the menu, hence worth remembering. */
};

/**
 * @brief Gives the directory this machine's backend settings live in.
 *
 * @return The configuration directory, where active-model.conf is read.
 */

const char *backend_select_config_dir(void);

/**
 * @brief Gives the file that remembers which backend was picked last.
 *
 * Accumulated state and not configuration, so it lives in the state
 * directory.
 *
 * @return Path of active-backend.conf.
 */

const char *backend_select_state_file(void);

/**
 * @brief Gives the backends that can be chosen.
 *
 * @return "local", "remote", "reds" and "anthropic", shared and never
 *         modified.
 */

const Strv *backend_select_backends(void);

/**
 * @brief Gives the previous selection, or the local backend on a first run.
 *
 * @param backend  Receives the backend.
 * @param model    Receives its model, "" when the selection named none.
 */

void backend_select_load_last_choice(const char **backend, const char **model);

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

char *backend_select_save_choice(const char *backend, const char *model);

/**
 * @brief Says what a backend is pointing at, read from configuration only.
 *
 * No probing: listing the choices must not open an SSH connection or wake a
 * pod, and a server that happens to be down stays selectable. The pod and
 * the inference host are named by POD_HOST, REDS_HOST and REDS_PORT, which
 * the launcher exports from local.conf.
 *
 * @param backend  The backend.
 * @param model    Model of an Anthropic choice; NULL or "" for the default.
 * @return One line of description.
 */

char *backend_select_describe(const char *backend, const char *model);

/**
 * @brief Prints the radio list, the previous choice first and preselected.
 *
 * @param last        The backend used last.
 * @param last_model  Its model, "" when it named none.
 * @param out         Where to print; NULL is stderr.
 * @return The backends in the order shown.
 */

Strv *backend_select_render_menu(const char *last, const char *last_model,
					   FILE *out);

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
backend_select_choose(const Strv *argv, const struct backend_select_choose_opts *opts);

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

int backend_select_main(int argc, char **argv);

#endif
